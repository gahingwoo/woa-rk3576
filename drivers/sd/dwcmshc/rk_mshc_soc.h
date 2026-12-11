/*
 * rk_mshc_soc.h - dwcmshc: the SD/SDIO controllers it knows, per SoC, and
 * the card clock and phase arithmetic
 *
 * These DesignWare MSHC controllers take their card clock from the CRU, so
 * the driver writes CRU registers outside the controller's _CRS window: the
 * clock select always, and on some SoCs the drive and sample phases too.
 * Which registers, and what goes into them, depends on the SoC; rk_soc.h
 * says how the SoC is known (the _HID) and why a device that is not in
 * this table is refused.
 *
 * Plain C with no headers, shared by the driver and tools/socidtest.
 *
 * RK3576 (edk2-rk3576: RKCPFE2C SD slot, RKCPFE2D SDIO Wi-Fi)
 *   sdmmc 0x2A310000: CCLK_SRC_SDMMC0 = CRU_CLKSEL_CON(105) at 0x272004A4,
 *     mux [14:13], divider [12:7] + 1.
 *   sdio  0x2A320000: CCLK_SRC_SDIO = CRU_CLKSEL_CON(104) at 0x272004A0,
 *     mux [7:6], divider [5:0] + 1.
 *   Parents gpll 1188 MHz, cpll 1000 MHz, xin24m (mainline clk-rk3576.c,
 *   rates as TF-A sets them). Phases in the controller's own TIMING_CON0/1
 *   (mainline dw_mmc-rockchip.c: internal_phase for rk3576).
 *   Which register is used follows the controller's base, whichever of the
 *   two HIDs it has, as it always has in this driver.
 *
 * RK3566/RK3568 (edk2-rk356x, boards whose DSDT gives the RK3566 HIDs:
 * RKCP6E2C SD on sdmmc0, RKCP6E2D SDIO on sdmmc1; mainline clk-rk3568.c)
 *   CRU at 0xFDD20000, RK3568_CLKSEL_CON(x) = 0x100 + 4 * x.
 *   sdmmc0 0xFE2B0000: CLK_SDMMC0 = CLKSEL_CON(30) [10:8] at 0xFDD20178;
 *     drive phase RK3568_SDMMC0_CON0 0xFDD20580, sample CON1 0xFDD20584.
 *   sdmmc1 0xFE2C0000: CLK_SDMMC1 = CLKSEL_CON(30) [14:12] at 0xFDD20178;
 *     drive phase RK3568_SDMMC1_CON0 0xFDD20588, sample CON1 0xFDD2058C.
 *   Mux only, no divider, over xin24m, gpll_400m, gpll_300m, cpll_100m,
 *   cpll_50m, clk_osc0_div_750k (clk_sdmmc_p). Phases are CRU "MMC" clocks
 *   (clk-mmc-phase.c): the same value as the RK3576 internal phase, shifted
 *   by 1 with a 0x7FF write mask, which is the same register value.
 *
 * Both: the controller divides the CRU clock by two (RK3288_CLKGEN_DIV).
 *
 * RK3588: no entry, on purpose. edk2-rk3588 gives its SD slot RKCPFE2C at
 * 0xFE2C0000 (the RK3566 sdmmc1 base, under another HID), and is refused
 * here. Its card clock is SCMI_CCLK_SD in the secure CRU (mainline
 * rk3588-base.dtsi), which only EL3 can set, and its UHS-I signal voltage
 * is an RK806 rail; worproject's dwcmshc gets both from edk2-rk3588's BL31
 * through the Rockchip SiP SD/MMC service, so that driver is the one for
 * RK3588 boards.
 *
 * Copyright (c) 2026 Ga Hing Woo <gahing@gahingwoo.com>
 * SPDX-License-Identifier: GPL-2.0-only
 */

#ifndef RK_MSHC_SOC_H
#define RK_MSHC_SOC_H

#include "../../include/rk_soc.h"

