# powerevent: why did the board last reset

Prints the record edk2-rk3576 makes at every boot from the RK806 PMIC and
the CRU (firmware `Rk806I2cPowerOffDxe`, UEFI variable `RkPowerEvent`):
ON_SOURCE, OFF_SOURCE, SYS_STS, INT_STS0/1 and CRU_GLBRST_ST_NCLR. Use it
after the board reset or powered off by itself.

As administrator:

    powerevent.exe

Without Windows, decode the 24 bytes from UEFI Shell `dmpstore RkPowerEvent`:

    powerevent --hex "52 4b 50 45 01 00 18 00 ..."

ON_SOURCE and OFF_SOURCE are printed raw because their bits are not
documented. Record them after known events (Restart, power-button shutdown,
power cut, `tools/wdthang` watchdog reset) and compare.

Exit codes: 0 printed, 1 bad input, 2 firmware too old (no variable),
3 could not read it.
