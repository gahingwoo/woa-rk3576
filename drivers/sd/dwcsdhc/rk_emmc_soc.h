/*
 * rk_emmc_soc.h - dwcsdhc: the eMMC controllers it knows, per SoC, and the
 * card clock arithmetic
 *
 * The card clock of these controllers comes from the CRU, not from the
 * SDHCI divider, so the driver writes one CRU register outside the
 * controller's _CRS window. Which register, and what goes into it, depends
 * on the SoC; rk_soc.h says how the SoC is known (the _HID) and why a
 * device that is not in this table is refused.
 *
 * Plain C with no headers, shared by the driver and tools/socidtest.
 *
 * RK3576 (edk2-rk3576 Emmc.asl: RKCP0D40, sdhci at 0x2A330000)
 *   CCLK_SRC_EMMC = CRU_CLKSEL_CON(89) at 0x27200464: mux [15:14] over
 *   gpll (1188 MHz), cpll (1000 MHz), xin24m; divider [13:8] + 1 (1..64).
 *   Mainline clk-rk3576.c; the rates are the ones U-Boot SPL and TF-A set.
 *
 * RK3566/RK3568 (edk2-rk356x Emmc.asl: RKCP6D40 on boards whose DSDT gives
 * the RK3566 HID, sdhci at 0xFE310000)
 *   CCLK_EMMC = CRU_CLKSEL_CON(28) at 0xFDD20170 (CRU 0xFDD20000,
 *   RK3568_CLKSEL_CON(x) = 0x100 + 4 * x): mux [14:12], no divider, over
 *   xin24m, gpll_200m, gpll_150m, cpll_100m, cpll_50m, clk_osc0_div_375k.
 *   Mainline clk-rk3568.c (cclk_emmc_p); the same values the firmware's own
 *   Emmc.asl _DSM writes for the BSDs.
 *
 * RK3588 (edk2-rk3588 Emmc.asl, which the TaishanPi 4M uses: RKCP0D40, the
 * same HID as the RK3576, sdhci at 0xFE2E0000; the register base is what
 * tells the two apart)
 *   CCLK_EMMC = CRU_CLKSEL_CON(77) at 0xFD7C0434 (CRU 0xFD7C0000,
 *   RK3588_CLKSEL_CON(x) = 0x300 + 4 * x): mux [15:14] over gpll, cpll,
 *   xin24m (gpll_cpll_24m_p); divider [13:8] + 1 (1..64). Mainline
 *   clk-rk3588.c. GPLL 1188 MHz (rk3588-base.dtsi assigned-clock-rates),
 *   CPLL 1500 MHz (edk2-rk3588 Rk3588CruLib.c). The firmware's own Emmc.asl
 *   _DSM writes this register: 0xFF000500 for 200 MHz (GPLL / 6),
 *   0xFF008000 for 24 MHz, 0xFF00BF00 for 375 kHz. Linux drives this
 *   register directly too; only the SD card clock (SCMI_CCLK_SD) is in the
 *   secure CRU, which is why dwcmshc has no RK3588 entry.
 *   Same controller revision and quirks as the RK3576 (sdhci-of-dwcmshc.c
 *   sdhci_dwcmshc_rk3588_pdata), so the same modes are offered.
 *
 * Copyright (c) 2026 Ga Hing Woo <gahing@gahingwoo.com>
 * SPDX-License-Identifier: GPL-2.0-only
 */

#ifndef RK_EMMC_SOC_H
#define RK_EMMC_SOC_H

#include "../../include/rk_soc.h"

#define RK_EMMC_MAX_PARENTS     6

