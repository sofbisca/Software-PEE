cmake_minimum_required(VERSION 3.16)

# Final cane firmware: Bernardo's Arduino code (main/main.cpp) running on
# ESP-IDF through "Arduino as an ESP-IDF component", plus the BLE module
# from ../components/rumo_ble. See ../INTEGRACAO_FIRMWARE.md.
set(EXTRA_COMPONENT_DIRS "${CMAKE_CURRENT_LIST_DIR}/../components")

include($ENV{IDF_PATH}/tools/cmake/project.cmake)
project(rumo_cana)
