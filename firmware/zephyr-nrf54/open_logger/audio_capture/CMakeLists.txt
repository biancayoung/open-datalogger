# SPDX-License-Identifier: Apache-2.0
cmake_minimum_required(VERSION 3.28.0)
set(DTC_OVERLAY_FILE "${CMAKE_CURRENT_SOURCE_DIR}/audio_capture.overlay")
find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(open_logger_audio_capture)

target_include_directories(app PRIVATE ../include)
target_sources(app PRIVATE src/main.c ../src/olp.c)
