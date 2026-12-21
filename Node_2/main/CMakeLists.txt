idf_component_register(
    SRCS "main.c"
    PRIV_REQUIRES esp_driver_twai esp_hw_support
    INCLUDE_DIRS "."
)