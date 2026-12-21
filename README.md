# ESP32 CAN 6-Node Network Test

A multi-node CAN communication project using six ESP32 development boards. This project was developed to test and verify communication between multiple ESP32 nodes over a shared CAN bus.

## Project Overview

The system consists of six independent ESP32 nodes connected through a CAN bus using CAN transceiver modules.

Each ESP32 is assigned a unique Node ID (1–6), allowing the nodes to identify themselves during communication.

The main objective is to test reliable data transmission and reception across all six nodes and verify multi-node CAN communication.

## Hardware Used

- 6 × ESP32 Development Boards
- 6 × SN65HVD230 CAN Transceiver Modules
- CANH and CANL twisted-pair connections
- Common Ground
- CAN bus termination resistors

## Network Architecture

The six ESP32 nodes are connected to a common CAN bus.

| Node | Assigned Node ID |
|---|---:|
| Node 1 | 1 |
| Node 2 | 2 |
| Node 3 | 3 |
| Node 4 | 4 |
| Node 5 | 5 |
| Node 6 | 6 |

Each node runs an independent ESP-IDF application.

## Repository Structure

```text
ESP32-CAN-6-Node-Network-Test/
│
├── Node_1/
│   ├── main/
│   │   ├── main.c
│   │   └── CMakeLists.txt
│   ├── CMakeLists.txt
│   ├── sdkconfig
│   └── .gitignore
│
├── Node_2/
├── Node_3/
├── Node_4/
├── Node_5/
├── Node_6/
│
└── README.md
```

Each node folder contains its own ESP-IDF project. The CAN communication code is maintained separately for each node, with a different Node ID.

## Software & Technologies

- C Programming
- ESP-IDF
- FreeRTOS
- CAN Protocol
- TWAI Driver

## CAN Communication

The ESP32's TWAI peripheral is used for CAN communication through the SN65HVD230 transceiver.

All six nodes share the same CAN bus.

The test focuses on:
- CAN message transmission.
- CAN message reception.
- Communication between multiple nodes.
- Unique node identification.
- Verification of successful data exchange.

## How to Build and Flash

Each node can be built and flashed independently using ESP-IDF.

1. Open the required node folder in VS Code.
2. Set the ESP32 target.
3. Configure the appropriate COM port.
4. Build the project.
5. Flash the firmware to the ESP32.
6. Open the serial monitor to observe CAN communication.

Repeat the process for all six nodes.

## Project Objective

This project serves as a practical test of multi-node CAN communication using ESP32 boards. It helps verify the communication architecture before implementing CAN-based sensor networks and telemetry systems in the LoopMIT Hyperloop pod.

---

**Project:** ESP32 CAN 6-Node Network Test  
**Platform:** ESP32  
**Framework:** ESP-IDF  
**Communication Protocol:** CAN (TWAI)
