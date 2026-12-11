/*
 * socidtest - host tests for the SoC identity tables of the drivers that
 * write outside their own registers (drivers/include/rk_soc.h,
 * drivers/sd/dwcsdhc/rk_emmc_soc.h, drivers/sd/dwcmshc/rk_mshc_soc.h,
 * drivers/adc/rk3xsaradc/saradc_soc.h), the same headers the drivers
 * compile.
 *
 * Two kinds of check:
 *   - RK3576 is unchanged: the table-driven clock select and phase values
 *     are compared, rate by rate, with verbatim copies of the code the
 *     drivers had before the tables (git 1e5881e, dwcsdhc.cpp
 *     DwcSdhcRkSetClock and rockchip_ops.cpp MshcRockchipSetClock /
 *     MshcRk3576SetPhase), over every kHz rate up to 400 MHz.
 *   - RK3566 gets what mainline clk-rk3568.c and the firmware's Emmc.asl
 *     _DSM say, and no table entry can put an RK3576 address on an RK3566
 *     or the other way round.
 *   - The RK3576 and RK3566 entries are, field for field, the ones the
 *     tables had before RK3588 was added (git 1f5da3d), at the same index.
 *   - RK3588 (edk2-rk3588 as the TaishanPi 4M uses it) gets what mainline
 *     clk-rk3588.c and its Emmc.asl _DSM say for the eMMC, and its SARADC
 *     (RKCP0ADC at 0xFEC10000, v2 like RK3576); its SD slot and its I2S
 *     controllers (RKCP3003, rk3xspi's HID on RK3576) are refused.
 *
 *   socidtest        exit 0 if every check passes
 *
 * Copyright (c) 2026 Ga Hing Woo <gahing@gahingwoo.com>
 * SPDX-License-Identifier: GPL-2.0-only
 */

#include <stdio.h>
#include <string.h>

#include "../../drivers/include/rk_soc.h"
#include "../../drivers/sd/dwcsdhc/rk_emmc_soc.h"
#include "../../drivers/sd/dwcmshc/rk_mshc_soc.h"
#include "../../drivers/adc/rk3xsaradc/saradc_soc.h"
#include "../../drivers/spi/rk3xspi/spi_soc.h"

static int failures;
static long checks;

#define CHECK(cond, ...)                                        \
    do {                                                        \
        checks++;                                               \
        if (!(cond)) {                                          \
            failures++;                                         \
            if (failures <= 40) {                               \
                printf("FAIL %s:%d: ", __FILE__, __LINE__);     \
                printf(__VA_ARGS__);                            \
                printf("\n");                                   \
            }                                                   \
        }                                                       \
    } while (0)

typedef unsigned int ULONG;
typedef unsigned long long ULONG64;

/* ------------------------------------------------ the old RK3576 code */

/* dwcsdhc.h / dwcsdhc.cpp at 1e5881e */
#define RK3576_CRU_CLKSEL_CON89         0x27200464
#define RK3576_CRU_EMMC_WRITE_MASK      0xFF000000
#define RK3576_CRU_EMMC_MUX(_m)         (((ULONG)(_m)) << 14)
#define RK3576_CRU_EMMC_DIV(_n)         ((((ULONG)(_n)) - 1) << 8)
#define RK3576_CRU_EMMC_DIV_MAX         64
#define RK3576_CRU_EMMC_PARENT_GPLL     1188000000UL
#define RK3576_CRU_EMMC_PARENT_CPLL     1000000000UL
#define RK3576_CRU_EMMC_PARENT_24M      24000000UL

static ULONG OldEmmcValue(ULONG FrequencyHz)
{
    ULONG Divider;
    ULONG Value;
    static const ULONG ParentHz[] = {
        RK3576_CRU_EMMC_PARENT_GPLL,
        RK3576_CRU_EMMC_PARENT_CPLL,
        RK3576_CRU_EMMC_PARENT_24M
    };
    ULONG BestHz = 0;
    ULONG BestMux = 2;
    ULONG Mux;

    Divider = RK3576_CRU_EMMC_DIV_MAX;
    for (Mux = 0; Mux < 3; Mux++) {
        ULONG Div = (ParentHz[Mux] + FrequencyHz - 1) / FrequencyHz;
        ULONG Hz;

        if (Div < 1) {
            Div = 1;
        }
        if (Div > RK3576_CRU_EMMC_DIV_MAX) {
            continue;
        }

        Hz = ParentHz[Mux] / Div;
        if ((Hz <= FrequencyHz) && (Hz > BestHz)) {
            BestHz = Hz;
            BestMux = Mux;
            Divider = Div;
        }
    }

    Value = RK3576_CRU_EMMC_MUX(BestMux);
    Value |= RK3576_CRU_EMMC_WRITE_MASK | RK3576_CRU_EMMC_DIV(Divider);
    return Value;
}

/* rockchip_ops.cpp at 1e5881e */
#define CRU_SD_CLKGEN_DIV   2
#define RK3576_CRU_CLKSEL_CON105        0x272004A4
#define RK3576_SDMMC_MUX_SHIFT          13
#define RK3576_SDMMC_DIV_SHIFT          7
#define RK3576_SDMMC_WRITE_MASK         (((0x3UL << RK3576_SDMMC_MUX_SHIFT) | \
                                          (0x3FUL << RK3576_SDMMC_DIV_SHIFT)) << 16)
