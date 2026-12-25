# SPDX-License-Identifier: AGPL-3.0-or-later
# sentinel: the receive-only cell monitor node. ESP-IDF 6.1.1, esp32s3 with PSRAM. No transmit code is linked
# (checked after the link, no_tx.cmake) and there is no Wi-Fi, Bluetooth or network option. Needs no SIM.
#   idf.py -B build set-target esp32s3 && idf.py -B build build
# Boards whose USB port is a USB-UART bridge (UART0): add -D CONSOLE_UART=1 to set-target.
cmake_minimum_required(VERSION 3.22)

# Everything is vendored: no component manager, no network at configure time.
set(ENV{IDF_COMPONENT_MANAGER} 0)
get_filename_component(repo "${CMAKE_CURRENT_LIST_DIR}/../.." ABSOLUTE)
set(nm_root "${repo}/third_party/NoModem")
if(NOT EXISTS "${nm_root}/apps/cell_scan/main/scan.c")
  message(FATAL_ERROR "third_party/NoModem is not checked out: git submodule update --init")
endif()
set(EXTRA_COMPONENT_DIRS "${nm_root}/components/common" "${nm_root}/components/modem")
set(SDKCONFIG_DEFAULTS "${nm_root}/components/modem/lte_netif/sdkconfig.lte"
                       "${CMAKE_CURRENT_LIST_DIR}/sdkconfig.defaults")
if(CONSOLE_UART)
  list(APPEND SDKCONFIG_DEFAULTS "${nm_root}/apps/cell_scan/sdkconfig.console_uart")
endif()

include($ENV{IDF_PATH}/tools/cmake/project.cmake)
idf_build_set_property(MINIMAL_BUILD ON)
# No home paths in the image or its debug info. Forward slashes: a Windows path would read as escapes.
file(TO_CMAKE_PATH "$ENV{HOME}" home_dir)
file(TO_CMAKE_PATH "$ENV{IDF_PATH}" idf_dir)
foreach(map "${home_dir}=~" "${idf_dir}=/IDF" "${repo}=.") # the last match wins
  if(NOT map MATCHES "^=")
    idf_build_set_property(COMPILE_OPTIONS "-ffile-prefix-map=${map}" APPEND)
  endif()
endforeach()
project(sentinel)

add_custom_command(TARGET ${CMAKE_PROJECT_NAME}.elf POST_BUILD
  COMMAND ${CMAKE_COMMAND} -DNM=${CMAKE_NM} -DELF=$<TARGET_FILE:${CMAKE_PROJECT_NAME}.elf>
          -P ${CMAKE_CURRENT_LIST_DIR}/no_tx.cmake)
