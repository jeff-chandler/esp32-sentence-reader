# ESP32 Sentence-of-the-Day Reader — ESP-IDF port
# Build: idf.py set-target esp32 && idf.py build
# Flash: idf.py -p /dev/ttyUSB0 flash monitor
cmake_minimum_required(VERSION 3.16)

include($ENV{IDF_PATH}/tools/cmake/project.cmake)
project(sentence-reader-idf)
