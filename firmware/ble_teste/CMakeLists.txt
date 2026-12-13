cmake_minimum_required(VERSION 3.16)

# The BLE module lives in ../components/rumo_ble (shared with the final firmware)
set(EXTRA_COMPONENT_DIRS "${CMAKE_CURRENT_LIST_DIR}/../components")

include($ENV{IDF_PATH}/tools/cmake/project.cmake)
project(rumo_ble_teste)
