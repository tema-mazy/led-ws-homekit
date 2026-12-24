# HomeSpan 2.1.8
file(GLOB_RECURSE srcs src/*.cpp)
idf_component_register(SRCS ${srcs} INCLUDE_DIRS src
                       REQUIRES espressif__arduino-esp32 espressif__libsodium espressif__mdns
                                mbedtls nvs_flash app_update esp_wifi driver)
target_compile_options(${COMPONENT_LIB} PRIVATE -w)
