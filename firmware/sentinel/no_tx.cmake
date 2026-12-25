# SPDX-License-Identifier: AGPL-3.0-or-later
# The receive-only check, run after the link (as NoModem's apps/cell_scan/no_tx.cmake): no transmit entry point of
# the SDR, no Wi-Fi, Bluetooth or ESP-NOW start or send function, and no transmit call of ESP-IDF's RF test
# (esp_phy_cert_test.h; NoModem's sdkconfig.lte turns that API on) may be in the image.
#   cmake -DNM=<nm command, may be a list> -DELF=<image> -P no_tx.cmake
# Not covered: force_txon_mode is linked and called. The receive path calls it only to force transmit off
# (esp_sdr_rx.c:67). The one call that turns it on is in esp_sdr_tx_front_end (esp_sdr_tx.c:65), which the
# esp_sdr_tx_ prefix below rejects. What the PHY radiates during its calibration at boot has not been measured.
if(NOT DEFINED NM OR NOT DEFINED ELF)
  message(FATAL_ERROR "no_tx: give -DNM= and -DELF=")
endif()
execute_process(COMMAND ${NM} ${ELF} OUTPUT_VARIABLE syms RESULT_VARIABLE rc)
if(NOT rc EQUAL 0)
  message(FATAL_ERROR "no_tx: nm failed on ${ELF}")
endif()
# A list without the application's entry point is not a symbol list of the image: nothing was checked.
if(NOT syms MATCHES " T app_main(\r|\n|$)")
  message(FATAL_ERROR "no_tx: app_main is not in the symbols of ${ELF}: nothing was checked")
endif()
# By prefix, so GCC's clones (.constprop.0, .isra.0, .part.0) count too. T, t, W, w: code in the image.
string(REGEX MATCHALL
  " [TtWw] (esp_sdr_dac_|esp_sdr_tx_|esp_wifi_init|esp_wifi_start|esp_wifi_80211_tx|esp_wifi_internal_tx|esp_bt_controller_|esp_now_|esp_phy_wifi_tx|esp_phy_11ax_tx|esp_phy_ble_tx|esp_phy_bt_tx|esp_phy_tx_|esp_phy_test_start_stop)[^\r\n]*"
  tx "${syms}")
if(tx)
  message(FATAL_ERROR "no_tx: transmit code linked into a receive-only image:${tx}")
endif()