#define RK3576_SDMMC_DIV_MAX            64
#define RK3576_CRU_CLKSEL_CON104        0x272004A0
#define RK3576_SDIO_MUX_SHIFT           6
#define RK3576_SDIO_DIV_SHIFT           0
#define RK3576_SDIO_WRITE_MASK          (((0x3UL << RK3576_SDIO_MUX_SHIFT) | \
                                          (0x3FUL << RK3576_SDIO_DIV_SHIFT)) << 16)
#define ROCKCHIP_MMC_DELAY_SEL          (1UL << 10)
#define ROCKCHIP_MMC_DELAYNUM_OFFSET    2
#define ROCKCHIP_MMC_DELAY_ELEMENT_PSEC 60
#define ROCKCHIP_MMC_TIMING_FIELD       0x0FFEUL
#define RK3576_SDIO_PHYS_BASE           0x2A320000ULL

static const ULONG Rk3576SdmmcParentHz[] = { 1188000000, 1000000000, 24000000 };

static ULONG OldMshcValue(int IsSdio, ULONG FrequencyKhz, ULONG *CardHz)
{
    ULONG TargetHz;
    ULONG BestHz;
    ULONG BestMux;
    ULONG BestDiv;
    ULONG Mux;

    TargetHz = FrequencyKhz * 1000 * CRU_SD_CLKGEN_DIV;
    BestHz = 0;
    BestMux = 2;
    BestDiv = RK3576_SDMMC_DIV_MAX;

    for (Mux = 0; Mux < 3; Mux++) {
        ULONG ParentHz = Rk3576SdmmcParentHz[Mux];
        ULONG Div = (ParentHz + TargetHz - 1) / TargetHz;
        ULONG Hz;

        if (Div < 1) {
            Div = 1;
        }
        if (Div > RK3576_SDMMC_DIV_MAX) {
            Div = RK3576_SDMMC_DIV_MAX;
        }

        Hz = ParentHz / Div;
        if ((Hz <= TargetHz) && (Hz > BestHz)) {
            BestHz = Hz;
            BestMux = Mux;
            BestDiv = Div;
        }
    }

    if (BestHz == 0) {
        BestHz = Rk3576SdmmcParentHz[BestMux] / BestDiv;
    }

    *CardHz = BestHz / CRU_SD_CLKGEN_DIV;
    if (IsSdio) {
        return (ULONG)(RK3576_SDIO_WRITE_MASK |
            (BestMux << RK3576_SDIO_MUX_SHIFT) |
            ((BestDiv - 1) << RK3576_SDIO_DIV_SHIFT));
    }
    return (ULONG)(RK3576_SDMMC_WRITE_MASK |
        (BestMux << RK3576_SDMMC_MUX_SHIFT) |
        ((BestDiv - 1) << RK3576_SDMMC_DIV_SHIFT));
}

static ULONG OldPhaseValue(ULONG Rate, ULONG Degrees)
{
    ULONG Nineties;
    ULONG Remainder;
    ULONG64 Delay;
    ULONG64 Denominator;
    ULONG DelayNum;
    ULONG RawValue;

    Degrees %= 360;
    Nineties = Degrees / 90;
    Remainder = Degrees % 90;

    Delay = 10000000ULL * Remainder;
    Denominator = (ULONG64)(Rate / 1000) * 36 * (ROCKCHIP_MMC_DELAY_ELEMENT_PSEC / 10);
    Delay = (Delay + Denominator / 2) / Denominator;
    DelayNum = (Delay > 255) ? 255 : (ULONG)Delay;

    RawValue = DelayNum ? ROCKCHIP_MMC_DELAY_SEL : 0;
    RawValue |= DelayNum << ROCKCHIP_MMC_DELAYNUM_OFFSET;
    RawValue |= Nineties;

    return (ULONG)(((RawValue << 1) & ROCKCHIP_MMC_TIMING_FIELD) | (ROCKCHIP_MMC_TIMING_FIELD << 16));
}

/* clk-mmc-phase.c rockchip_mmc_set_phase, for the RK3568 CRU phase clocks */
static ULONG LinuxCruPhaseValue(ULONG rate, int degrees)
{
    unsigned char nineties = (unsigned char)(degrees / 90);
    unsigned char remainder = (unsigned char)(degrees % 90);
    unsigned int delay = 10000000;
    unsigned int div = (rate / 1000) * 36 * (ROCKCHIP_MMC_DELAY_ELEMENT_PSEC / 10);
    unsigned char delay_num;
    unsigned int raw;

    delay *= remainder;
    delay = (delay + div / 2) / div;                    /* DIV_ROUND_CLOSEST */
    delay_num = (unsigned char)(delay < 255 ? delay : 255);
    raw = delay_num ? (1u << 10) : 0;
    raw |= (unsigned int)delay_num << 2;
    raw |= nineties;
    return raw << 1 | 0x07ffu << (1 + 16);              /* HIWORD_UPDATE(raw, 0x7ff, 1) */
}

