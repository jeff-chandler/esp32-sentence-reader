idf_component_register(SRCS "main.cpp"
                       INCLUDE_DIRS "."
                       REQUIRES arduino-esp32 nvs_flash
                       PRIV_REQUIRES LovyanGFX ArduinoJson ESP8266Audio)