#define RK_MSHC_MAX_PARENTS     6
#define RK_MSHC_CLKGEN_DIV      2

typedef struct _RK_MSHC_SOC {
    const char *Hid;
    RK_SOC Soc;
    unsigned long long ControllerBase;  /* the _CRS register window */
    int IsSdio;                         /* the Wi-Fi controller */
    unsigned long long ClkSelPa;        /* the CRU clock select */
    unsigned int MuxShift;
    unsigned int MuxBits;
    unsigned int DivShift;
    unsigned int DivBits;               /* 0: no divider */
    unsigned int ParentCount;
    unsigned int ParentHz[RK_MSHC_MAX_PARENTS];
    unsigned int SlowestMux;            /* when nothing is at or below the rate */
    unsigned int SlowestDiv;
    unsigned long long PhasePa;         /* 0: phases in TIMING_CON0/1; else the
                                           CRU drive register, sample at +4 */
} RK_MSHC_SOC;

#define RK_MSHC_RK3576_SDMMC(_hid) \
    { _hid, RkSocRk3576, 0x2A310000ULL, 0, 0x272004A4ULL, 13, 2, 7, 6, \
      3, { 1188000000u, 1000000000u, 24000000u }, 2, 64, 0 }
#define RK_MSHC_RK3576_SDIO(_hid) \
    { _hid, RkSocRk3576, 0x2A320000ULL, 1, 0x272004A0ULL, 6, 2, 0, 6, \
      3, { 1188000000u, 1000000000u, 24000000u }, 2, 64, 0 }
#define RK_MSHC_RK356X_PARENTS \
    6, { 24000000u, 400000000u, 300000000u, 100000000u, 50000000u, 750000u }, 5, 1

static const RK_MSHC_SOC RkMshcSocTable[] = {
    RK_MSHC_RK3576_SDMMC("RKCPFE2C"),
    RK_MSHC_RK3576_SDIO("RKCPFE2C"),
    RK_MSHC_RK3576_SDMMC("RKCPFE2D"),
    RK_MSHC_RK3576_SDIO("RKCPFE2D"),
    { "RKCP6E2C", RkSocRk3566, 0xFE2B0000ULL, 0, 0xFDD20178ULL, 8, 3, 0, 0,
      RK_MSHC_RK356X_PARENTS, 0xFDD20580ULL },
    { "RKCP6E2D", RkSocRk3566, 0xFE2C0000ULL, 1, 0xFDD20178ULL, 12, 3, 0, 0,
      RK_MSHC_RK356X_PARENTS, 0xFDD20588ULL },
};

#define RK_MSHC_SOC_COUNT   (sizeof(RkMshcSocTable) / sizeof(RkMshcSocTable[0]))

/* The HIDs the table knows, for RkSocMatchHid. */
static const char *const RkMshcSocHids[] = { "RKCPFE2C", "RKCPFE2D", "RKCP6E2C", "RKCP6E2D" };
#define RK_MSHC_SOC_HID_COUNT   (sizeof(RkMshcSocHids) / sizeof(RkMshcSocHids[0]))

/* The entry for this HID at this register base, or 0. */
static __inline const RK_MSHC_SOC *
RkMshcSocFind(const char *Hid, unsigned long long Base)
{
    unsigned int i;

    for (i = 0; i < RK_MSHC_SOC_COUNT; i++) {
        if (RkSocHidEqual(RkMshcSocTable[i].Hid, Hid) &&
            RkMshcSocTable[i].ControllerBase == Base) {
            return &RkMshcSocTable[i];
        }
    }
    return 0;
}

/*
 * Is Base the SDIO (Wi-Fi) controller of any SoC in the table? Known before
 * the HID is looked at, for what is set up first; the (HID, base) entry
 * decides afterwards. RK3576: 0x2A320000, as this driver has always said.
 */
