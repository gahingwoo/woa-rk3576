/*
 * spi_soc.h - rk3xspi: the SPI controllers it knows
 *
 * rk3xspi binds ACPI\RKCP3003, which edk2-rk3576 gives its SPI controllers.
 * edk2-rk3588 gives the same HID to something else: the I2S/TDM
 * controllers (I2s.asl, at 0xFE470000 and 0xFE480000 on the TaishanPi 4M),
 * which worproject's rk3xi2sbus binds. Programming SPI registers into an
 * I2S block would at best do nothing, so the driver maps its window only
 * when the (HID, register base) pair is one of these, and refuses the rest
 * with the reason in the System event log (rk_soc.h).
 *
 *   RK3576  RKCP3003  0x2ACF0000 0x2AD00000 0x2AD10000 0x2AD20000 0x2AD30000
 *           SPI0..SPI4 (edk2-rk3576 Spi.asl, mainline rk3576.dtsi)
 *
 * Plain C with no headers, shared by the driver and tools/socidtest.
 *
 * Copyright (c) 2026 Ga Hing Woo <gahing@gahingwoo.com>
 * SPDX-License-Identifier: GPL-2.0-only
 */

#ifndef SPI_SOC_H
#define SPI_SOC_H

#include "../../include/rk_soc.h"

typedef struct _SPI_SOC {
    const char *Hid;
    RK_SOC Soc;
    unsigned long long Base;
} SPI_SOC;

static const SPI_SOC SpiSocTable[] = {
    { "RKCP3003", RkSocRk3576, 0x2ACF0000ULL },
    { "RKCP3003", RkSocRk3576, 0x2AD00000ULL },
    { "RKCP3003", RkSocRk3576, 0x2AD10000ULL },
    { "RKCP3003", RkSocRk3576, 0x2AD20000ULL },
    { "RKCP3003", RkSocRk3576, 0x2AD30000ULL },
};

#define SPI_SOC_COUNT   (sizeof(SpiSocTable) / sizeof(SpiSocTable[0]))

static const char *const SpiSocHids[] = { "RKCP3003" };
#define SPI_SOC_HID_COUNT   (sizeof(SpiSocHids) / sizeof(SpiSocHids[0]))

/* The entry for this HID at this register base, or 0. */
static __inline const SPI_SOC *
SpiSocFind(const char *Hid, unsigned long long Base)
{
    unsigned int i;

    for (i = 0; i < SPI_SOC_COUNT; i++) {
        if (RkSocHidEqual(SpiSocTable[i].Hid, Hid) && SpiSocTable[i].Base == Base) {
            return &SpiSocTable[i];
        }
    }
    return 0;
}

#endif /* SPI_SOC_H */