/* ------------------------------------------------ helpers */

static unsigned long Utf16(RK_SOC_WCHAR *out, unsigned long cap, const char *multi, unsigned long n)
{
    unsigned long i;

    for (i = 0; i < n && i < cap; i++) {
        out[i] = (unsigned char)multi[i];
    }
    return i;
}

static const RK_EMMC_SOC *EmmcEntry(RK_SOC soc)
{
    unsigned int i;

    for (i = 0; i < RK_EMMC_SOC_COUNT; i++) {
        if (RkEmmcSocTable[i].Soc == soc) {
            return &RkEmmcSocTable[i];
        }
    }
    return 0;
}

static int InRange(unsigned long long pa, unsigned long long base, unsigned long long size)
{
    return pa >= base && pa < base + size;
}

/* ------------------------------------------------ tests */

static void TestHidMatch(void)
{
    static const char *const hids[] = { "RKCP0D40", "RKCP6D40" };
    RK_SOC_WCHAR buf[64];
    unsigned long n;

    n = Utf16(buf, 64, "ACPI\\RKCP6D40\0*RKCP6D40\0\0", 25);
    CHECK(RkSocMatchHid(buf, n, hids, 2) == 1, "RKCP6D40 list");
    n = Utf16(buf, 64, "ACPI\\RKCP0D40\0*RKCP0D40\0\0", 25);
    CHECK(RkSocMatchHid(buf, n, hids, 2) == 0, "RKCP0D40 list");
    n = Utf16(buf, 64, "acpi\\rkcp6d40\0\0", 15);
    CHECK(RkSocMatchHid(buf, n, hids, 2) == 1, "case does not matter");
    n = Utf16(buf, 64, "*RKCP6D40", 9);
    CHECK(RkSocMatchHid(buf, n, hids, 2) == 1, "no terminator");
    n = Utf16(buf, 64, "ACPI\\RKCP6D400\0ACPI\\RKCP6D4\0\0", 29);
    CHECK(RkSocMatchHid(buf, n, hids, 2) == -1, "longer or shorter HID");
    n = Utf16(buf, 64, "ACPI\\PRP0001\0RKCP6D40\0\0", 23);
    CHECK(RkSocMatchHid(buf, n, hids, 2) == -1, "bare HID without ACPI\\ or *");
    n = Utf16(buf, 64, "\0\0", 2);
    CHECK(RkSocMatchHid(buf, n, hids, 2) == -1, "empty list");
    CHECK(RkSocMatchHid(0, 0, hids, 2) == -1, "no list");
    n = Utf16(buf, 64, "ACPI\\RKCPFE2C\0*RKCPFE2C\0\0", 25);
    CHECK(RkSocMatchHid(buf, n, RkMshcSocHids, RK_MSHC_SOC_HID_COUNT) == 0, "RKCPFE2C");
    n = Utf16(buf, 64, "ACPI\\RKCP6E2D\0*RKCP6E2D\0\0", 25);
    CHECK(RkSocMatchHid(buf, n, RkMshcSocHids, RK_MSHC_SOC_HID_COUNT) == 3, "RKCP6E2D");
    n = Utf16(buf, 64, "ACPI\\RKCP6ADC\0*RKCP6ADC\0\0", 25);
    CHECK(RkSocMatchHid(buf, n, SaradcSocHids, SARADC_SOC_HID_COUNT) == 1, "RKCP6ADC");
    CHECK(RkSocHidEqual("RKCP6D40", "rkcp6d40") && !RkSocHidEqual("RKCP6D40", "RKCP6D4"),
          "HidEqual");
}

