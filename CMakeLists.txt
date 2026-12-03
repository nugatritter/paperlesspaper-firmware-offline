cmake_minimum_required(VERSION 3.16)
# Keep the Arduino release configuration for networking, storage and BLE.
set(SDKCONFIG_DEFAULTS "$ENV{IDF_PATH}/../framework-arduinoespressif32-libs/esp32c6/sdkconfig;${CMAKE_CURRENT_LIST_DIR}/sdkconfig.defaults")
if(PANEL_MANAGED_BUILD)
    list(APPEND SDKCONFIG_DEFAULTS "${CMAKE_CURRENT_LIST_DIR}/sdkconfig.managed.defaults")
endif()
include($ENV{IDF_PATH}/tools/cmake/project.cmake)
project(eyellowboard)
