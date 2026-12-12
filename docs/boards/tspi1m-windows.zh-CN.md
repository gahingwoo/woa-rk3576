# 在嘉立创（立创开发板）泰山派 1M 上运行 Windows

[English](tspi1m-windows.md) | 简体中文

在泰山派 1M（RK3566，2 GB 内存，16 GB eMMC）上，从 WinPE U 盘把 Windows 11
装到 eMMC。尚未发布，这是板测流程。

![泰山派 1M 上的 Windows 11：设置，关于](../imgs/tspi1m-win11-about.png)

## 需要

- eMMC 上已有 1M 的 UEFI 固件：
  [quartz64_uefi](https://github.com/gahingwoo/quartz64_uefi/releases)
  v2.3-tspi1m.2 或更新（触摸屏需要）。
- 本仓库 `winpe.yml` 生成的 WinPE U 盘（`ci` 发布的镜像，或某次运行的
  `winpe-arm64-22621-img`），另有一个 NTFS 或 exFAT 分区放 Windows 镜像。
- 官方 Windows 11 ARM64 镜像：23H2（22631）和 24H2 及以后都可以（已测
  22631 IoT 企业版）。23H2 上 USB-A 口需要 worproject 的
  usbehci_nointerlocked：用 `tools/woa-deploy/ehci-3rdparty.sh` 放到 U 盘上，
  部署时会询问是否安装。不支持第三方精简镜像：WindowsSimplify 26120 会在
  OOBE 循环（msoobe 0x80070005）。
- SoC 上装散热片。

## 开始前：CPU 频率

Windows 在这块板上没有 CPU 调频。固件默认 1.99 GHz，不装散热片时 SoC 会到
110 C，过热复位（TSHUT）让板子反复重启。

在固件设置里把 **CPU Clock** 设为 **Custom, 1416 MHz**，并装上散热片。

## 安装

1. 把 Windows 镜像放到 U 盘上（见[获取镜像](#获取镜像)）。
2. 可选，让 Wi-Fi 和蓝牙首次开机就可用：在 Linux 上运行
   `bash tools/woa-deploy/firmware-43430.sh /media/you/WINPE`。它把 AP6212
   固件（固定版本，校验 SHA-256）下载到 `woa-firmware/brcm`。
3. 拔掉 SD 卡。把 U 盘插在**板载 USB-A 口**并从它启动。
4. 在 WinPE 命令行运行 `E:\woa-deploy\deploy-windows.cmd`（盘符可能不同）。
   选名为 `Windows 11 Pro` 的索引（只导出了 Pro 时为 1），输入 `ERASE`。
5. 拔掉 U 盘并重启。OOBE 不需要联网。

没有做第 2 步的话，首次开机后以管理员身份运行
`powershell -ExecutionPolicy Bypass -File E:\woa-drivers-rk3566\bcmwlwifi\install-firmware.ps1 -Chip 43430`
（需要联网），然后重启。

## 会安装的驱动

eMMC、SD、GPIO、I2C、LED、ADC 按键、以太网、3.1 寸屏的触摸和背光、扬声器
音频、电源键（按一下关屏、再按亮屏）、Wi-Fi（2.4 GHz）和蓝牙（需固件）、
USB 2.0 Type-A 口。

调亮度（管理员）：
`powershell -ExecutionPolicy Bypass -File C:\woa-tools\brightness.ps1 -Percent 40`

## 已知限制

- USB-A：只能用高速设备。键盘鼠标请经 USB 2.0 集线器连接，或插在扩展板的
  USB 口上。
- 以太网连接时 Windows 会断开 Wi-Fi（默认策略）。要两者同时保持，以管理员
  身份运行：
  `reg add HKLM\SOFTWARE\Policies\Microsoft\Windows\WcmSvc\GroupPolicy /v fMinimizeConnections /t REG_DWORD /d 0 /f`
- 屏幕关闭后触摸无法唤醒（Windows 的设计）。把**关闭显示器**设为**从不**。
- 显示：只有 Microsoft 基本显示驱动，没有 GPU 驱动。不能旋转屏幕。
- 没有 CPU 调频（见上）。

## 维护说明

### 驱动包

驱动包的板子 ID 是 `tspi1m`：`install.cmd W:\ tspi1m`（离线）或
`install.cmd /online tspi1m`。

### 获取镜像

微软的 ARM64 下载页提供 26H2（26300，即 24H2 内核加启用包），已不再提供
24H2 本身。UUP dump 能生成 24H2，但转换需要约 12 GB 空闲空间。

在约有 7 GB 空闲空间的 Linux 主机上：

1. 用浏览器打开
   <https://www.microsoft.com/en-us/software-download/windows11arm64>，
   选 Arm64 多版本 ISO、英语，下载（约 5 到 6 GB，链接 24 小时有效）。
   与页面上的 SHA-256 核对：`sha256sum Win11_*_Arm64.iso`。
2. 挂载并列出版本：

       sudo mkdir -p /mnt/iso
       sudo mount -o loop,ro Win11_*_Arm64.iso /mnt/iso
       wimlib-imagex info /mnt/iso/sources/install.wim   # 或 install.esd

3. 只把 `Windows 11 Pro`（第 2 步看到的索引 N）导出到 U 盘的 NTFS 分区
   （这里是 WINESD），主机上不留镜像副本：

       sudo mkdir -p /media/you/WINESD/sources
       sudo wimlib-imagex export /mnt/iso/sources/install.wim N \
           /media/you/WINESD/sources/install.wim --compress=LZX
       sudo umount /mnt/iso

   单个 Pro 索引约 4 到 5 GB，放得下 8 GB 分区。空间紧张时之后删掉 ISO。

选 Pro：安装不需要密钥，可用本地账户。不要选 N 版和单语言版。