static void TestEmmc(void)
{
    const RK_EMMC_SOC *a = EmmcEntry(RkSocRk3576);
    const RK_EMMC_SOC *b = EmmcEntry(RkSocRk3566);
    unsigned int hz;
    unsigned int i;

    CHECK(a && b, "both SoCs in the eMMC table");
    if (!a || !b) {
        return;
    }

    /* RK3576: the old code, value for value. */
    CHECK(a->ClkSelPa == RK3576_CRU_CLKSEL_CON89, "RK3576 eMMC clock select address");
    for (hz = 1000; hz <= 400000000u; hz += (hz < 1000000 ? 1000 : hz < 60000000 ? 1000 : 100000)) {
        unsigned int now = RkEmmcClockSelect(a, hz);
        unsigned int old = OldEmmcValue(hz);
        CHECK(now == old, "RK3576 eMMC %u Hz: 0x%08X, was 0x%08X", hz, now, old);
    }
    {
        static const unsigned int odd[] = { 1, 2, 3, 7, 100, 999, 374999, 375000, 400000,
                                            25000000, 26000000, 52000000, 1188000000u,
                                            2000000000u };
        for (i = 0; i < sizeof(odd) / sizeof(odd[0]); i++) {
            CHECK(RkEmmcClockSelect(a, odd[i]) == OldEmmcValue(odd[i]),
                  "RK3576 eMMC %u Hz", odd[i]);
        }
    }

    /* RK3566: Emmc.asl _DSM's values, and the slowest tap below 375 kHz. */
    CHECK(b->ClkSelPa == 0xFDD20170ULL, "RK3566 eMMC CRU_CLKSEL_CON28");
    CHECK(RkEmmcClockSelect(b, 200000000) == 0x70001000, "RK3566 200 MHz");
    CHECK(RkEmmcClockSelect(b, 199999999) == 0x70002000, "RK3566 under 200 MHz");
    CHECK(RkEmmcClockSelect(b, 150000000) == 0x70002000, "RK3566 150 MHz");
    CHECK(RkEmmcClockSelect(b, 100000000) == 0x70003000, "RK3566 100 MHz");
    CHECK(RkEmmcClockSelect(b, 52000000) == 0x70004000, "RK3566 52 MHz");
    CHECK(RkEmmcClockSelect(b, 50000000) == 0x70004000, "RK3566 50 MHz");
    CHECK(RkEmmcClockSelect(b, 26000000) == 0x70000000, "RK3566 26 MHz");
    CHECK(RkEmmcClockSelect(b, 24000000) == 0x70000000, "RK3566 24 MHz");
    CHECK(RkEmmcClockSelect(b, 400000) == 0x70005000, "RK3566 400 kHz");
    CHECK(RkEmmcClockSelect(b, 375000) == 0x70005000, "RK3566 375 kHz");
    CHECK(RkEmmcClockSelect(b, 100000) == 0x70005000, "RK3566 below the slowest tap");
    CHECK(b->NoUhs && !a->NoUhs, "UHS masked on RK3566 only");

    /* Pairs: a HID at another SoC's base is refused. */
    CHECK(RkEmmcSocFind("RKCP0D40", 0x2A330000ULL) == a, "RK3576 pair");
    CHECK(RkEmmcSocFind("RKCP6D40", 0xFE310000ULL) == b, "RK3566 pair");
    CHECK(RkEmmcSocFind("RKCP0D40", 0xFE310000ULL) == 0,
          "RKCP0D40 (also quartz64's eMMC HID) at the RK356x base");
    CHECK(RkEmmcSocFind("RKCP6D40", 0x2A330000ULL) == 0, "RKCP6D40 at the RK3576 base");
    CHECK(RkEmmcSocFind("RKCP6D40", 0xFE2E0000ULL) == 0, "RKCP6D40 at the RK3588 base");
}

/*
 * RK3588 eMMC: CRU_CLKSEL_CON(77), mux [15:14] over gpll 1188 MHz, cpll
 * 1500 MHz, xin24m, divider [13:8] (mainline clk-rk3588.c cclk_emmc). The
 * values edk2-rk3588's Emmc.asl _DSM writes where they are also the
 * closest setting; elsewhere CPLL comes closer and wins.
 */
#define RK3588_CRU_BASE         0xFD7C0000ULL
#define RK3588_CLKSEL_CON(x)    (RK3588_CRU_BASE + 0x300 + 4 * (x))

static void TestEmmcRk3588(void)
{
    const RK_EMMC_SOC *c = EmmcEntry(RkSocRk3588);
    unsigned int hz;

    CHECK(c != 0, "RK3588 in the eMMC table");
    if (!c) {
        return;
    }
    CHECK(RkEmmcSocFind("RKCP0D40", 0xFE2E0000ULL) == c, "RK3588 pair (edk2-rk3588 Emmc.asl)");
    CHECK(RkEmmcSocFind("RKCP0D40", 0x2A330000ULL) == EmmcEntry(RkSocRk3576),
          "RKCP0D40 at the RK3576 base is still the RK3576");
    CHECK(c->ClkSelPa == RK3588_CLKSEL_CON(77) && c->ClkSelPa == 0xFD7C0434ULL,
          "RK3588 CRU_CLKSEL_CON77, the register Emmc.asl writes");
    CHECK(c->MuxShift == 14 && c->MuxBits == 2 && c->DivShift == 8 && c->DivBits == 6,
          "RK3588 cclk_emmc fields");
    CHECK(c->ParentCount == 3 && c->ParentHz[0] == 1188000000u &&
          c->ParentHz[1] == 1500000000u && c->ParentHz[2] == 24000000u,
          "RK3588 gpll_cpll_24m_p");
    CHECK(!c->NoUhs, "RK3588 offers what RK3576 offers (same controller revision)");

    /* Emmc.asl _DSM values */
    CHECK(RkEmmcClockSelect(c, 200000000) == 0xFF000500, "RK3588 200 MHz = GPLL / 6");
    CHECK(RkEmmcClockSelect(c, 24000000) == 0xFF008000, "RK3588 24 MHz = xin24m");
    CHECK(RkEmmcClockSelect(c, 375000) == 0xFF00BF00, "RK3588 375 kHz = xin24m / 64");
    CHECK(RkEmmcClockSelect(c, 100000) == 0xFF00BF00, "RK3588 below the slowest setting");
    /* where CPLL is closer than the _DSM's GPLL divider */
    CHECK(RkEmmcClockSelect(c, 52000000) == 0xFF005C00, "RK3588 52 MHz = CPLL / 29");
    CHECK(RkEmmcClockSelect(c, 50000000) == 0xFF005D00, "RK3588 50 MHz = CPLL / 30");
    CHECK(RkEmmcClockSelect(c, 400000) == 0xFF00BB00, "RK3588 400 kHz = xin24m / 60");

    /* never faster than asked, from the slowest setting up */
    for (hz = 375000; hz <= 400000000u; hz += (hz < 60000000 ? 1000 : 100000)) {
        unsigned int v = RkEmmcClockSelect(c, hz);
        unsigned int mux = (v >> 14) & 3;
        unsigned int div = ((v >> 8) & 0x3F) + 1;

        CHECK((v >> 16) == 0xFF00 && (v & 0xFF) == 0 && mux < 3, "RK3588 %u Hz: 0x%08X", hz, v);
        if (mux < 3) {
            CHECK(c->ParentHz[mux] / div <= hz, "RK3588 %u Hz: %u Hz chosen", hz,
                  c->ParentHz[mux] / div);
        }
    }
}