static __inline int
RkMshcSocIsSdioBase(unsigned long long Base)
{
    unsigned int i;

    for (i = 0; i < RK_MSHC_SOC_COUNT; i++) {
        if (RkMshcSocTable[i].ControllerBase == Base) {
            return RkMshcSocTable[i].IsSdio;
        }
    }
    return 0;
}

/*
 * The clock select for a card clock of at most CardKhz, and the card clock
 * it gives (CRU rate / 2) in *CardHz. The CRU is asked for twice the card
 * rate; the parent and divider closest to that without going over win,
 * the divider clamped to what the field holds; when nothing is low enough,
 * the slowest setting there is. The upper half carries the write mask.
 *
 * For the RK3576 entries this is, value for value, the arithmetic
 * MshcRockchipSetClock has always done (tools/socidtest checks it against
 * a copy of the old code).
 */
static __inline unsigned int
RkMshcClockSelect(const RK_MSHC_SOC *S, unsigned int CardKhz, unsigned int *CardHz)
{
    unsigned int divMax = 1u << S->DivBits;
    unsigned int target = CardKhz * 1000 * RK_MSHC_CLKGEN_DIV;
    unsigned int bestHz = 0;
    unsigned int bestMux = S->SlowestMux;
    unsigned int bestDiv = S->SlowestDiv;
    unsigned int mask;
    unsigned int mux;

    for (mux = 0; mux < S->ParentCount; mux++) {
        unsigned int parent = S->ParentHz[mux];
        unsigned int div = (parent + target - 1) / target;
        unsigned int rate;

        if (div < 1) {
            div = 1;
        }
        if (div > divMax) {
            div = divMax;
        }
        rate = parent / div;
        if (rate <= target && rate > bestHz) {
            bestHz = rate;
            bestMux = mux;
            bestDiv = div;
        }
    }

    if (bestHz == 0) {
        bestHz = S->ParentHz[bestMux] / bestDiv;
    }
    *CardHz = bestHz / RK_MSHC_CLKGEN_DIV;

    mask = (((1u << S->MuxBits) - 1) << S->MuxShift) | ((divMax - 1) << S->DivShift);
    return (mask << 16) | (bestMux << S->MuxShift) | ((bestDiv - 1) << S->DivShift);
}

/*
 * A drive or sample phase register value for a card clock of RateHz, as
 * mainline computes it (rockchip_mmc_set_internal_phase on RK3576,
 * rockchip_mmc_set_phase in clk-mmc-phase.c on RK3568): 90-degree steps
 * plus 60 ps delay elements, bits [11:1] with their write mask. RateHz
 * below 1000 is the caller's to refuse.
 */
#define RK_MMC_DELAY_SEL            (1u << 10)
#define RK_MMC_DELAYNUM_OFFSET      2
#define RK_MMC_DELAY_ELEMENT_PSEC   60
#define RK_MMC_PHASE_FIELD          0x0FFEu     /* bits [11:1] */

static __inline unsigned int
RkMmcPhaseValue(unsigned int RateHz, unsigned int Degrees)
{
    unsigned int nineties;
    unsigned int remainder;
    unsigned long long delay;
    unsigned long long denominator;
    unsigned int delayNum;
    unsigned int raw;

    Degrees %= 360;
    nineties = Degrees / 90;
    remainder = Degrees % 90;

    delay = 10000000ULL * remainder;
    denominator = (unsigned long long)(RateHz / 1000) * 36 * (RK_MMC_DELAY_ELEMENT_PSEC / 10);
    delay = (delay + denominator / 2) / denominator;
    delayNum = (delay > 255) ? 255 : (unsigned int)delay;

    raw = delayNum ? RK_MMC_DELAY_SEL : 0;
    raw |= delayNum << RK_MMC_DELAYNUM_OFFSET;
    raw |= nineties;

    return ((raw << 1) & RK_MMC_PHASE_FIELD) | (RK_MMC_PHASE_FIELD << 16);
}

#endif /* RK_MSHC_SOC_H */
