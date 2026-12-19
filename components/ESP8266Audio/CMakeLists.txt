# ESP8266Audio (earlephilhower), vendored from https://github.com/earlephilhower/ESP8266Audio
# PATCHED (unverified on hardware): src/AudioOutputInternalDAC.h
# DAC_CHANNEL_MASK_CH0 -> CH1, so mono MP3s play on GPIO26 (CYD amp)
# instead of GPIO25. See README.
file(GLOB SRCS "src/*.cpp")
# The trainer's MP3 player is AudioGeneratorMP3, which is built on the
# bundled libmad (src/libmad/*.c). Without these the link fails with
# "undefined reference to `mad_stream_errorstr'".
file(GLOB LIBMAD_SRCS "src/libmad/*.c")
list(APPEND SRCS ${LIBMAD_SRCS})
# Excluded: AudioOutputPDM.cpp uses the old I2S PDM API (data_fmt /
# I2S_PDM_DATA_FMT_PCM) removed in IDF 5.4. The trainer never uses PDM
# output (it uses AudioOutputInternalDAC), so the file is dropped rather
# than patched.
list(REMOVE_ITEM SRCS "${CMAKE_CURRENT_LIST_DIR}/src/AudioOutputPDM.cpp")
idf_component_register(SRCS ${SRCS}
                       INCLUDE_DIRS "src" "src/libmad"
                       REQUIRES arduino-esp32)
