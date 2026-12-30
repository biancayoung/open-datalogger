# LZ4 1.10.0

Source files and license were taken from the local Zephyr workspace at
modules/lib/gui/lvgl/src/libs/lz4. This copy removes the LVGL wrapper,
maps the freestanding memory primitives to standard C, and sets the
hash-table memory parameter to 13. The codec uses no malloc. The transfer
worker supplies its own static LZ4_stream_t. Blocks are independent.

The BSD 2-Clause license is included in LICENSE.txt. Include it when
redistributing the firmware.
