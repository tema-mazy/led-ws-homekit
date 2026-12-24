# WiFiManager 2.0.17
idf_component_register(SRCS WiFiManager.cpp INCLUDE_DIRS .
                       REQUIRES espressif__arduino-esp32)
target_compile_options(${COMPONENT_LIB} PRIVATE -w)
