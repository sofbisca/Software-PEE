# Adafruit BNO08x Arduino library as an ESP-IDF component.
# Copy the CONTENTS of the library folder here (the "src" folder must end up
# at components/Adafruit_BNO08x/src). Download: Arduino IDE Library Manager
# ("Adafruit BNO08x"), then copy from Documents/Arduino/libraries/Adafruit_BNO08x.
file(GLOB_RECURSE BNO_SRCS "${CMAKE_CURRENT_LIST_DIR}/src/*.c" "${CMAKE_CURRENT_LIST_DIR}/src/*.cpp")
idf_component_register(
    SRCS ${BNO_SRCS}
    INCLUDE_DIRS "src"
    REQUIRES arduino-esp32 Adafruit_BusIO
)
