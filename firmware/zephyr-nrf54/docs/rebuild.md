# 在另一台电脑重建 Open Logger

2026-12-18 软件快照　·　固件 0.12.0　·　客户端 1.9.0　·　XIAO nRF54LM20A / Open Datalogger V1.0a

[返回交接说明](../00-软件交接说明.html)　·　[原工程概览](../README.md)　·　[集成操作和实测边界](integration.md)　·　[OLP 协议](protocol.md)

## 1　解压与检查

先把整个 `OpenLogger-Software` 解压到短路径，例如 `D:\OpenLogger-Software`。路径不要含空格。以下命令在此目录用 PowerShell 执行。请保留 `open_logger/modules/` 下的视觉与 SD 镜像源码。目录层级过深时，Windows 可能无法创建 `lll_prepare_pipeline.c.obj.d` 等文件，请移到盘符下的短路径再编译。接收后第一次修改前运行校验。

```powershell
python -B .\tools\verify-handoff.py
node --test .\tests\protocol.test.mjs .\tests\integration.test.mjs
```

校验程序只依赖 Python 标准库，读取 [SHA256SUMS.txt](../SHA256SUMS.txt)。期望显示 `0 missing or changed`。Node 测试不接硬件。要先查看界面，可用桌面 Chrome / Edge 打开 [离线上位机](../OpenLogger/index.html) 进入演示模式。更多操作见 [使用说明](../OpenLogger/使用说明.txt)。

## 2　固件工具链

| 项目 | 本次使用的环境 |
| --- | --- |
| 系统与板型 | Windows，`xiao_nrf54lm20a/nrf54lm20a/cpuapp` |
| Zephyr | 4.5.99，提交 `c0c6a148d4a0e9204314b2c89dfc422ff22dbaa6`。[主要模块的实际提交](zephyr-modules.csv) 与该提交的 west 清单一致 |
| 编译 | Zephyr SDK 1.0.1，arm-zephyr-eabi GCC 14.3.0，CMake 4.4.4，Ninja 1.13.2，另需 Git、gperf、dtc |
| Zephyr Python | 3.12.10，west 1.5.0 |
| 应用侧 | Node.js 24.14.0，Python 3.11 系列。APK 用 JDK 21.0.10、Android SDK Platform 36、Build Tools 36.0.0、pywin32 311 |

SDK、Zephyr 工作区、Python 虚拟环境和 Android SDK 需在接收机安装。本次在已安装的工具链上验证了干净源码编译，未在空白系统从零安装工具链。已有匹配的 Zephyr 工作区可直接核对 `git -C $env:ZEPHYR_BASE rev-parse HEAD`。新建环境时，以下示例采用原机布局，要求目标目录尚未使用。准备好 Git、Python 3.12、SDK、CMake、Ninja、gperf 和 dtc 后再运行。下载源码和模块需联网。

```powershell
$ws = Join-Path $HOME 'zephyrproject'
New-Item -ItemType Directory -Path $ws -ErrorAction Stop
py -3.12 -m venv "$ws\.venv312"
$py = "$ws\.venv312\Scripts\python.exe"
& $py -m pip install west==1.5.0
git clone https://github.com/zephyrproject-rtos/zephyr.git "$ws\zephyr"
git -C "$ws\zephyr" checkout --detach c0c6a148d4a0e9204314b2c89dfc422ff22dbaa6
Push-Location $ws
try {
    & $py -m west init -l zephyr
    & $py -m west update
    & $py -m pip install -r .\zephyr\scripts\requirements-base.txt
    & $py -m west zephyr-export
} finally {
    Pop-Location
}
```

检查 [zephyr-env.ps1](../tools/zephyr-env.ps1) 中的 `$Workspace`、`$ToolsDir`、`$Sdk` 参数或对应环境变量（`ZEPHYR_WORKSPACE`、`ZEPHYR_TOOLS_DIR`、`ZEPHYR_SDK_INSTALL_DIR`）。已有独立环境时，先确认 `west topdir` 和 `$env:ZEPHYR_BASE` 正确，在下一节的命令末尾加 `-UseCurrentEnvironment` 即可跳过本机脚本。

**原机的两处 Zephyr 改动**见 [OpenOCD 配置差异](zephyr-openocd-windows.patch)。`board.cmake` 禁用了烧录过程中的 GDB、TCL 和 Telnet 端口，`support/openocd.cfg` 改用本机绝对路径加载 `openocd_nrf54l.cfg`。这是原环境快照，构建脚本不会修改 SDK 或自动应用该补丁。仅在需要复现原机烧录流程时对照，先核对自身 Zephyr 路径。

## 3　编译主固件

**需要与已部署设备互通时，请在首次编译前确认无线组密钥的保管人。** 通过受控渠道取得原 16 字节文件，放在 `open_logger/.local/lr24.key`。缺少该文件时 [生成脚本](../open_logger/make_radio_key.py) 会在首次 CMake 配置时生成新组密钥。新组可从同一源码目录编译两台设备，按各自硬件选固件。只有密钥相同才能同步。请单独备份密钥，不要将其或带密钥的构建产物放入代码仓库。

