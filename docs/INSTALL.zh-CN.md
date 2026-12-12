# 安装 Windows

[English](INSTALL.md) | 简体中文

用本仓库的 WinPE U 盘，把 Windows 11 23H2 装到 ArmSoM CM5-IO 或 JLCLab (LCKFB) TaishanPi 3M 的 eMMC 上。两块板都板测过。Radxa ROCK 4D 没有 eMMC，Windows 装在 NVMe 上，见[它的说明](#radxa-rock-4d)。新板子请从 [edk2-rk3576](https://github.com/gahingwoo/edk2-rk3576/blob/main/README.zh-CN.md) 开始。[Maskrom Studio](https://github.com/gahingwoo/maskrom-studio) 可以在电脑上通过 USB 完成同样的安装（仅 CI）。

## 用哪个版本

RK3576 是 ARMv8.0。Windows 11 24H2 及以后的版本需要 ARMv8.1 原子指令，跑不了。

| 目标 | 版本号 | |
|---|---|---|
| Windows 10 ARM64 22H2 | 19045 | 应该能用，没试过 |
| Windows 11 23H2 | 22631 | 可用，这里测试的就是它 |
| Windows 11 24H2 及以后 | 26100+ | 启动不了 |

`dism /Get-ImageInfo` 可以查看映像的版本号。安装脚本会拒绝 25999 以上的版本。

## 为什么不用 Windows 安装程序

安装程序看不到 eMMC（没有它的控制器驱动），会因为没有 TPM 2.0 和安全启动而拒绝这些板子，还会嫌 CM5-IO 的 eMMC 小于 64 GB。装好的系统从第一次启动起也需要测试签名模式。所以改用本仓库的 WinPE，通过 DISM 写入系统映像。

## 需要准备

- [edk2-rk3576](https://github.com/gahingwoo/edk2-rk3576/releases/latest) 的固件，**以完整映像**写到 eMMC
  （这样才会建立脚本要检查的固件分区）。用浏览器：[flash.gahingwoo.com](https://flash.gahingwoo.com/)，选
  "UEFI firmware, whole image"。方法见 [edk2-rk3576 刷写固件](https://edk2.gahingwoo.com/flash.zh-CN.html)。
- 本仓库[最新正式版](https://github.com/gahingwoo/woa-rockchip/releases/latest)（0.6.3）的 WinPE 映像，以及一个装得下它和 `install.wim` 的 U 盘。
- Windows 11 23H2 ARM64 ISO 里的 `install.wim` 或 `install.esd`。
- 一个 USB 键盘。TaishanPi 3M 还需要 HDMI 显示器或立创的 DSI 屏。

不要用旧版本：0.3.0 之前（TaishanPi 3M）或 0.4.0 之前（CM5-IO）的固件，以及 0.1.0 的驱动，把 eMMC 跑在 148.5 MHz，可能悄悄损坏文件。

请用 edk2-rk3576 [0.6.2](https://github.com/gahingwoo/edk2-rk3576/releases/tag/0.6.2) 固件，最低 0.5.0。更早的版本在 ROCK 4D 上启动不了 Windows，在 TaishanPi 3M 上没有触摸、蓝牙、音频和 USB-C。

装好后的布局：eMMC 第 1 分区是固件（不动），eMMC 其余部分是 Windows，NVMe（如果有）不动。

## 步骤

1. 把 WinPE 映像写进 U 盘。它只有一个 515 MB 的 FAT32 分区 `WINPE`，里面有 `woa-deploy\`、`woa-debug\` 和放已签名驱动的 `woa-drivers\`；U 盘其余空间未分配。
2. 在未分配的空间里建一个 exFAT 或 NTFS 分区，把 `sources\install.wim`（或 `.esd`）复制进去。FAT32 放不下它。
3. 取出板子上的 SD 卡。脚本看到不止一个 SD/eMMC 磁盘就会停下。
4. 把 U 盘插到 USB-A 口。（TaishanPi 3M 的 USB-C 口只对上电前插好的设备有效。）
5. 上电，打开固件的启动菜单，从 U 盘启动。
6. 等信息收集程序跑完，它会显示 U 盘的盘符。
7. 用这个盘符运行：

   ```
   E:\woa-deploy\deploy-windows.cmd
   ```

8. 提示时输入 `ERASE`。
9. 完成后拔掉 U 盘，重启。

Windows 会完成初始设置（不联网也能完成），进入桌面，右下角显示"测试模式"。

脚本日志在 U 盘的 `woa-deploy\deploy.log`。

## 脚本做了什么

1. 找到 eMMC（唯一一个 `SD\` 磁盘，至少 28 GB），检查它的第一个分区是固件（偏移 32768，长度 67076096）。不符合就停下，什么也不写。
2. 找到映像，列出其中的版本，拒绝非 ARM64 的映像和 25999 以上的版本。
3. 要求你输入 `ERASE`，删除第一个分区之后的所有分区，新建 ESP、MSR 和一个 NTFS 分区。
4. 用 `/Compact` 写入映像，加入驱动，运行 `bcdboot`，打开测试签名，把 `dwcsdhc` 和 `sdstor` 设为启动时加载，禁用 `sdbus`，关闭休眠和快速启动，并设置 `BypassNRO`，让初始设置不联网也能完成。

## 第一次启动

固件会先试 SD 卡槽和 USB，再从 eMMC 的 ESP 启动 `\EFI\Boot\bootaa64.efi`；除非打开了 "Save OS Variable Changes to eMMC"，`bcdboot` 写的启动项不会保存到固件里。

第一次启动后：

- 按[故障排查](troubleshooting.zh-CN.md#每次启动后时间都不对)设置时钟（TaishanPi 3M）；
- 安装[驱动包](https://github.com/gahingwoo/woa-rockchip/releases/tag/0.6.3) `rk3576-drivers-arm64-0.6.3.zip`：运行 `install.cmd /online <板子>`，然后重启。它包含全部驱动，GPU 驱动也在内（见[驱动包](../tools/rk3576-drivers/README.zh-CN.md)）。

`tools/woa-deploy/add-drivers.cmd` 可以在 WinPE 下给已安装的系统添加或更新驱动，不会清除任何东西。其他方法见[驱动](drivers.zh-CN.md)。

## 各板说明

### ArmSoM CM5-IO

- CM5 模组的 eMMC 有 32、64、128 GB 三种；固件分区之后全部给 Windows。只有 32 GB 的（Windows 里显示 29 GB）板测过；64 和 128 GB 仅 CI。
- Windows 能看到 NVMe，脚本不会动它。

### JLCLab (LCKFB) TaishanPi 3M

- eMMC 有 32、64、128 GB 三种。64 GB 的（62008590336 字节）板测过；32 和 128 GB 仅 CI。
- 固件必须在 eMMC 上。固件放在 SD 卡上时，脚本会看到两个 SD/eMMC 磁盘而停下。
- 写入固件完整映像会替换立创的出厂系统，要恢复出厂系统得重新写立创自己的固件。
- 以后在已装好 Windows 的板子上更新固件，选"UEFI firmware, keep the partitions"。写完整映像会清掉分区表。
- 接着立创的 DSI 屏时，固件用屏幕而不是 HDMI，Windows 也在屏幕上以竖屏显示（装 wddm-mali 后可横屏）。想通过 HDMI 安装，先断电拔下屏幕排线。
- WinPE 和第一次设置时，手边准备一个 USB 键盘。

### Radxa ROCK 4D

- 没有 eMMC：固件在 SPI NOR 里，Windows 装在 NVMe 上。
- 需要 edk2-rk3576 0.5.0 或更新：更早的版本没有这块板的 ACPI，启动不了 Windows。
- `main` 上的部署脚本只装到 eMMC。装到 NVMe 的功能在 `rock4d-nvme` 分支上，还没合并。
- Windows 下没有 Wi-Fi 和蓝牙（AIC8800D80，`main` 上没有驱动）。请用以太网。

### JLCLab (LCKFB) TaishanPi 1M (RK3566)

已在 Windows 11 23H2（22631）上板测。分步说明（CPU 频率设置、Wi-Fi 固件、用哪个镜像）：[boards/tspi1m-windows.zh-CN.md](boards/tspi1m-windows.zh-CN.md)。

- eMMC 为 16 GB。脚本保留两个固件分区，其余给 Windows。这块板允许 Windows 11 24H2（26100）及更新版本。
- 脚本找不到空闲空间时，说明 eMMC 的 GPT 仍止于 16 MiB：在 Linux 下对 eMMC 运行 `sgdisk -e` 后重试。
- USB 2.0 Type-A 口：24H2 及更新版本用 U 盘上的 `woa-drivers-24h2\rkcp0d20-ehci` 即可。22H2/23H2 需要 worproject 的 `usbehci_nointerlocked`，本项目不分发它。要把它加到 U 盘上，在电脑上运行（会先说明下载什么、从哪里下载，并征求同意）：
  - Windows（管理员）：`powershell -ExecutionPolicy Bypass -File tools\woa-deploy\ehci-3rdparty.ps1 -Stick E:`
  - Linux：`bash tools/woa-deploy/ehci-3rdparty.sh /media/you/WINPE`（需要 wimtools 和 libhivex-bin）

  之后 WinPE 能在这个口上看到 U 盘，部署脚本也会先询问再把驱动加进 Windows。没有它时请用 USB 3 口。

启动不了时：见[故障排查](troubleshooting.zh-CN.md)。
