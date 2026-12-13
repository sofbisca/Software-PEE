# Adafruit BusIO (needed by Adafruit BNO08x) as an ESP-IDF component.
# Copy the CONTENTS of Documents/Arduino/libraries/Adafruit_BusIO here
# (the .cpp and .h files end up next to this CMakeLists.txt).
file(GLOB BUSIO_SRCS "${CMAKE_CURRENT_LIST_DIR}/*.cpp")
idf_component_register(
    SRCS ${BUSIO_SRCS}
    INCLUDE_DIRS "."
    REQUIRES arduino-esp32
)
