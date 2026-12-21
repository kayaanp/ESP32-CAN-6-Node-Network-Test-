#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>

#include "esp_err.h"
#include "esp_log.h"
#include "esp_random.h"
#include "esp_twai.h"
#include "esp_twai_onchip.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"

// Flash a different NODE_ID on each board. Use the same bitrate everywhere.
#define NODE_ID         4
#define CAN_TX_GPIO     5
#define CAN_RX_GPIO     4
#define CAN_BITRATE     250000
#define LOG_EACH_FRAME  0

#define MAX_NODES       6
#define FIRST_TEST_ID   0x501u
#define FRAME_MARKER    0xD1u
#define PAYLOAD_SIZE    7
#define RX_QUEUE_SIZE   32

_Static_assert(NODE_ID >= 1 && NODE_ID <= MAX_NODES, "NODE_ID must be 1 through 16");

enum {
    TX_ACKED = 1u << 0,
    TX_FAILED = 1u << 1,
    RX_DROPPED = 1u << 2,
    ERROR_ACK = 1u << 3,
    ERROR_BIT = 1u << 4,
    ERROR_STUFF = 1u << 5,
    ERROR_FORM = 1u << 6,
    ERROR_ARBITRATION = 1u << 7,
};

typedef struct {
    uint8_t sender;
    uint16_t session;
    uint16_t sequence;
    uint16_t heard;
} report_t;

typedef struct {
    bool seen;
    TickType_t last_seen;
    uint16_t session;
    uint16_t sequence;
    uint16_t heard;
    unsigned received;
    unsigned missing;
} peer_t;

static const char *TAG = "CAN_DIAG";
static QueueHandle_t rx_queue;

static uint16_t node_bit(unsigned node)
{
    return (uint16_t)(1u << (node - 1));
}

static uint16_t read_u16(const uint8_t *data)
{
    return (uint16_t)(data[0] | ((uint16_t)data[1] << 8));
}

static void write_u16(uint8_t *data, uint16_t value)
{
    data[0] = (uint8_t)value;
    data[1] = (uint8_t)(value >> 8);
}

static bool on_rx(twai_node_handle_t node,
                  const twai_rx_done_event_data_t *event, void *task)
{
    (void)event;
    uint8_t data[8];
    twai_frame_t frame = {.buffer = data, .buffer_len = sizeof(data)};
    if (twai_node_receive_from_isr(node, &frame) != ESP_OK ||
        frame.header.ide || frame.header.rtr ||
        frame.header.id < FIRST_TEST_ID || frame.header.id >= FIRST_TEST_ID + MAX_NODES ||
        frame.header.dlc != PAYLOAD_SIZE || data[0] != FRAME_MARKER) {
        return false;
    }

    const report_t report = {
        .sender = (uint8_t)(frame.header.id - FIRST_TEST_ID + 1),
        .session = read_u16(&data[1]),
        .sequence = read_u16(&data[3]),
        .heard = read_u16(&data[5]),
    };
    BaseType_t woken = pdFALSE;
    if (xQueueSendFromISR(rx_queue, &report, &woken) != pdPASS) {
        xTaskNotifyFromISR(task, RX_DROPPED, eSetBits, &woken);
    }
    return woken == pdTRUE;
}

static bool on_tx(twai_node_handle_t node,
                  const twai_tx_done_event_data_t *event, void *task)
{
    (void)node;
    BaseType_t woken = pdFALSE;
    xTaskNotifyFromISR(task, event->is_tx_success ? TX_ACKED : TX_FAILED, eSetBits, &woken);
    return woken == pdTRUE;
}

static bool on_error(twai_node_handle_t node,
                     const twai_error_event_data_t *event, void *task)
{
    (void)node;
    const twai_error_flags_t error = event->err_flags;
    uint32_t flags = 0;
    if (error.ack_err)   flags |= ERROR_ACK;
    if (error.bit_err)   flags |= ERROR_BIT;
    if (error.stuff_err) flags |= ERROR_STUFF;
    if (error.form_err)  flags |= ERROR_FORM;
    if (error.arb_lost)  flags |= ERROR_ARBITRATION;

    BaseType_t woken = pdFALSE;
    xTaskNotifyFromISR(task, flags, eSetBits, &woken);
    return woken == pdTRUE;
}

