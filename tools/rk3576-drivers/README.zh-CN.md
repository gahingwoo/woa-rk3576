# RK3576 Windows 驱动包

[English](README.md) | 简体中文

RK3576 板子的全部 Windows 驱动打成一个 zip：`rk3576-drivers-arm64-<版本>.zip`，一个版本号，一个安装脚本。
Maskrom Studio 按所选的板子安装它。从 [0.6.3 正式版](https://github.com/gahingwoo/woa-rk3576/releases/tag/0.6.3)下载
（[`ci` 预发布版](https://github.com/gahingwoo/woa-rk3576/releases/tag/ci)里是 `main` 未经测试的构建）。

## 里面有什么

哪个驱动装到哪块板子，由 `drivers.tsv` 决定。简单说：

- 所有板子：eMMC、SD/SDIO、GPIO、I2C、DMA、以太网、SPI、视频解码（VDPU383）、SARADC 按键、
  40-pin UART、LED、音频（SAI 总线、ES8388 codec、HDMI 和 codec 端点）、不需要驱动的设备
  （`rk3576-null`：RK806、引脚控制器、RTC、UART2、PCIe DBI）、GPU（maliwddm）和 NPU（rknpu）。
- JLCLab (LCKFB) TaishanPi 3M：另有 GT9271 触摸屏和蓝牙。
- CM5-IO 和 ROCK 4D：另有 RK806 电源键。ROCK 4D：HAT EEPROM。
- 仅 Windows 10 上的 CM5-IO 和 ROCK 4D：NVMe（`rk3xnvme`；自带的 stornvme 在那里会蓝屏）。
  装到 Windows 10 时还会从 `PCI\CC_010802` 的 DriverDatabase 条目中删去 `stornvme.inf`
  （离线用 `win10-nvme.cmd W:\`，在线由 SYSTEM 任务完成），见[它的 README](../../drivers/storage/rk3xnvme/README.md)。
  自己调用 DISM 而不用 `install.cmd` 的工具，要在 DISM 之后运行 `win10-nvme.cmd W:\`。
- TaishanPi 3M 和 CM5-IO：Wi-Fi，带下层过滤驱动 `bwlsdflt.sys`：Windows 10 上是 `bcmwlwdi`（WDI），
  Windows 11（到 23H2）上是 `bcmwlwifi`（WiFiCx）。
- TaishanPi 3M 和 CM5-IO：蓝牙（`bcm4345bt`）。
- 可选（`/optional`）：ROCK 4D 的 Wi-Fi（AIC8800D80，未测试）：Windows 11（到 23H2）用
  `aic8800usb`（WiFiCx），Windows 10 用 `aic8800wdi`（WDI）。需要固件（`install-firmware.ps1`）和 Stage 2
  （[docs/dev/aic8800.zh-CN.md](../../docs/dev/aic8800.zh-CN.md)）。

Windows 10（19041 到 19045）和 Windows 11 各装适合自己版本号的驱动：Windows 10 上以太网用
`dwc_eqos10`（NetAdapterCx 2.0），不用 `dwc_eqos`。目标 Windows 版本还没有构建的驱动，`install.cmd` 会逐个说明。

固件没有发布对应设备的驱动不会绑定任何东西。驱动包是测试签名的，`certs\` 里是签名证书。

## 安装

必须打开测试签名（`bcdedit /set testsigning on`）。

装进正在运行的 Windows，在管理员命令提示符里运行，然后重启：

    install.cmd /online rock4d
    shutdown /r /t 0

它只暂存驱动（`pnputil /add-driver`，从不加 `/install`：现在什么都不会启动），
并把没有驱动或驱动比包里旧的设备标记为下次启动时重装，现在不在线的设备也标记（回来时重装）。它从不标记 SD/eMMC 主控（dwcsdhc、dwcmshc），
因为 Windows 可能正从它们启动；以太网卡只有在没有驱动时才标记。对 SD/eMMC 主控，它改为把服务的 ImagePath
指向 DriverStore 里新包的 `.sys`，下次启动时这个服务的所有设备都加载新映像。只有新 INF 与旧 INF 仅 DriverVer 不同时才这样做，
否则新驱动要靠离线安装。日志里有在 WinPE 下撤销的命令。在没有设备绑定新包之前，不要从 DriverStore 删除它（`pnputil /delete-driver`）：服务正从它运行。

重启两分钟后，一个 SYSTEM 计划任务（`rk3576-drivers-verify`）检查每个被标记的设备，以及驱动包匹配的其他在线设备（重启后设备可能换了实例 ID），是否用上了新驱动，并用 `sc qc` 检查 SD/eMMC 主控服务是否在新映像上。
没用上的设备会再标记一次，需要再重启一次：没有用户登录时任务自己重启 Windows，有人登录时只提示
（消息、登录时的提示、应用程序事件日志）。之后任务删除自己。日志在 `%ProgramData%\RK3576\drivers\verify-bound.log`。

从 0.6.1 之前的驱动包升级时，旧的音频设备（`CSAUDIO\RK&CLTR\0` 等）会留下来，Windows 会在它们之后给新端点编号（“Microphone (4- Rockchip I2S Audio (WDM))”）。同一个任务会删除这些不在线的旧实例及其端点，并重新编号；名字在下次重启后生效。

想先看会标记哪些设备（不做任何改动）：

    powershell -ExecutionPolicy Bypass -File install-online.ps1 -Board rock4d -Plan

装进没有运行的 Windows（在 WinPE 里，`W:` 下有 `W:\Windows`）：

    install.cmd W:\ cm5io

DISM 把驱动包放进镜像的 DriverStore。它是否会把已有的 SD/eMMC 主控服务切到新映像，还没在板子上确认过：
首次启动后运行一次 `install.cmd /online <board>`，没切过去它就切，已经切过去则什么也不做。它还会删除旧的音频设备（见上）。

板子写 `tspi3m`、`cm5io` 或 `rock4d`。

## Wi-Fi 固件和蓝牙 patchram

Broadcom 固件不允许再分发，所以不在驱动包里。`install-firmware.ps1` 从固定的提交下载它，校验 SHA-256，
写到 `System32\drivers\brcm`；已经在位的文件保持不动。它也下载蓝牙 patchram（`BCM4345C5.hcd`、`BCM4362A2.hcd`）；
没有它，控制器跑 ROM 固件。`install.cmd` 安装 `bcmwlwdi`、`bcmwlwifi` 或 `bcm4345bt` 时会运行它：
在线安装总会运行，离线安装要有 PowerShell 和网络（普通 WinPE 两样都没有）。否则在第一次启动后用管理员身份运行，然后重启：

    powershell -ExecutionPolicy Bypass -File install-firmware.ps1 -Chip 43456   （TaishanPi 3M）
    powershell -ExecutionPolicy Bypass -File install-firmware.ps1 -Chip 43752   （CM5-IO）

Windows 10 on Arm 的 Windows PowerShell 是 x86 程序；这时脚本经 `Sysnative` 写入，文件会到真正的 `System32`。

`drivers\bcmwlwdi` 和 `drivers\bcmwlwifi` 里也各有一份，给只暂存驱动文件夹的工具用（Maskrom Studio 的首次启动从那里运行它）。INF 没有列出它，所以目录文件、DISM 和 pnputil 都不管它。

## Windows 10 上板检查（ROCK 4D）

还没在 ROCK 4D 上跑过。把包 `install.cmd W:\ rock4d` 装进 19045 镜像后（或 `/online` 再重启）：

1. `pnputil /enum-devices /problem` 里没有 RK3576 设备（代码 10、31、39）。
2. `Get-PnpDevice -PresentOnly | ? Status -ne OK` 除了故意不装驱动的设备外为空。
3. NVMe：磁盘用的是 `rk3xnvme` 而不是 stornvme；来回拷几 GB 不蓝屏。
4. 以太网（`dwc_eqos10`）：拿到 DHCP 地址，能 ping 通网关。
5. 电源键（`rk806pwrkey`）按电源选项生效；LED（`rkled`）闪；`tools\eeprom` 能读 HAT EEPROM（`rkeeprom`）。
6. HDMI 音频和 codec 有声；SARADC 按键和耳机检测可用；`vdpu383test` 能解码；40-pin UART 和 SPI 示例能跑。
7. 前面板 USB 和蓝牙（系统自带驱动）：键盘可用，手机能配对。

第一次启动时设 `AutoReboot=0` 并准备好救援 Windows，蓝屏信息才能看清。

## 构建

`.github/workflows/drivers.yml` 用同一个提交构建并签名本仓库的驱动（`build-woa.ps1`），
从 wddm-mali-g52 和 woa-rk3576-npu 最近一次成功的构建取 maliwddm 和 rknpu，再运行 `assemble.py`；Windows 10 会装到的驱动若要求高于 KMDF 1.31，它会报错（GPU 和 NPU 只警告）。
`test_assemble.py` 测试它；工作流还会在 Windows runner 上为每块板子规划一次在线安装，
并用 `test_online.ps1` 拿虚构的设备跑一遍重启后的检查。
