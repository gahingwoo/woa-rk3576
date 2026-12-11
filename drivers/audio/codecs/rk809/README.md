# rk809codec

Codec half of the RK809 PMIC on RK3566 boards (TaishanPi 1M). Binds
`ACPI\RKCP6809` (`\_SB.I2C0.CODC`, I2C0 0x20).

- D0: reset, playback power-up, class D speaker path, 48 kHz 16-bit I2S
  slave, unmuted. D3: powered down.
- Writes only codec registers 0x12..0x4F; the PMIC registers are refused.
- Speaker only. No headphone path, no capture.
- `Device Parameters`: `ChipId` (0x8090 = RK809), `ChipVer`, `InitStatus`,
  `InitFailedReg`, `PowerUps`, `PowerDowns`.

Needs `rk3xi2c` on I2C0, and I2S1 (`ACPI\RKCP6004`: `rk3xi2sbus`,
`csaudiork3x`, `pl330dma` on DMA1) for sound. The firmware must provide
MCLK; see `docs/dev/audio.md`.
