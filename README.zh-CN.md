# Open Datalogger（开源野外记录器）

**面向野生动物、生态与环境野外数据采集的多 SKU 开源硬件、固件与主机端 SDK 平台**

[English](README.md) · [简体中文](README.zh-CN.md) · [兼容性矩阵](docs/compatibility.md) · [路线图](ROADMAP.md) · [贡献指南](CONTRIBUTING.md)

[![License: Apache-2.0](https://img.shields.io/badge/License-Apache--2.0-blue.svg)](LICENSE)
[![CI](https://github.com/biancayoung/open-datalogger/actions/workflows/ci.yml/badge.svg)](https://github.com/biancayoung/open-datalogger/actions/workflows/ci.yml)

Open Datalogger 是一个面向野生动物、生态与环境科研的模块化开源硬件与软件野外数据采集平台。

本平台旨在支持多种硬件 SKU、传感模态与连接方式——覆盖声学监测、视觉相机、环境与生境感知等场景。本仓库承载核心载板设计、固件、通信协议与主机端 SDK，供独立的野外应用示例与社区项目在此基础上构建。

属于 [Seeed × Interspecies](https://github.com/Seeed-Solution/seeed-interspecies) 开源硬件生态。

```mermaid
flowchart LR
    S["传感器与边缘模组<br/>(Grove I2C / 声学 / 视觉 / 环境)"] --> D["Open Datalogger 硬件 SKU<br/>(载板 + 主控固件)"]
    D --> M["本地 microSD 发件箱<br/>(原子清单 + 媒体文件)"]
    D --> W["无线 / 有线链路<br/>(BLE / LR2021 FLRC / USB / 扩展)"]
    W --> H["主机端 SDK 与 Web BLE 应用<br/>(OLP v1 + 同步工具)"]
    H --> A["CRC32 校验归档与示例<br/>(Event Store CSV/JSON)"]
```

## 支持的硬件 SKU

| SKU | 版本 | 主控与无线连接 | 固件 / 协议 | 状态 | 详情 |
| --- | --- | --- | --- | --- | --- |
| `nrf54-lr2021` | `rev-1.0` (V1.0a) | XIAO nRF54LM20A + Wio-LR2021（2.4 GHz LoRa/FLRC + BLE 5.x） | Zephyr RTOS（`0.12.x`）、OLP v1、免配对 Web BLE、CRC32 事件存储 | 台架已验证 | [硬件文档](hardware/skus/nrf54-lr2021/rev-1.0/README.md) · [台架报告](hardware/skus/nrf54-lr2021/rev-1.0/bench-report.md) |
| `_sku-template` | — | 未来新 SKU 模板（如 ESP32、Linux、LoRaWAN、Wi-Fi、蜂窝网络） | — | 模板 | [SKU 模板](hardware/skus/_sku-template/README.md) |

## 仓库结构

| 目录 | 说明 |
| --- | --- |
| [`hardware/`](hardware/README.md) | 跨 SKU 硬件规范（`common/`）、`nrf54-lr2021` `rev-1.0` 原理图 + 引脚/天线/803040 电池指南 + 实测台架报告，以及 `_sku-template/` 新 SKU 模板 |
| [`firmware/`](firmware/README.md) | `zephyr-nrf54/` 干净的 Zephyr RTOS 固件源码（`standard` 与 `vision` 双配置）、参数化构建脚本以及协议/硬件/重建文档 |
| [`sdk/`](sdk/README.md) | OLP v1 协议库（`JavaScript` + `Python`）、JSON Schema（`v1`）、Web BLE 野外伴侣应用（`en.html` 与 `index.html`）、LR2021/FLRC 同步工具（`fast_sync.mjs`、`wireless_ble_sync.mjs`）以及原子化事件存储（`event_store.py`） |
| [`examples/`](examples/README.md) | 标准化四文件应用示例模板（`_template/`） |
| [`tests/`](tests/) | 离线协议、事件存储与 Schema 单元测试（无需连接真实串口） |
| [`docs/compatibility.md`](docs/compatibility.md) | 硬件 SKU ↔ 固件 ↔ SDK ↔ Schema 兼容性矩阵 |

## 已验证参考 SKU：`nrf54-lr2021`（`rev-1.0`）

- **主控与蓝牙：** Seeed Studio XIAO nRF54LM20A（`xiao_nrf54lm20a/nrf54lm20a/cpuapp`），板载 `nPM1300` 电源管理芯片，独立 `MHF4` 2.4 GHz BLE 天线口。
- **高速无线镜像：** Wio-LR2021（独立 `SPI23`），左侧载板 `ANT1` 负责 2.4 GHz LoRa 发现与 FLRC 增量文件同步。
- **存储与扩展：** 独立 microSD（`SPI24`，禁止自动格式化以保护野外数据），`J4` 3.3 V Grove I²C，`J5` 可切换 3.3 V / 5 V Grove I²C（`0x62` @ 400 kHz）。
- **台架实测摘要**（详见[台架报告](hardware/skus/nrf54-lr2021/rev-1.0/bench-report.md)）：
  - `J5` 5 V 升压供电轨空载实测 **5.078 V**，在免配对 BLE + FLRC 无线发射并发负载下实测 **5.078 V（0.000 V 压降）**。
  - 站点端零 USB 免配对 BLE Role A（`-45 dBm`）触发 + 采集端 FLRC Role B（台架 `-49`～`-56 dBm` / 室外 `-66 dBm`）同步，**0 无线错误**，**100% 逐字节与 CRC32 校验一致**。

## 快速开始（`nrf54-lr2021` 参考 SKU）

### 1. 运行离线协议与事件存储测试

```bash
node tests/protocol.test.mjs
python -m unittest discover -s tests -p "test_*.py" -v
```

### 2. 启动 Web BLE 野外伴侣应用

```bash
python -m http.server 8080 --directory sdk
# 使用 Chrome 或 Edge 打开 http://localhost:8080/web-ble-app/en.html 或 index.html
```

### 3. 执行无线 BLE + FLRC 同步与原子化事件归档

```bash
# 站点端纯无线 BLE Role A（零 USB）-> 采集端 USB Role B
node sdk/flrc-sync/wireless_ble_sync.mjs <COLLECTOR_PORT> --out-dir ./synced-events --rate-cap 1

# 校验清单与媒体 CRC32 并导出 CSV/JSON
python sdk/event-store/event_store.py --source-dir ./synced-events --store-dir ./archive
```

### 4. 构建 Zephyr 固件（`nrf54-lr2021`）

```powershell
. .\firmware\zephyr-nrf54\tools\zephyr-env.ps1
.\firmware\zephyr-nrf54\tools\build-firmware.ps1 -Profile standard
```

> **安全提示：** 切勿提交 `.env`、`lr24.key`、`.local/`、`build-*/` 或编译生成的 `.hex`/`.bin`/`.elf` 固件文件——编译产物内嵌本地私有无线组密钥。

## 许可证与引用

本项目采用 [Apache License 2.0](LICENSE) 开源许可。若在科研或野外监测中使用本平台，请参考 [`CITATION.cff`](CITATION.cff) 进行引用。