static const char *state_name(twai_error_state_t state)
{
    switch (state) {
        case TWAI_ERROR_ACTIVE:  return "ACTIVE";
        case TWAI_ERROR_WARNING: return "WARNING";
        case TWAI_ERROR_PASSIVE: return "PASSIVE";
        case TWAI_ERROR_BUS_OFF: return "BUS_OFF";
        default:                return "UNKNOWN";
    }
}

static uint16_t recently_heard(const peer_t peers[], TickType_t now)
{
    uint16_t heard = 0;
    for (unsigned node = 1; node <= MAX_NODES; ++node) {
        const peer_t *peer = &peers[node - 1];
        if (peer->seen && now - peer->last_seen < pdMS_TO_TICKS(3500)) {
            heard |= node_bit(node);
        }
    }
    return heard;
}

// Each row reads as: this receiver heard frames from these senders.
static void log_row(unsigned receiver, uint16_t heard)
{
    char list[MAX_NODES * 3 + 1] = "";
    size_t used = 0;
    for (unsigned sender = 1; sender <= MAX_NODES; ++sender) {
        if (heard & node_bit(sender)) {
            int written = snprintf(list + used, sizeof(list) - used,
                                   "%s%u", used == 0 ? "" : ",", sender);
            if (written < 0 || (size_t)written >= sizeof(list) - used) {
                break;
            }
            used += (size_t)written;
        }
    }
    ESP_LOGI(TAG, "LINKS receiver=%u heard=%s", receiver, used == 0 ? "none" : list);
}

