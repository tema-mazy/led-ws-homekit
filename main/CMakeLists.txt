idf_component_register(SRCS main.cpp INCLUDE_DIRS . ../lib/html
                       REQUIRES espressif__arduino-esp32 espressif__qrcode FastLED HomeSpan WiFiManager nvs_flash)