```powershell
# 只编译普通载板
.\tools\build-firmware.ps1 -Profile standard

# 需要同时重建两个版本时使用这一条
.\tools\build-firmware.ps1 -Profile both
```

[构建脚本](../tools/build-firmware.ps1) 默认只编译标准版，`-Profile vision` 单独编译相机版。它不会执行烧录。输出目录中另有 ELF 和 BIN。

| 参数 | 硬件与配置 | HEX 路径 |
| --- | --- | --- |
| `standard` | 普通载板，3.3 V，默认 `prj.conf` | `open_logger/build-handoff-standard/zephyr/zephyr.hex` |
| `vision` | J4 已隔离且空置，J5 接 5 V Grove Vision AI V2，叠加 `vision.conf` | `open_logger/build-handoff-vision/zephyr/zephyr.hex` |

相机版开机即选择 5 V。**未隔离 J4 的载板只能用标准版。** 两款固件均可担任发送或接收角色。烧录前核对 V1 CMSIS-DAP 或 V2 MCUboot 板型和探针，参考 [硬件映射](hardware.md) 与 [集成说明](integration.md)。旧文档中的端口和探针号只对应当时的样板。

主工程直接编译 `open_logger/modules/vision/` 和 `open_logger/modules/sd_mirror/` 中的源码。第三方源码和许可证见 [LR20xx](../open_logger/vendor/lr20xx_driver/README.md) 和 [LZ4](../open_logger/vendor/lz4/README.md)。相机手部姿态模型在 `tools/vision/models/hand.tflite`，来源和使用条件见 [相机说明](../tools/vision/README.md)。

## 4　客户端与测试

在新的普通 PowerShell 窗口中执行，避免 Zephyr 虚拟环境影响 Python 包选择。

| 目标 | 命令和输出 |
| --- | --- |
| 离线 USB 上位机 | `node .\tools\build-offline-app.mjs`，生成 `OpenLogger/index.html` 及同内容的 `OpenLogger.html`，无需 npm 安装 |
| 手机及桌面网页 | `.\tools\serve-apps.ps1`，访问 `http://localhost:8080/apps/mobile/` 或 `/apps/desktop/`。手机接入和 HTTPS 要求见 [README](../README.md) |
| Android | 先设置 `JAVA_HOME`、`ANDROID_HOME`，在 Windows Python 环境安装 `python -m pip install pywin32==311`。执行 `python .\tools\build-apk.py`，输出 `OpenLogger/OpenLogger.apk` |
| reCamera USB | `python -m pip install -r .\tools\recamera_usb\requirements.txt`，然后 `python -B .\tools\recamera_usb\test_usb.py -v`。实机步骤见 [reCamera 说明](../tools/recamera_usb/README.md) |
| 浏览器模拟 | 运行下方命令。覆盖桌面和手机页面，使用模拟设备 |
| SD 报告 | `python -B .\output\sdio\report.py`，用保留的 18 份 JSON 重新生成报告和 CSV，不访问硬件 |
| 无线与视觉仿真 | 使用 QEMU `mps2/an385`。步骤见 [无线测试](../tests/lr24/README.md) 和 [视觉测试](../tools/vision/README.md)。无线测试会格式化模拟内存盘，仅供仿真 |

```powershell
$url = [System.Uri]::new((Resolve-Path .\OpenLogger\index.html).Path).AbsoluteUri
node .\tests\browser-smoke.mjs "C:\Program Files\Google\Chrome\Application\chrome.exe" $url
```

**签名与覆盖升级**　随包的 [OpenLogger-1.9.0.apk](../OpenLogger/OpenLogger-1.9.0.apk) 是原签名安装包，仅更改文件名以避开脚本输出路径。包名 `com.seeedstudio.openlogger`，versionCode 10。原签名证书 SHA-256 为 `9b42a3ee96cf5861ee553d73294537be8b3acf0f63fdc3598dc38cbfcce9f944`。原密钥库在原 Windows 用户的 `.android/open-logger`，口令由 DPAPI 保护。需要覆盖升级时请由原签名环境或获授权的签名负责人处理。新机器首次独立构建会生成新的签名材料，生成的 APK 不能直接覆盖原签名版本。

## 5　换机时容易遗漏的事项

- 本机的标准版和相机版编译均成功。CMake 提示 Zephyr 的 `drivers__bluetooth` 空库被排除，临时目录较深时还会提示目标文件路径接近长度限制。请选择短路径。本次未对新编译的固件做实板 BLE 验证。

- `tests/board-pair.mjs` 及双板测速脚本会检查设备标识。部分实板测试会写入接收卡镜像，执行前先核对端口和设备并备份数据。
- [主固件结构](architecture.md) 与 [协议](protocol.md) 可用于定位具体功能。`tests/lr24/lr24_key.h` 仅含 Ztest 仿真的全零常量，实际部署的组密钥及生成的头文件不在包内。
- 载板资料可从 [KiCad 顶层原理图](../hardware/KiCad/Open%20Datalogger.kicad_sch) 或 [PDF](../hardware/Open-Datalogger-V1.0a.pdf) 查看。独立演示、历史测速补丁、编译缓存、PCB、个人配置及签名私钥均未打包。
