# LovyanGFX 1.2.0, vendored from https://github.com/lovyan03/LovyanGFX
# (Arduino library, used here as an ESP-IDF component via Arduino-as-component).
file(GLOB_RECURSE SRCS "src/*.cpp")
idf_component_register(SRCS ${SRCS}
                       INCLUDE_DIRS "src"
                       REQUIRES arduino-esp32
                       PRIV_REQUIRES efuse esp_timer driver esp_lcd)
