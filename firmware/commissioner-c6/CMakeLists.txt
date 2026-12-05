# ESP-IDF project: Matter commissioner-only, on ESP32-C6.
#
# A throwaway test harness to measure whether the Matter commissioner (the CHIP
# controller + its attestation trust store) fits into a C6 at all. Lives
# alongside the live thread-c6 / zigbee-c6 apps; it is NOT a hub component.
# Only built through scripts/matter-build.sh commissioner-c6.
# See docs/commissioner-swap.md and docs/matter-backlog.md §10 (fork F2).
cmake_minimum_required(VERSION 3.16)

set(IDF_TARGET esp32c6)

set(PROJECT_VER "0.1")
set(PROJECT_VER_NUMBER 1)

if(NOT DEFINED ENV{ESP_MATTER_PATH})
    message(FATAL_ERROR
        "commissioner-c6 only builds inside the esp-matter Docker image "
        "(scripts/matter-build.sh commissioner-c6)")
endif()

if(NOT DEFINED ENV{ESP_MATTER_DEVICE_PATH})
    set(ENV{ESP_MATTER_DEVICE_PATH} $ENV{ESP_MATTER_PATH}/device_hal/device/esp32c6_devkit_c)
endif()
set(ESP_MATTER_PATH $ENV{ESP_MATTER_PATH})
set(MATTER_SDK_PATH ${ESP_MATTER_PATH}/connectedhomeip/connectedhomeip)

set(SDKCONFIG_DEFAULTS
    "${CMAKE_CURRENT_LIST_DIR}/sdkconfig.defaults"
    "${CMAKE_CURRENT_LIST_DIR}/sdkconfig.defaults.matter")

include($ENV{IDF_PATH}/tools/cmake/project.cmake)
include(${ESP_MATTER_PATH}/examples/common/cmake_common/components_include.cmake)
include($ENV{ESP_MATTER_DEVICE_PATH}/esp_matter_device.cmake)
set(EXTRA_COMPONENT_DIRS
    "${CMAKE_CURRENT_LIST_DIR}/../components"
    "${CMAKE_CURRENT_LIST_DIR}/../crypto_selftest"
    "${ESP_MATTER_PATH}/examples/common"
    "${MATTER_SDK_PATH}/config/esp32/components"
    "${ESP_MATTER_PATH}/components"
    "${ESP_MATTER_PATH}/device_hal/device"
    ${extra_components_dirs_append})

project(keystone_commissioner_c6)

# CHIP's own sources are not portable enough for strict format diagnostics
# (uint32_t printed with %u is an error on this toolchain).
idf_build_set_property(CXX_COMPILE_OPTIONS
    "-std=gnu++17;-Os;-DCHIP_HAVE_CONFIG_H;-Wno-overloaded-virtual" APPEND)
idf_build_set_property(COMPILE_OPTIONS
    "-Wno-format-nonliteral;-Wno-format-security;-Wformat=0" APPEND)
idf_build_set_property(C_COMPILE_OPTIONS "-Os" APPEND)
