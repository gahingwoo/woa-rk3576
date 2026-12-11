# gp7101: GP7101 backlight (Windows on ARM)

The backlight of LCKFB's 3.1 inch MIPI DSI screen for the JLCLab (LCKFB)
TaishanPi 1M: a Guestgood GP7101 I2C-to-PWM chip at 0x58 on I2C1, with an
enable line on GPIO0_C4. Binds `ACPI\RKCP7101` (`\_SB.I2C1.BKL0`); needs
[rk3xi2c](../../i2c/rk3xi2c) and [rk3xgpio](../../gpio/rk3xgpio).

## Setting the brightness

```
powershell -ExecutionPolicy Bypass -File tools\gp7101\brightness.ps1 -Percent 40
```

As administrator; without `-Percent` it prints the level. The level is kept
(`Brightness`, percent, in the device's `Device Parameters` key) and set
again at every start. Until one is set, the driver leaves the brightness the
firmware chose.

The Windows brightness slider does not appear: on this board Windows runs
on BasicDisplay, which has no brightness control, and Windows shows the
slider only for a panel whose display driver (or ACPI `_BCM` under the
display adapter) can set it. The driver does register the legacy brightness
interface (`GUID_DEVINTERFACE_BRIGHTNESS`, `IOCTL_VIDEO_*_BRIGHTNESS`, which
the tool uses), so anything that talks to that interface works too.

## Protocol

As the mainline `gp7101_bl` driver and the GP7101 datasheet (V1.3):
`0x03, duty` (8-bit) or, when `_DSD` `max-brightness` is above 255,
`0x02, low, high` (16-bit). Brightness 0..`max-brightness` (254); 0 also
drops the enable line. Inverted (duty = full scale minus brightness) with
`_DSD` `guestgood,pwm-inverted` or `lckfb,pwm-inverted`, or REG_DWORD
`PwmInverted` = 1 in `Device Parameters`, which the INF sets: on this screen
a larger duty is darker and 0xFF is off. If the screen gets brighter as the
level goes down, set `PwmInverted` to 0 and restart the device.

Log lines (`DbgPrintEx`, IHV driver component) start with `gp7101:`.

## Status

Not board-tested.