void app_main(void)
{
    rx_queue = xQueueCreate(RX_QUEUE_SIZE, sizeof(report_t));
    ESP_ERROR_CHECK(rx_queue ? ESP_OK : ESP_ERR_NO_MEM);

    const twai_onchip_node_config_t config = {
        .io_cfg = {
            .tx = CAN_TX_GPIO,
            .rx = CAN_RX_GPIO,
            .quanta_clk_out = -1,
            .bus_off_indicator = -1,
        },
        .bit_timing.bitrate = CAN_BITRATE,
        .tx_queue_depth = 1,
        .fail_retry_cnt = 0,
    };
    const twai_event_callbacks_t callbacks = {
        .on_rx_done = on_rx,
        .on_tx_done = on_tx,
        .on_error = on_error,
    };
    twai_node_handle_t node = NULL;
    ESP_ERROR_CHECK(twai_new_node_onchip(&config, &node));
    ESP_ERROR_CHECK(twai_node_register_event_callbacks(node, &callbacks, xTaskGetCurrentTaskHandle()));
    ESP_ERROR_CHECK(twai_node_enable(node));

    // Payload: marker, boot session, sequence, recently-heard node mask (little endian).
    uint8_t payload[PAYLOAD_SIZE] = {FRAME_MARKER};
    write_u16(&payload[1], (uint16_t)esp_random());
    const twai_frame_t frame = {
        .header.id = FIRST_TEST_ID + NODE_ID - 1,
        .buffer = payload,
        .buffer_len = sizeof(payload),
    };
    peer_t peers[MAX_NODES] = {0};
    uint16_t known = node_bit(NODE_ID);
    uint16_t sequence = 0;
    bool tx_pending = false;
    bool recovering = false;
    unsigned tx_acked = 0;
    unsigned tx_failed = 0;
    unsigned tx_rejected = 0;
    uint32_t flags_since_report = 0;
    const TickType_t send_interval = pdMS_TO_TICKS(700 + 31 * NODE_ID);
    TickType_t last_send = xTaskGetTickCount();
    TickType_t last_report = last_send;

    ESP_LOGI(TAG, "Node %d ready, id=0x%03X TX=GPIO%d RX=GPIO%d bitrate=%d",
             NODE_ID, (unsigned)frame.header.id, CAN_TX_GPIO, CAN_RX_GPIO, CAN_BITRATE);

    for (;;) {
        uint32_t flags = 0;
        if (xTaskNotifyWait(0, UINT32_MAX, &flags, 0) == pdTRUE) {
            flags_since_report |= flags;
            if (flags & (TX_ACKED | TX_FAILED)) {
                tx_pending = false;
                if (flags & TX_ACKED) {
                    ++tx_acked;
                    if (LOG_EACH_FRAME) ESP_LOGI(TAG, "TX ACK seq=%u", (unsigned)sequence);
                } else {
                    ++tx_failed;
                    if (LOG_EACH_FRAME) ESP_LOGW(TAG, "TX FAILED seq=%u", (unsigned)sequence);
                }
            }
        }

        TickType_t now = xTaskGetTickCount();
        report_t report;
        for (int i = 0; i < RX_QUEUE_SIZE && xQueueReceive(rx_queue, &report, 0) == pdPASS; ++i) {
            if (report.sender == NODE_ID) {
                ESP_LOGW(TAG, "Duplicate ID observed. Set a different NODE_ID on the other board.");
                continue;
            }
            peer_t *peer = &peers[report.sender - 1];
            if (!peer->seen || peer->session != report.session) {
                ESP_LOGI(TAG, "Node %u detected, session=%u",
                         (unsigned)report.sender, (unsigned)report.session);
            } else {
                uint16_t step = (uint16_t)(report.sequence - peer->sequence);
                if (step == 0 || step >= 0x8000u) {
                    continue;
                }
                peer->missing += step - 1u;
            }
            peer->seen = true;
            peer->last_seen = now;
            peer->session = report.session;
            peer->sequence = report.sequence;
            peer->heard = (uint16_t)(report.heard & ~node_bit(report.sender));
            ++peer->received;
            known |= node_bit(report.sender) | peer->heard;
            if (LOG_EACH_FRAME) {
                ESP_LOGI(TAG, "RX peer=%u seq=%u", (unsigned)report.sender, (unsigned)report.sequence);
            }
        }

        uint16_t heard = recently_heard(peers, now);
        if (now - last_report >= pdMS_TO_TICKS(3000)) {
            last_report = now;
            twai_node_status_t status;
            twai_node_record_t stats;
            ESP_ERROR_CHECK(twai_node_get_info(node, &status, &stats));
            ESP_LOGI(TAG, "STATUS node=%d %s TEC=%u REC=%u bus_errors=%u tx_ack=%u "
                          "tx_failed=%u tx_rejected=%u pending=%d",
                     NODE_ID, state_name(status.state), (unsigned)status.tx_error_count,
                     (unsigned)status.rx_error_count, (unsigned)stats.bus_err_num,
                     tx_acked, tx_failed, tx_rejected, (int)tx_pending);

            // These flags are observations since the previous report, not counts.
            if (flags_since_report & ~(TX_ACKED | TX_FAILED)) {
                ESP_LOGW(TAG, "ERROR FLAGS no_ack=%d bit=%d stuff=%d form=%d arbitration_lost=%d rx_queue_overflow=%d",
                         !!(flags_since_report & ERROR_ACK), !!(flags_since_report & ERROR_BIT),
                         !!(flags_since_report & ERROR_STUFF), !!(flags_since_report & ERROR_FORM),
                         !!(flags_since_report & ERROR_ARBITRATION), !!(flags_since_report & RX_DROPPED));
            }
            flags_since_report = 0;

            log_row(NODE_ID, heard);
            for (unsigned receiver = 1; receiver <= MAX_NODES; ++receiver) {
                uint16_t bit = node_bit(receiver);
                if (receiver == NODE_ID || !(known & bit)) {
                    continue;
                }
                if (heard & bit) {
                    const peer_t *peer = &peers[receiver - 1];
                    log_row(receiver, peer->heard);
                    ESP_LOGI(TAG, "DIRECT %u->%d received=%u sequence_gaps=%u",
                             receiver, NODE_ID, peer->received, peer->missing);
                } else {
                    ESP_LOGW(TAG, "LINKS receiver=%u heard=? (no recent report at node %d)", receiver, NODE_ID);
                }
            }

            if (status.state == TWAI_ERROR_BUS_OFF && !recovering) {
                esp_err_t result = twai_node_recover(node);
                recovering = result == ESP_OK;
                ESP_LOGW(TAG, "Bus-off recovery request: %s", esp_err_to_name(result));
            } else if (status.state != TWAI_ERROR_BUS_OFF) {
                recovering = false;
            }
        }

        if (now - last_send >= send_interval) {
            last_send = now;
            if (!tx_pending && !recovering) {
                // The driver retains the frame and data pointers until TX completes.
                write_u16(&payload[3], ++sequence);
                write_u16(&payload[5], heard);
                esp_err_t result = twai_node_transmit(node, &frame, 0);
                tx_pending = result == ESP_OK;
                if (!tx_pending) {
                    ++tx_rejected;
                    ESP_LOGW(TAG, "TX queue rejected seq=%u: %s",
                             (unsigned)sequence, esp_err_to_name(result));
                }
            }
        }
        vTaskDelay(pdMS_TO_TICKS(20));
    }
}