/*
 * The RK3576 and RK3566 entries, as the tables had them before RK3588
 * (git 1f5da3d), at the index they had: dwcsdhc's crash dump copy finds
 * the running driver's entry by index.
 */
static void TestEarlierEntriesUnchanged(void)
{
    static const RK_EMMC_SOC emmc[] = {
        { "RKCP0D40", RkSocRk3576, 0x2A330000ULL, 0x27200464ULL, 14, 2, 8, 6,
          3, { 1188000000u, 1000000000u, 24000000u }, 2, 64, 0 },
        { "RKCP6D40", RkSocRk3566, 0xFE310000ULL, 0xFDD20170ULL, 12, 3, 0, 0,
          6, { 24000000u, 200000000u, 150000000u, 100000000u, 50000000u, 375000u }, 5, 1, 1 },
    };
    static const RK_MSHC_SOC mshc[] = {
        RK_MSHC_RK3576_SDMMC("RKCPFE2C"),
        RK_MSHC_RK3576_SDIO("RKCPFE2C"),
        RK_MSHC_RK3576_SDMMC("RKCPFE2D"),
        RK_MSHC_RK3576_SDIO("RKCPFE2D"),
        { "RKCP6E2C", RkSocRk3566, 0xFE2B0000ULL, 0, 0xFDD20178ULL, 8, 3, 0, 0,
          6, { 24000000u, 400000000u, 300000000u, 100000000u, 50000000u, 750000u }, 5, 1,
          0xFDD20580ULL },
        { "RKCP6E2D", RkSocRk3566, 0xFE2C0000ULL, 1, 0xFDD20178ULL, 12, 3, 0, 0,
          6, { 24000000u, 400000000u, 300000000u, 100000000u, 50000000u, 750000u }, 5, 1,
          0xFDD20588ULL },
    };
    static const SARADC_SOC adc[] = {
        { "RKCP0ADC", RkSocRk3576, 0x2AE00000ULL, SaradcLayoutV2, 12, 8, 0x140 },
        { "RKCP6ADC", RkSocRk3566, 0xFE720000ULL, SaradcLayoutV1, 10, 8, 0x10 },
    };
    unsigned int i, k;

    CHECK(RK_EMMC_SOC_COUNT >= 2 && RK_MSHC_SOC_COUNT >= 6 && SARADC_SOC_COUNT >= 2,
          "earlier entries still there");
    for (i = 0; i < 2 && i < RK_EMMC_SOC_COUNT; i++) {
        const RK_EMMC_SOC *t = &RkEmmcSocTable[i], *g = &emmc[i];
        int same = strcmp(t->Hid, g->Hid) == 0 && t->Soc == g->Soc &&
                   t->ControllerBase == g->ControllerBase && t->ClkSelPa == g->ClkSelPa &&
                   t->MuxShift == g->MuxShift && t->MuxBits == g->MuxBits &&
                   t->DivShift == g->DivShift && t->DivBits == g->DivBits &&
                   t->ParentCount == g->ParentCount && t->SlowestMux == g->SlowestMux &&
                   t->SlowestDiv == g->SlowestDiv && t->NoUhs == g->NoUhs;
        for (k = 0; k < RK_EMMC_MAX_PARENTS; k++) {
            same = same && t->ParentHz[k] == g->ParentHz[k];
        }
        CHECK(same, "eMMC entry %u (%s) unchanged", i, g->Hid);
    }
    for (i = 0; i < 6 && i < RK_MSHC_SOC_COUNT; i++) {
        const RK_MSHC_SOC *t = &RkMshcSocTable[i], *g = &mshc[i];
        int same = strcmp(t->Hid, g->Hid) == 0 && t->Soc == g->Soc &&
                   t->ControllerBase == g->ControllerBase && t->IsSdio == g->IsSdio &&
                   t->ClkSelPa == g->ClkSelPa &&
                   t->MuxShift == g->MuxShift && t->MuxBits == g->MuxBits &&
                   t->DivShift == g->DivShift && t->DivBits == g->DivBits &&
                   t->ParentCount == g->ParentCount && t->SlowestMux == g->SlowestMux &&
                   t->SlowestDiv == g->SlowestDiv && t->PhasePa == g->PhasePa;
        for (k = 0; k < RK_MSHC_MAX_PARENTS; k++) {
            same = same && t->ParentHz[k] == g->ParentHz[k];
        }
        CHECK(same, "MSHC entry %u (%s) unchanged", i, g->Hid);
    }
    for (i = 0; i < 2 && i < SARADC_SOC_COUNT; i++) {
        const SARADC_SOC *t = &SaradcSocTable[i], *g = &adc[i];
        CHECK(strcmp(t->Hid, g->Hid) == 0 && t->Soc == g->Soc && t->Base == g->Base &&
              t->Layout == g->Layout && t->Bits == g->Bits && t->Channels == g->Channels &&
              t->RegsMin == g->RegsMin, "SARADC entry %u (%s) unchanged", i, g->Hid);
    }

    /* The HID lists the drivers match against, in the same order. */
    CHECK(sizeof(RkEmmcSocHids) / sizeof(RkEmmcSocHids[0]) == 2 &&
          strcmp(RkEmmcSocHids[0], "RKCP0D40") == 0 && strcmp(RkEmmcSocHids[1], "RKCP6D40") == 0,
          "eMMC HIDs");
    CHECK(RK_MSHC_SOC_HID_COUNT == 4 && strcmp(RkMshcSocHids[0], "RKCPFE2C") == 0 &&
          strcmp(RkMshcSocHids[1], "RKCPFE2D") == 0 && strcmp(RkMshcSocHids[2], "RKCP6E2C") == 0 &&
          strcmp(RkMshcSocHids[3], "RKCP6E2D") == 0, "MSHC HIDs");
    CHECK(SARADC_SOC_HID_COUNT == 2 && strcmp(SaradcSocHids[0], "RKCP0ADC") == 0 &&
          strcmp(SaradcSocHids[1], "RKCP6ADC") == 0, "SARADC HIDs");

    /* The SD/SDIO role the driver sets before the HID is looked at. */
    CHECK(RkMshcSocIsSdioBase(0x2A320000ULL) && !RkMshcSocIsSdioBase(0x2A310000ULL) &&
          RkMshcSocIsSdioBase(0xFE2C0000ULL) && !RkMshcSocIsSdioBase(0xFE2B0000ULL),
          "IsSdioBase as before");
}

