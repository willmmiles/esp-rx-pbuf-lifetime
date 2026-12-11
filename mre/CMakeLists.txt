cmake_minimum_required(VERSION 3.16)
# The fix is the repository root, an ESP-IDF component named after its directory.
# -DNO_RX_GUARD=1 builds without it: stock ESP-IDF behaviour.
get_filename_component(RX_PBUF_DIR "${CMAKE_CURRENT_LIST_DIR}/.." ABSOLUTE)
get_filename_component(RX_PBUF_COMPONENT "${RX_PBUF_DIR}" NAME)
list(APPEND EXTRA_COMPONENT_DIRS "${RX_PBUF_DIR}")
if(NO_RX_GUARD)
    list(APPEND EXCLUDE_COMPONENTS "${RX_PBUF_COMPONENT}")
endif()
include($ENV{IDF_PATH}/tools/cmake/project.cmake)
project(rx_pbuf_teardown_mre)
