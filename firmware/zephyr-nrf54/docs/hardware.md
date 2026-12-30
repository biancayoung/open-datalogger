# 载板 V1.0a 原理图与固件映射

[用 KiCad 10 打开工程](../hardware/KiCad/Open%20Datalogger.kicad_pro) · [顶层原理图](../hardware/KiCad/Open%20Datalogger.kicad_sch) · [8 页 PDF](../hardware/Open-Datalogger-V1.0a.pdf)

交接包包含 1 个顶层文件与 7 个子页，保留了原有文件名。第 3 页为系统框图，第 4 页为供电框图，第 5～8 页分别为电源、XIAO、Wio-LR2021 和外设。用 KiCad 10.0.0 从包内文件导出网表，得到 135 个网络和 261 个元件条目，其中 47 个标记为 DNP。实际贴装请以装配清单和实板为准。

## 已确认的总线与 GPIO

XIAO nRF54LM20A 插座的 U10 符号：数字 1–11 为 D0–D10；19–31 为 D15–D27；D11–D14 另列。按原理图连接计算：

| 功能 | U10 | nRF GPIO | 备注 |
|---|---|---|---|
| SD_EN | D0 | P1.0 | SD 电源负载开关 U17，默认下拉 |
| SD_DET | D1 | P1.31 | 1M 上拉；卡插入时预计拉低，需卡座资料验证 |
| LoRa_BUSY | D2 | P1.30 | U13 BUSY |
| LoRa CS | D3 | P1.29 | 网络名 RF_NNS，不是 NFC |
| Grove SDA0 | D4 | P1.3 | 主 I²C |
| Grove SCL0 | D5 | P1.7 | 主 I²C |
| UART TX / RX | D6 / D7 | P1.8 / P1.9 | 外部传感器链路 |
| LoRa SCK/MISO/MOSI | D8/D9/D10 | P1.4/P1.5/P1.6 | 模块默认 SPI23 |
| Power_5V_EN | D12 | P3.1 | 必须先于 SD、LoRa、Device_3V3 |
| Grove_OE | D19 | P0.0 | U11 I²C 电平转换器使能 |
| Device_PWR_EN | D20 | P0.1 | SD 和 UART 域的上级 3.3V 电源 |
| Grove_Power_Control | D21 | P0.2 | U16 电源选择；实板验证 PR1=1 → Device_3V3（3.3V），PR1=0 → VDD_5V |
| LoRa_PWR_EN | D22 | P0.3 | U13 电源 |
| LoRa_RST | D23 | P0.4 | U13 RESET |
| LoRa_IRQ | D24 | P0.5 | U13 DIO8 |
| Uart_Grove_EN | D25 | P3.9 | UART 电平转换器使能 |
| CHRG_STA / DONE | D26 / D27 | P3.10 / P3.11 | CN3165 开路状态、100K 上拉，低有效 |

上述映射使用 XIAO 连接器的 D 引脚到 SoC GPIO 对照，而非直接把 U10 符号数字当作 GPIO 编号。原理图中的 U10 型号与连接器版本仍需实板核对，尤其是电源选择逻辑。

## SD 卡

- J6 CMD = MOSI / D17（P3.6），DAT0 = MISO / D16（P3.5），CLOCK = SCK / D15（P3.4），CD/DAT3 = CS / D18（P3.7）。
- SD 使用 SPIM24，独占 `cs-gpios`，保持片选跨多块传输；与 LoRa 的 SPI23 完全分离。
- 电源顺序：D12 开 MP3421GG 升压 → D20 开 Device_3V3 → D0 开 TF_CARD_PWR；sdhc-spi-slot 负责最后一次 SD_EN 开关与上电延时。
- 不自动格式化。`FS_MOUNT_FLAG_NO_FORMAT` 与 `CONFIG_FS_FATFS_MOUNT_MKFS=n` 避免误擦数据。
- 外部 `DAT1/DAT2` 仅有上拉，未用于 SPI；不要把它们误写成四线 SD 驱动。
- 卡座检测极性尚未实测，而 Zephyr 的 SPI SDHC 驱动把检测脚的高电平固定当作有卡，所以 SDHC 节点不配置 `cd-gpios`。`storage.c` 在成功挂载后记录 SD_DET 的电平，之后以电平变化判断拔卡；主循环每 250 ms 检查检测脚，未挂载时失败退避最多 3 秒。确认电平和插拔检测仍需实板验证。

## Grove 与传感器

