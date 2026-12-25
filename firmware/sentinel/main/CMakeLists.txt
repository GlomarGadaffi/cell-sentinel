# SPDX-License-Identifier: AGPL-3.0-or-later
# The sentinel app: NoModem's scanner sources by path (not its app_main.c or lab_shell.c), this project's portable
# components and logic by path, and the ESP-IDF side here. REQUIRES, include paths and per-file flags follow
# NoModem's apps/cell_scan/main/CMakeLists.txt.
get_filename_component(repo "${CMAKE_CURRENT_LIST_DIR}/../../.." ABSOLUTE)
set(nm_root "${repo}/third_party/NoModem")
set(nms "${nm_root}/apps/cell_scan/main")

# nr_scan.c is not listed: sn_nr.c includes it.
set(upstream_srcs "${nms}/scan.c" "${nms}/pss.c" "${nms}/sss.c" "${nms}/synth.c" "${nms}/sib1.c" "${nms}/nr.c")
set(app_srcs "sn_app.c" "sn_scan.c" "sn_nr.c" "sn_out.c" "sn_store.c" "sn_cmd.c")
# (no CONFIGURE_DEPENDS: ESP-IDF also runs this file in script mode)
file(GLOB shared_srcs "${repo}/components/*/src/*.c")
file(GLOB logic_srcs "${CMAKE_CURRENT_LIST_DIR}/../logic/*.c")
file(GLOB shared_incs LIST_DIRECTORIES true "${repo}/components/*/include")

idf_component_register(SRCS ${app_srcs} ${logic_srcs} ${shared_srcs} ${upstream_srcs}
                       INCLUDE_DIRS "." "../logic" ${shared_incs} "${nms}"
                       REQUIRES esp_sdr sdr_os lte_phy lte20 board_xtal esp_timer nvs_flash)

# lte_phy_internal.h (the PHY worker's start) and srsRAN's headers (nr.c) are not in lte_phy's public include folder.
target_include_directories(${COMPONENT_LIB} PRIVATE "${nm_root}/components/common/lte_phy"
                                                    "${nm_root}/third_party/srsran/include")
set_source_files_properties("${nms}/pss.c" "${nms}/sss.c" "${nms}/synth.c" "${nms}/nr.c"
                            PROPERTIES COMPILE_OPTIONS "-O2;-ffast-math")
set_source_files_properties("${nms}/pss.c" PROPERTIES COMPILE_DEFINITIONS CS_REF_LEN=NR_PSS_LEN)

# This project's portable code at a higher warning level (the host build of it is -Werror; none of it has been
# compiled with the Xtensa toolchain yet).
set_property(SOURCE ${logic_srcs} ${shared_srcs} APPEND PROPERTY COMPILE_OPTIONS "-Wextra" "-Wshadow")

# scan_run() stops on any console byte, and only its printout says where the radio failed: these three calls are
# wrapped at the link (sn_scan.c). The wraps apply to calls from other object files, which is every upstream call.
target_link_libraries(${COMPONENT_LIB} INTERFACE "-Wl,--wrap=sdr_console_getc"
                                                 "-Wl,--wrap=esp_sdr_set_freq"
                                                 "-Wl,--wrap=esp_sdr_rx_capture_at")
