# SPDX-License-Identifier: Apache-2.0
cmake_minimum_required(VERSION 3.28.0)
find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(open_logger)

set(VISION_DIR ${CMAKE_CURRENT_SOURCE_DIR}/modules/vision)
set(SYNC_DIR ${CMAKE_CURRENT_SOURCE_DIR}/modules/sd_mirror)
set(AUDIO_DIR ${CMAKE_CURRENT_SOURCE_DIR}/modules/audio)
target_include_directories(app PRIVATE include ${VISION_DIR} ${SYNC_DIR} ${AUDIO_DIR})
target_sources(app PRIVATE
  src/vision.c
  src/sync.c
  src/sd_io.c
  ${VISION_DIR}/sscma_at.c
  ${VISION_DIR}/sscma_i2c.c
  ${VISION_DIR}/sscma_classes.c
  ${VISION_DIR}/fingers.c
  ${AUDIO_DIR}/audio_event.c
  vendor/lz4/lz4.c
  src/lr24_transfer.c
  src/lr24_packet.c
  ${SYNC_DIR}/sd_card.c
)
target_sources(app PRIVATE
  src/main.c
  src/olp.c
  src/ble_service.c
  src/storage.c
  src/sensors.c
  src/telemetry.c
  src/serial_link.c
  src/control.c
  src/time_sync.c
)
target_sources_ifdef(CONFIG_OPEN_LOGGER_DIAGNOSTICS app PRIVATE src/diagnostics.c)

include(lr24.cmake)
# Both board profiles in a checkout need the same local deployment key.
set(LR24_KEY "$ENV{OPEN_LOGGER_LR24_KEY}")
if(NOT LR24_KEY)
  set(LR24_KEY "${CMAKE_CURRENT_SOURCE_DIR}/.local/lr24.key")
endif()
get_filename_component(LR24_KEY_DIR "${LR24_KEY}" DIRECTORY)
set(LR24_HEADER "${CMAKE_CURRENT_BINARY_DIR}/lr24_key.h")
execute_process(COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/make_radio_key.py"
                "${LR24_KEY}" "${LR24_HEADER}" COMMAND_ERROR_IS_FATAL ANY)
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
             "${LR24_KEY}" "${CMAKE_CURRENT_SOURCE_DIR}/make_radio_key.py")
target_include_directories(app PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")