- J4 是实际可用的主 I²C Grove 端口：D4/D5，VCC 来自 Grove_IIC_Power；上拉也在此电源域。
- J5 的 SCL 网表标签为空（`/07 Peripheral/<NO NET>`，`J5.1-U11.11-R66.1` 三点互通）。D19/Grove_OE 拉高后，D14/P3.3 和 D13/P3.2 经 U11 的通道 3、4 分别连接 J5 SCL 和 SDA。已隔离 J4 的样板在 D21/PR1=0 时实测可读 0x62 的设备身份，详见 [Vision AI V2 使用说明](../tools/vision/README.md)。J4/J5 共用电源，原版直连路径和上拉未隔离时不要切到 5 V。
- UART0 经 TXB0302 到 TP30/TP31，但这两个 TP 标为 DNP，当前没有焊接的 Grove UART 连接器。视觉 UART、声音事件模块需要修改/补装连接硬件。
- Grove Vision AI V2 可在模块端运行模型，主控只收事件。其 Grove 为 I²C，官方 SSCMA 库地址 `0x62`、400 kHz；UART 默认速率与 Grove 接口不能直接混用，需按实物验证。
- reCamera 资料中 UART 是 debug console；主控集成的官方路径为 HTTP/局域网，而非通用 Grove UART。当前主固件没有集成 reCamera 图像采集。
- ReSpeaker 不同型号的音频路径为 USB 或 I²S，不是 Grove UART/I²C 音频。需要连续录音时应改硬件/接口，首版优先声音事件模块。
- 温湿度模块需明确 I²C 版本（如 SHT31/SHT4x），不能误选单总线 DHT11/DHT22。载板实测确认模块使用 SHT4x 协议（0x89 序列号命令），融合固件已启用 `sensirion,sht4x` 节点；SHT3x 节点保留禁用，二选一启用。开机供电序列（D12 → 10ms → D20 → D21=1 → 100ms）在固件 POST_KERNEL 阶段先于传感器驱动 init 执行。

## 电源、无线与当前限制

- 太阳能输入 → 充电 CN3165 → BAT+；USB/电池通过 U5 合路到 VSYS，U8 升压供外设。控制链路如上。
- 电池电压接 U10 VBAT（pin 40）：网表核查确认路径为 J3 LiPo → FB1 → BAT+ → Q4 P-FET → R65(0R) → U10.40，载板无分压电阻，也无模拟量到任何 XIAO D 脚；nRF54L20 的 SAD 无内部 VBAT 通道（只有 Avdd/Dvdd/Vdd）。因此电压由 XIAO 板载 nPM1300 gauge 读取（模块内部位带 I2C P1.17/P1.18，地址 0x6b，Zephyr `nordic,npm1300-charger`），固件每 5 s 刷新；百分比需选定电池与放电曲线后再标定，当前显示未知。
- CN3165（DFN-8，`00-参考设计资料/310032389_CONSONANCE_CN3165_Datasheet.pdf`）充电指示：CHRG(7)→D26/P3.10、DONE(6)→D27/P3.11，漏极开路低有效，载板 100K 上拉。真值表：CHRG 低=充电中；DONE 低=充电结束（**无电池时同态**）；双高=未充电（欠压锁存/输入低于电池/温度异常）。
- 没有电流检测或太阳能输入电压 ADC，无法仅靠软件给出真实充放电功率。
- LoRa_PWR_EN（D22/P0.3）控制独立电源。RESET（D23/P0.4）低有效，BUSY（D2/P1.30）使用有界等待。启动自检只读 `GET_VERSION`，两机同步才启用无线收发。
- 主固件 0.8.0 使用 Wio-LR2021 的 HF 端口 U13.13 → L2 → ANT3，工作在 2445 MHz，LoRa 发现与 FLRC 传输共用射频通路。SPI23 以 8 MHz 驱动 LR2021，SD 使用独立的 SPI24，卡识别完成后的数据时钟上限为 8 MHz。识别阶段保留驱动的低速时钟。两台载板都应先接好 ANT3 的 2.4 GHz 天线。ANT2 对应 Sub-GHz。手机 BLE 使用 XIAO 主控自身的天线。参见[驱动与硬件依据](../open_logger/vendor/lr20xx_driver/README.md)。
- 同步时要求共享电源和 SD 就绪。固件记住 LoRa 开关状态，启动独立电源并复位无线模组，结束或取消后恢复原状态，保留 SD 等共享电源。实板验证见[双机同步](integration.md)。
- NFC 匹配电容和天线测试端未贴装，本阶段完全不使用。

## 需要硬件确认的阻断项

1. U10 D19/D23、D20/D24 的重复 GPIO 映射；U10 模块原理图与实际 nRF54 pin map。
2. MP3421GG 的实际输出电压（不可只凭网络名 VDD_5V 判断）；Grove_IIC_Power 选择 5V 时，MCU 侧电平转换是否完整。
3. TPS2116 PR1/MODE 的有效逻辑（3.3V 方向已实板验证；5V 方向与 MODE 外部上拉仍需电表复核）、ST-TF-003J 卡检测的有效电平。
4. TP30/TP31 的焊接/连接器方案；J5 SCL 的空标签导线是否按设计修正。
- 原生 USB HS 控制器在 XIAO 板级 DTS 已启用，但载板 XIAO 插座不引出其 D+/D- 焊盘。需要在 XIAO 真机上做 USB 枚举测试；当前可靠通道为 SAMD11 USB-UART，115200 仅是首版可靠速率，不应当宣传为高速 USB。
6. K2 所接 SHPHLD 是否可作为用户按钮 GPIO，供后续 BLE 配对授权使用。
