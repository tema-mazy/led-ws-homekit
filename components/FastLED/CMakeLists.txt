# FastLED 3.10.3
file(GLOB srcs src/*.cpp src/fl/*.cpp src/platforms/esp/32/*.cpp
     src/platforms/esp/32/rmt_5/*.cpp src/third_party/espressif/led_strip/src/*.c)
idf_component_register(SRCS ${srcs}
                       INCLUDE_DIRS src src/third_party/espressif/led_strip/src
                       REQUIRES espressif__arduino-esp32 esp_driver_rmt esp_driver_spi esp_lcd driver)
target_compile_options(${COMPONENT_LIB} PRIVATE -w)
