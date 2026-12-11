/*
 * saradc_soc.h - rk3xsaradc: the SARADCs it knows, per SoC
 *
 * Two register layouts, as Linux drivers/iio/adc/rockchip_saradc.c has them:
 *
 *   v1  RK3399, RK3566/RK3568: DATA 0x00, STAS 0x04, CTRL 0x08 (channel
 *       [2:0], power [3], interrupt enable [5], end of conversion [6]),
 *       DLY_PU_SOC 0x0C. RK3568: 8 channels, 10 bits.
 *   v2  RK3588, RK3576: CONV_CON 0x00, T_PD_SOC 0x04, T_DAS_SOC 0x0C,
 *       END_INT_EN 0x104, END_INT_ST 0x110, DATA 0x120 + 4 * channel.
 *       12 bits.
 *
 * The driver touches only the SARADC's own _CRS window; the table is what
 * tells it which layout that window has. A device whose (HID, base) pair
 * is not here is refused: programming one layout's registers into the
 * other's block converts nothing at best.
 *
 *   RK3576  RKCP0ADC  0x2AE00000  v2  (edk2-rk3576 Saradc.asl)
 *   RK3566  RKCP6ADC  0xFE720000  v1  (edk2-rk356x Saradc.asl)
 *   RK3588  RKCP0ADC  0xFEC10000  v2  (TaishanPi 4M edk2-rk3588 Saradc.asl;
 *           the same HID as RK3576, told apart by the base)
 *
 * Plain C with no headers, shared by the driver and tools/socidtest.
 *
 * Copyright (c) 2026 Ga Hing Woo <gahing@gahingwoo.com>
 * SPDX-License-Identifier: GPL-2.0-only
 */

#ifndef SARADC_SOC_H
#define SARADC_SOC_H

#include "../../include/rk_soc.h"

typedef enum _SARADC_LAYOUT {
    SaradcLayoutV1 = 1,
    SaradcLayoutV2 = 2
} SARADC_LAYOUT;

typedef struct _SARADC_SOC {
    const char *Hid;
    RK_SOC Soc;
    unsigned long long Base;
    SARADC_LAYOUT Layout;
    unsigned int Bits;
    unsigned int Channels;
    unsigned int RegsMin;           /* the window must reach this far */
} SARADC_SOC;

static const SARADC_SOC SaradcSocTable[] = {
    { "RKCP0ADC", RkSocRk3576, 0x2AE00000ULL, SaradcLayoutV2, 12, 8, 0x140 },
    { "RKCP6ADC", RkSocRk3566, 0xFE720000ULL, SaradcLayoutV1, 10, 8, 0x10 },
    { "RKCP0ADC", RkSocRk3588, 0xFEC10000ULL, SaradcLayoutV2, 12, 8, 0x140 },
};

#define SARADC_SOC_COUNT    (sizeof(SaradcSocTable) / sizeof(SaradcSocTable[0]))

static const char *const SaradcSocHids[] = { "RKCP0ADC", "RKCP6ADC" };
#define SARADC_SOC_HID_COUNT    (sizeof(SaradcSocHids) / sizeof(SaradcSocHids[0]))

/* The entry for this HID at this register base, or 0. */
static __inline const SARADC_SOC *
SaradcSocFind(const char *Hid, unsigned long long Base)
{
    unsigned int i;

    for (i = 0; i < SARADC_SOC_COUNT; i++) {
        if (RkSocHidEqual(SaradcSocTable[i].Hid, Hid) && SaradcSocTable[i].Base == Base) {
            return &SaradcSocTable[i];
        }
    }
    return 0;
}

/* v1 registers */
#define SARADC1_DATA            0x00
#define SARADC1_STAS            0x04
#define SARADC1_CTRL            0x08
#define SARADC1_DLY_PU_SOC      0x0C
#define SARADC1_CTRL_CHANNEL    0x07u
#define SARADC1_CTRL_POWER      0x08u       /* [3] power up */
#define SARADC1_CTRL_INT_EN     0x20u       /* [5] */
#define SARADC1_CTRL_INT_ST     0x40u       /* [6] end of conversion */

#endif /* SARADC_SOC_H */