typedef struct _RK_EMMC_SOC {
    const char *Hid;
    RK_SOC Soc;
    unsigned long long ControllerBase;  /* the _CRS register window */
    unsigned long long ClkSelPa;        /* the CRU clock select */
    unsigned int MuxShift;
    unsigned int MuxBits;
    unsigned int DivShift;
    unsigned int DivBits;               /* 0: no divider */
    unsigned int ParentCount;
    unsigned int ParentHz[RK_EMMC_MAX_PARENTS];
    unsigned int SlowestMux;            /* when nothing is at or below the rate */
    unsigned int SlowestDiv;
    int NoUhs;                          /* offer SDR50, DDR50, SDR104 never */
} RK_EMMC_SOC;

static const RK_EMMC_SOC RkEmmcSocTable[] = {
    {
        "RKCP0D40", RkSocRk3576, 0x2A330000ULL, 0x27200464ULL,
        14, 2, 8, 6,
        3, { 1188000000u, 1000000000u, 24000000u },
        2, 64,
        0
    },
    {
        /*
         * The RK3566's own firmware masks SDR50, SDR104 and DDR50 out of
         * the capabilities (Emmc.asl sdhci-caps-mask), and this driver has
         * no DLL setup for anything above 52 MHz: high speed only.
         */
        "RKCP6D40", RkSocRk3566, 0xFE310000ULL, 0xFDD20170ULL,
        12, 3, 0, 0,
        6, { 24000000u, 200000000u, 150000000u, 100000000u, 50000000u, 375000u },
        5, 1,
        1
    },
    {
        "RKCP0D40", RkSocRk3588, 0xFE2E0000ULL, 0xFD7C0434ULL,
        14, 2, 8, 6,
        3, { 1188000000u, 1500000000u, 24000000u },
        2, 64,
        0
    },
};

#define RK_EMMC_SOC_COUNT   (sizeof(RkEmmcSocTable) / sizeof(RkEmmcSocTable[0]))

/*
 * The HIDs the table knows, for RkSocMatchHid. RKCP0D40 names the RK3576 and
 * the RK3588 eMMC; RkEmmcSocFind tells them apart by register base.
 */
static const char *const RkEmmcSocHids[] = { "RKCP0D40", "RKCP6D40" };

/* The entry for this HID at this register base, or 0. */
static __inline const RK_EMMC_SOC *
RkEmmcSocFind(const char *Hid, unsigned long long Base)
{
    unsigned int i;

    for (i = 0; i < RK_EMMC_SOC_COUNT; i++) {
        if (RkSocHidEqual(RkEmmcSocTable[i].Hid, Hid) &&
            RkEmmcSocTable[i].ControllerBase == Base) {
            return &RkEmmcSocTable[i];
        }
    }
    return 0;
}

/*
 * The clock select value for a card clock of at most Hz: the parent and
 * divider that come closest without going over, each divider rounded up;
 * when nothing reaches a rate that low, the slowest setting there is. The
 * upper half carries the write mask of the mux and divider fields.
 *
 * For the RK3576 entry this is, value for value, the arithmetic dwcsdhc
 * has always done (tools/socidtest checks it against a copy of the old
 * code).
 */
static __inline unsigned int
RkEmmcClockSelect(const RK_EMMC_SOC *S, unsigned int Hz)
{
    unsigned int divMax = 1u << S->DivBits;
    unsigned int bestHz = 0;
    unsigned int bestMux = S->SlowestMux;
    unsigned int divider = S->SlowestDiv;
    unsigned int mask;
    unsigned int mux;

    for (mux = 0; mux < S->ParentCount; mux++) {
        unsigned int div = (S->ParentHz[mux] + Hz - 1) / Hz;
        unsigned int rate;

        if (div < 1) {
            div = 1;
        }
        if (div > divMax) {
            continue;
        }
        rate = S->ParentHz[mux] / div;
        if (rate <= Hz && rate > bestHz) {
            bestHz = rate;
            bestMux = mux;
            divider = div;
        }
    }

    mask = (((1u << S->MuxBits) - 1) << S->MuxShift) | ((divMax - 1) << S->DivShift);
    return (mask << 16) | (bestMux << S->MuxShift) | ((divider - 1) << S->DivShift);
}

#endif /* RK_EMMC_SOC_H */
