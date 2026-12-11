# ft5x06: FocalTech FT5x06 touch screen (Windows on ARM)

The touch controller of LCKFB's 3.1 inch 480x800 MIPI DSI screen for the
JLCLab (LCKFB) TaishanPi 1M (a CST128-A that speaks the FT5x06 registers).
A KMDF driver that reads it over I2C and presents a five-finger HID touch
screen through the Virtual HID Framework (VHF), like [gt9271](../gt9271).

## What it binds

`ACPI\RKCP5406`, `\_SB.I2C1.TCH0` in the TaishanPi 1M DSDT:
`I2cSerialBusV2 (0x38, 400 kHz)` (needs [rk3xi2c](../../i2c/rk3xi2c)),
`GpioInt` on GPIO1_A0 and a reset `GpioIo` on GPIO1_A1 (need
[rk3xgpio](../../gpio/rk3xgpio)).

## How it works

- Protocol and variant detection (M06, M09, M12, EV-FT, generic) follow
  Linux `edt-ft5x06.c`. Frames: register 0x00, 3 header bytes, 6 bytes per
  point (M06: command 0xF9, checksummed). Nothing is written to the chip.
- The reset line is used only if the controller does not answer at start.
- Interrupt on the falling edge; while a finger is down the driver also
  reads every 20 ms. No interrupt in `_CRS`: polled every 20 ms.
- Geometry from `_DSD`, as Linux reads it: `touchscreen-size-x/-y`,
  `touchscreen-inverted-x/-y`, `touchscreen-swapped-x-y`,
  `touchscreen-x-mm/-y-mm`. Without `_DSD`: 480x800, X inverted.
  REG_DWORD `InvertX`, `InvertY`, `SwapXY` under
  `HKLM\SYSTEM\CurrentControlSet\Enum\ACPI\RKCP5406\0\Device Parameters`
  override it (disable and enable the device after a change).

Log lines (`DbgPrintEx`, IHV driver component) start with `ft5x06:`.

## Status

Not board-tested.