/*
 * What edk2-rk3588 publishes on the TaishanPi 4M and these drivers must not
 * take: the SD slot (worproject's dwcmshc drives it through the SiP
 * service), the SDIO controller and the two I2S controllers it calls
 * RKCP3003. Its SARADC is taken (TestSaradc).
 */
static void TestRk3588Refused(void)
{
    unsigned int i;

    CHECK(RkMshcSocFind("RKCPFE2C", 0xFE2C0000ULL) == 0, "RK3588 SD slot refused by dwcmshc");
    CHECK(RkMshcSocFind("RKCPFE2D", 0xFE2D0000ULL) == 0, "RK3588 SDIO refused by dwcmshc");
    for (i = 0; i < RK_MSHC_SOC_COUNT; i++) {
        CHECK(RkMshcSocTable[i].Soc != RkSocRk3588, "no RK3588 MSHC entry");
    }
    CHECK(SaradcSocFind("RKCP6ADC", 0xFEC10000ULL) == 0, "RK3566 HID at the RK3588 SARADC base");
    CHECK(SpiSocFind("RKCP3003", 0xFE470000ULL) == 0, "RK3588 I2S0 refused by rk3xspi");
    CHECK(SpiSocFind("RKCP3003", 0xFE480000ULL) == 0, "RK3588 I2S1 refused by rk3xspi");
    CHECK(SpiSocFind("RKCP3003", 0xFEB00000ULL) == 0, "RK3588 SPI0 not claimed either");
}

/* rk3xspi: the five RK3576 SPI controllers of edk2-rk3576 Spi.asl. */
static void TestSpi(void)
{
    static const unsigned long long rk3576[] = {
        0x2ACF0000ULL, 0x2AD00000ULL, 0x2AD10000ULL, 0x2AD20000ULL, 0x2AD30000ULL
    };
    RK_SOC_WCHAR buf[64];
    unsigned long n;
    unsigned int i;

    CHECK(SPI_SOC_COUNT == 5, "five SPI entries");
    for (i = 0; i < 5; i++) {
        const SPI_SOC *e = SpiSocFind("RKCP3003", rk3576[i]);
        CHECK(e && e->Soc == RkSocRk3576, "RK3576 SPI%u", i);
    }
    CHECK(SpiSocFind("RKCP3003", 0x2A340000ULL) == 0, "RK3576 SFC is not an SPI controller");
    n = Utf16(buf, 64, "ACPI\\RKCP3003\0*RKCP3003\0\0", 25);
    CHECK(RkSocMatchHid(buf, n, SpiSocHids, SPI_SOC_HID_COUNT) == 0, "RKCP3003 list");
}

