# Semtech LR20xx driver used by Open Logger

The unmodified sources, dependent headers and [Clear BSD license](LICENSE.txt)
come from the Zephyr workspace's [LoRa Basics Modem driver at commit
a8ddc544043e72807cf7db532478e1dda734ae7c](https://github.com/zephyrproject-rtos/lora-basics-modem/tree/a8ddc544043e72807cf7db532478e1dda734ae7c/lbm_lib/smtc_modem_core/radio_drivers/lr20xx_driver),
identified by upstream as v1.3.0-rc2. Include the license with binary releases.
Only the modules listed in [lr24.cmake](../../lr24.cmake) are linked.
The [Zephyr port](../../src/lr24_radio.c) provides the SPI HAL for one worker.

## Hardware profile

- On Open Datalogger V1.0a the Wio-LR2021 module U13 uses pin 13 for HF.
  Connect a suitable 2.4 GHz antenna to ANT3 before transmission. ANT2 goes
  to the sub-GHz port. The MCU's Bluetooth antenna is separate.
- This is a [switchless module](https://wiki.seeedstudio.com/wio_lr2021_introduction/).
  DIO8 is used as IRQ. The [Wio module datasheet, pages 5 and 8](https://files.seeedstudio.com/wiki/Wio-LR2021/res/Wio-LR2021%20Module%20Datasheet.pdf)
  specifies the onboard 32 MHz TCXO and typical internal VTCXO of 3.0 V.
  Allow 5 ms for startup, in 32 MHz clock steps. Verify the TCXO and supply
  on other board revisions before using this profile.
- The 2445 MHz HF PA profile uses the 0 dBm row of the [Semtech reference
  power table](https://github.com/Lora-net/SWL2001/blob/master/lbm_examples/radio_hal/lr20xx_pa_pwr_cfg.h)
  and the [Wio reference board's HF table](https://github.com/DavidDu-Seeed/wio-lr2021-dev-kit-zephyr/blob/main/boards/seeed/wio_lr2021_dev_kit/wio_lr2021_dev_kit_procpu.dts#L307-L341).
  The half-dBm command code is 4, HF duty cycle 30 and ramp time 48 µs.
  These are nominal settings. Actual power and antenna gain require measurement.
- [Semtech datasheet](https://files.seeedstudio.com/products/100015571/LR20xxDatasheet_V2_2.pdf)
  documents the LR20xx packet engine. Both endpoints discover one another using LoRa SF9, 500 kHz
  bandwidth, coding rate 4/5, 16 preamble symbols, explicit header, payload CRC,
  standard IQ and sync word 0x12. After discovery the control channel uses
  FLRC 260 kbps. Each data window can run at 260, 650, 1300 or 2600 kbps
  with 3/4 coding, a 32-bit preamble, four-byte sync word and three-byte CRC.
  After front-end calibration the port enables the extended TX/RX FIFOs
  (datasheet section 5.3.3), checking the offsets and size fields before use.
  Data frames carry up to 448 file bytes and a four-byte block checksum.
  The first pass may omit forward error correction only for negotiated
  high-margin 2600 kbps bursts. Retries retain 3/4 coding. Burst mode
  preloads one encrypted successor during TX and drains continuous RX.
  The authentication tag and physical CRC are retained at every rate.
- The power manager asserts reset during power-up and releases it before
  `lr24_open()`. Radio initialization reads the chip version, configures and
  calibrates the HF path, and checks the error flags before enabling transfers.
  During a session, both receive and transmit fall back to standby XOSC.
  `lr24_close()` leaves standby RC and releases the BUSY and IRQ inputs.
  The port does not request radio sleep or use the optional reset and wake HAL.
