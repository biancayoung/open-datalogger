# SPDX-License-Identifier: Apache-2.0
# Semtech LR20xx: only the system, LoRa, FIFO and their shared dependencies.
set(LR24_DRIVER_DIR ${CMAKE_CURRENT_LIST_DIR}/vendor/lr20xx_driver)
target_include_directories(app PRIVATE ${LR24_DRIVER_DIR}/inc)
target_sources(app PRIVATE
  ${CMAKE_CURRENT_LIST_DIR}/src/lr24_radio.c
  ${LR24_DRIVER_DIR}/src/lr20xx_system.c
  ${LR24_DRIVER_DIR}/src/lr20xx_radio_common.c
  ${LR24_DRIVER_DIR}/src/lr20xx_radio_fifo.c
  ${LR24_DRIVER_DIR}/src/lr20xx_radio_lora.c
  ${LR24_DRIVER_DIR}/src/lr20xx_radio_flrc.c
  ${LR24_DRIVER_DIR}/src/lr20xx_regmem.c
  ${LR24_DRIVER_DIR}/src/lr20xx_workarounds.c
)