static void TestMshc(void)
{
    unsigned int i;

    for (i = 0; i < RK_MSHC_SOC_COUNT; i++) {
        const RK_MSHC_SOC *e = &RkMshcSocTable[i];
        unsigned int khz;

        if (e->Soc != RkSocRk3576) {
            continue;
        }
        /* The old code chose the register by base, whatever the HID. */
        CHECK(e->IsSdio == (e->ControllerBase == RK3576_SDIO_PHYS_BASE), "%s IsSdio", e->Hid);
        CHECK(e->ClkSelPa == (e->IsSdio ? RK3576_CRU_CLKSEL_CON104 : RK3576_CRU_CLKSEL_CON105),
              "%s clock select address", e->Hid);
        CHECK(e->PhasePa == 0, "RK3576 phases stay in the controller");
        CHECK(RkMshcSocIsSdioBase(e->ControllerBase) == (e->ControllerBase == RK3576_SDIO_PHYS_BASE),
              "IsSdioBase 0x%llX", e->ControllerBase);
        for (khz = 1; khz <= 400000; khz++) {
            unsigned int nowHz, oldHz;
            unsigned int now = RkMshcClockSelect(e, khz, &nowHz);
            unsigned int old = OldMshcValue(e->IsSdio, khz, &oldHz);
            CHECK(now == old && nowHz == oldHz,
                  "RK3576 %s %u kHz: 0x%08X %u Hz, was 0x%08X %u Hz",
                  e->IsSdio ? "sdio" : "sdmmc", khz, now, nowHz, old, oldHz);
        }
    }
    CHECK(RkMshcSocIsSdioBase(0x2A300000ULL) == 0, "unknown base is not SDIO");

    /* Phases: the old internal-phase arithmetic, and Linux's CRU phase. */
    {
        static const unsigned int rates[] = { 1000, 187500, 375000, 400000, 12000000, 25000000,
                                              49500000, 50000000, 100000000, 150000000,
                                              200000000 };
        unsigned int r, d;

        for (r = 0; r < sizeof(rates) / sizeof(rates[0]); r++) {
            for (d = 0; d < 720; d++) {
                CHECK(RkMmcPhaseValue(rates[r], d) == OldPhaseValue(rates[r], d),
                      "phase %u Hz %u deg", rates[r], d);
                if (d < 360) {
                    CHECK(RkMmcPhaseValue(rates[r], d) == LinuxCruPhaseValue(rates[r], (int)d),
                          "CRU phase %u Hz %u deg", rates[r], d);
                }
            }
        }
    }

    /* RK3566 */
    {
        const RK_MSHC_SOC *sd = RkMshcSocFind("RKCP6E2C", 0xFE2B0000ULL);
        const RK_MSHC_SOC *sdio = RkMshcSocFind("RKCP6E2D", 0xFE2C0000ULL);
        unsigned int hz;

        CHECK(sd && sdio, "RK3566 entries");
        if (sd && sdio) {
            CHECK(!sd->IsSdio && sdio->IsSdio, "RK3566 roles");
            CHECK(sd->ClkSelPa == 0xFDD20178ULL && sdio->ClkSelPa == 0xFDD20178ULL,
                  "CRU_CLKSEL_CON30");
            CHECK(sd->PhasePa == 0xFDD20580ULL && sdio->PhasePa == 0xFDD20588ULL,
                  "SDMMC0_CON0 / SDMMC1_CON0");
            CHECK(RkMshcClockSelect(sd, 400, &hz) == 0x07000500 && hz == 375000, "sdmmc0 400 kHz");
            CHECK(RkMshcClockSelect(sd, 25000, &hz) == 0x07000400 && hz == 25000000, "sdmmc0 25 MHz");
            CHECK(RkMshcClockSelect(sd, 50000, &hz) == 0x07000300 && hz == 50000000, "sdmmc0 50 MHz");
            CHECK(RkMshcClockSelect(sd, 150000, &hz) == 0x07000200 && hz == 150000000, "sdmmc0 150 MHz");
            CHECK(RkMshcClockSelect(sd, 200000, &hz) == 0x07000100 && hz == 200000000, "sdmmc0 200 MHz");
            CHECK(RkMshcClockSelect(sd, 12000, &hz) == 0x07000000 && hz == 12000000, "sdmmc0 12 MHz");
            CHECK(RkMshcClockSelect(sd, 100, &hz) == 0x07000500 && hz == 375000, "sdmmc0 below 375 kHz");
            CHECK(RkMshcClockSelect(sdio, 400, &hz) == 0x70005000 && hz == 375000, "sdmmc1 400 kHz");
            CHECK(RkMshcClockSelect(sdio, 50000, &hz) == 0x70003000 && hz == 50000000, "sdmmc1 50 MHz");
        }
        CHECK(RkMshcSocFind("RKCP6E2C", 0xFE2C0000ULL) == 0, "RK3566 SD HID on sdmmc1");
        CHECK(RkMshcSocFind("RKCPFE2C", 0xFE2B0000ULL) == 0, "RK3576 HID at an RK3566 base");
        CHECK(RkMshcSocFind("RKCP6E2C", 0x2A310000ULL) == 0, "RK3566 HID at an RK3576 base");
        CHECK(RkMshcSocIsSdioBase(0xFE2C0000ULL) && !RkMshcSocIsSdioBase(0xFE2B0000ULL),
              "RK3566 SDIO base");
    }
}

