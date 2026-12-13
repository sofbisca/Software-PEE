# No REQUIRES on purpose: the "main" component then sees every component of
# the project (arduino-esp32, rumo_ble, Adafruit_BNO08x, Adafruit_BusIO).
idf_component_register(
    SRCS "main.cpp"
    INCLUDE_DIRS "."
)