static void TestSaradc(void)
{
    const SARADC_SOC *a = SaradcSocFind("RKCP0ADC", 0x2AE00000ULL);
    const SARADC_SOC *b = SaradcSocFind("RKCP6ADC", 0xFE720000ULL);

    CHECK(a && a->Soc == RkSocRk3576 && a->Layout == SaradcLayoutV2 && a->Bits == 12 &&
          a->RegsMin == 0x140, "RK3576 SARADC as before");
    CHECK(b && b->Soc == RkSocRk3566 && b->Layout == SaradcLayoutV1 && b->Bits == 10 &&
          b->RegsMin <= 0x100, "RK3566 SARADC v1, 10 bits, fits its 0x100 window");
    CHECK(SaradcSocFind("RKCP0ADC", 0xFE720000ULL) == 0, "v2 HID at the v1 base");
    CHECK(SaradcSocFind("RKCP6ADC", 0x2AE00000ULL) == 0, "v1 HID at the v2 base");
    {
        const SARADC_SOC *c = SaradcSocFind("RKCP0ADC", 0xFEC10000ULL);
        /* rk3588-base.dtsi adc@fec10000, rockchip_saradc.c rk3588_saradc_data */
        CHECK(c && c->Soc == RkSocRk3588 && c->Layout == SaradcLayoutV2 && c->Bits == 12 &&
              c->Channels == 8 && c->RegsMin == 0x140, "RK3588 SARADC v2, 12 bits, 8 channels");
        CHECK(SaradcSocFind("RKCP0ADC", 0xFEC00000ULL) == 0, "RK3588 TSADC base is not the SARADC");
    }
}

/* Every address a table can make a driver map belongs to that SoC's CRU. */
static void TestNoCrossSoc(void)
{
    unsigned int i;

    for (i = 0; i < RK_EMMC_SOC_COUNT; i++) {
        const RK_EMMC_SOC *e = &RkEmmcSocTable[i];
        if (e->Soc == RkSocRk3576) {
            CHECK(InRange(e->ClkSelPa, 0x27200000ULL, 0x1000), "%s CRU", e->Hid);
        } else if (e->Soc == RkSocRk3566) {
            CHECK(InRange(e->ClkSelPa, 0xFDD20000ULL, 0x1000), "%s CRU", e->Hid);
        } else if (e->Soc == RkSocRk3588) {
            /* CRU 0xFD7C0000, 0x5C000 long (rk3588-base.dtsi) */
            CHECK(InRange(e->ClkSelPa, RK3588_CRU_BASE, 0x5C000), "%s CRU", e->Hid);
        } else {
            CHECK(0, "eMMC entry %u: SoC with no CRU range in this test", i);
        }
    }
    /* A HID may name several SoCs, but a (HID, base) pair only one entry. */
    for (i = 0; i < RK_EMMC_SOC_COUNT; i++) {
        unsigned int j;
        for (j = i + 1; j < RK_EMMC_SOC_COUNT; j++) {
            CHECK(!(RkSocHidEqual(RkEmmcSocTable[i].Hid, RkEmmcSocTable[j].Hid) &&
                    RkEmmcSocTable[i].ControllerBase == RkEmmcSocTable[j].ControllerBase),
                  "eMMC entries %u and %u are the same pair", i, j);
        }
    }
    for (i = 0; i < RK_MSHC_SOC_COUNT; i++) {
        const RK_MSHC_SOC *e = &RkMshcSocTable[i];
        if (e->Soc == RkSocRk3576) {
            CHECK(InRange(e->ClkSelPa, 0x27200000ULL, 0x1000) && e->PhasePa == 0, "%s CRU", e->Hid);
        } else if (e->Soc == RkSocRk3566) {
            CHECK(InRange(e->ClkSelPa, 0xFDD20000ULL, 0x1000) &&
                  InRange(e->PhasePa, 0xFDD20000ULL, 0x1000 - 8), "%s CRU", e->Hid);
        } else {
            CHECK(0, "MSHC entry %u: SoC with no CRU range in this test", i);
        }
    }
    /* A HID names one SoC only. */
    for (i = 0; i < RK_MSHC_SOC_COUNT; i++) {
        unsigned int j;
        for (j = 0; j < RK_MSHC_SOC_COUNT; j++) {
            if (RkSocHidEqual(RkMshcSocTable[i].Hid, RkMshcSocTable[j].Hid)) {
                CHECK(RkMshcSocTable[i].Soc == RkMshcSocTable[j].Soc, "%s: one SoC",
                      RkMshcSocTable[i].Hid);
            }
        }
    }
    CHECK(strcmp(RkSocName(RkSocRk3566), "RK3566") == 0 &&
          strcmp(RkSocName(RkSocUnknown), "unknown SoC") == 0, "names");
}

int main(void)
{
    TestHidMatch();
    TestEmmc();
    TestEmmcRk3588();
    TestEarlierEntriesUnchanged();
    TestMshc();
    TestSaradc();
    TestSpi();
    TestRk3588Refused();
    TestNoCrossSoc();

    printf("%ld checks, %d failed\n", checks, failures);
    return failures ? 1 : 0;
}
