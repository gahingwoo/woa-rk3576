/*
 * rk_eqos_soc.h - dwc_eqos: the GMACs it knows, per SoC, and what the
 * driver writes outside the controller's own registers on each
 *
 * On RK3576 and RK3588 the driver writes nothing outside its _CRS window:
 * the firmware sets the RGMII delays before boot, and the TX clock for each
 * link speed through the _DSM (D637828D-556C-4829-966A-237072F00FF1,
 * function 1). Those entries are here so the SoC is named, and they carry
 * no GRF or CRU address. A GMAC that is in no entry is driven the same way.
 *
 * On RK3566 the driver calls the same _DSM first. If the firmware has none
 * (edk2-rk356x before the TaishanPi 1M Gmac1.asl), it sets the RGMII speed
 * clock in the CRU itself, to the same values. When the _DSD gives
 * "tx_delay" and "rx_delay", it also writes the RGMII delays to the GRF;
 * without them the GRF stays as the firmware set it. The SoC is told by
 * the register base: the firmware gives this GMAC the same HID, RKCP6543,
 * on every SoC.
 *
 * Plain C with no headers, shared by the driver and tools/socidtest.
 *
 * RK3576  gmac0 0x2A220000, gmac1 0x2A230000 (rk3576.dtsi)
 * RK3588  gmac0 0xFE1B0000, gmac1 0xFE1C0000 (rk3588-base.dtsi)
 * RK3566  gmac1 0xFE010000 (rk356x-base.dtsi; gmac0 is RK3568 only), RGMII
 *   SYS_GRF 0xFDC60000 (rk356x-base.dtsi grf: syscon@fdc60000), mainline
 *   dwmac-rk.c rk3568_set_to_rgmii and rk3568_ops:
 *     RK3568_GRF_GMAC1_CON0 0x388: CLK_RX_DL_CFG [14:8], CLK_TX_DL_CFG [6:0]
 *     RK3568_GRF_GMAC1_CON1 0x38C: MODE_RMII_RGMII clear [7], phy_intf_sel
 *       [6:4] = 1 (RGMII), RXCLK_DLY_ENABLE [1], TXCLK_DLY_ENABLE [0]
 *   CRU 0xFDD20000, RK3568_CLKSEL_CON(33) = 0x184 (mainline clk-rk3568.c):
 *     clk_gmac1_rgmii_speed mux [5:4] over clk_gmac1 (125 MHz, 0 and 1),
 *     clk_gmac1_tx_div50 (2.5 MHz, 2), clk_gmac1_tx_div5 (25 MHz, 3); what
 *     rk_set_clk_mac_speed asks clk_set_rate for: 125, 25, 2.5 MHz.
 *   MAC_Version SNPSVER: the firmware's own DwcEqosSnpDxe (EqosIdentify)
 *   takes 0x51 and 0x52 only and runs on the RK3566 and RK3568 GMACs.
 *
 * Copyright (c) 2026 Ga Hing Woo <gahing@gahingwoo.com>
 * SPDX-License-Identifier: GPL-2.0-only
 */

#ifndef RK_EQOS_SOC_H
#define RK_EQOS_SOC_H

#include "../../include/rk_soc.h"

typedef struct _RK_EQOS_SOC {
    const char *Hid;
    RK_SOC Soc;
    unsigned long long ControllerBase;  /* the _CRS register window */
    unsigned int SnpsVerMin;            /* MAC_Version [7:0] accepted */
    unsigned int SnpsVerMax;
    unsigned long long GrfCon0Pa;       /* 0: the firmware sets the delays; else
                                           CON0 (delays), CON1 at +4 (mode) */
    unsigned long long SpeedClkPa;      /* 0: the TX clock through the _DSM only;
                                           else also the CRU mux of the RGMII
                                           speed clock, when the _DSM fails */
    unsigned int SpeedMuxShift;
    unsigned int SpeedMuxBits;
    unsigned int SpeedMux1000;          /* mux value for 1000, 100, 10 Mbit/s */
    unsigned int SpeedMux100;
    unsigned int SpeedMux10;
} RK_EQOS_SOC;

#define RK_EQOS_DSM_ONLY(_soc, _base) \
    { "RKCP6543", _soc, _base, 0x51, 0x52, 0, 0, 0, 0, 0, 0, 0 }

static const RK_EQOS_SOC RkEqosSocTable[] = {
    RK_EQOS_DSM_ONLY(RkSocRk3576, 0x2A220000ULL),
    RK_EQOS_DSM_ONLY(RkSocRk3576, 0x2A230000ULL),
    RK_EQOS_DSM_ONLY(RkSocRk3588, 0xFE1B0000ULL),
    RK_EQOS_DSM_ONLY(RkSocRk3588, 0xFE1C0000ULL),
    { "RKCP6543", RkSocRk3566, 0xFE010000ULL, 0x51, 0x52,
      0xFDC60388ULL,
      0xFDD20184ULL, 4, 2, 0, 3, 2 },
};

#define RK_EQOS_SOC_COUNT   (sizeof(RkEqosSocTable) / sizeof(RkEqosSocTable[0]))

static const char *const RkEqosSocHids[] = { "RKCP6543" };
#define RK_EQOS_SOC_HID_COUNT   (sizeof(RkEqosSocHids) / sizeof(RkEqosSocHids[0]))

/* SNPSVER accepted for a GMAC in no entry: what the driver has always taken. */
#define RK_EQOS_SNPSVER_MIN     0x51
#define RK_EQOS_SNPSVER_MAX     0x52

/* The entry for this HID at this register base, or 0. */
static __inline const RK_EQOS_SOC *
RkEqosSocFind(const char *Hid, unsigned long long Base)
{
    unsigned int i;

    for (i = 0; i < RK_EQOS_SOC_COUNT; i++) {
        if (RkSocHidEqual(RkEqosSocTable[i].Hid, Hid) &&
            RkEqosSocTable[i].ControllerBase == Base) {
            return &RkEqosSocTable[i];
        }
    }
    return 0;
}

/*
 * The CRU write that selects the RGMII speed clock for a link of Mbps
 * (1000, 100 or 10; anything else is taken as 1000, as the driver's _DSM
 * call does), with the field's write mask in the upper half.
 */
static __inline unsigned int
RkEqosSpeedClkValue(const RK_EQOS_SOC *S, unsigned int Mbps)
{
    unsigned int mask = ((1u << S->SpeedMuxBits) - 1) << S->SpeedMuxShift;
    unsigned int mux;

    switch (Mbps) {
    case 10:  mux = S->SpeedMux10; break;
    case 100: mux = S->SpeedMux100; break;
    default:  mux = S->SpeedMux1000; break;
    }
    return (mask << 16) | ((mux << S->SpeedMuxShift) & mask);
}

/* RK3568_GRF_GMACn_CON0: RX delay [14:8], TX delay [6:0], with the mask. */
static __inline unsigned int
RkEqosGrfDelayValue(unsigned int TxDelay, unsigned int RxDelay)
{
    return (0x7F7Fu << 16) | ((RxDelay & 0x7Fu) << 8) | (TxDelay & 0x7Fu);
}

/*
 * RK3568_GRF_GMACn_CON1 for RGMII with both delay lines on: mode [7] clear
 * (RMII/RGMII, not SGMII), phy_intf_sel [6:4] = 1 (RGMII), RXCLK_DLY_ENABLE
 * [1], TXCLK_DLY_ENABLE [0], with the mask of those bits.
 */
#define RK_EQOS_GRF_CON1_RGMII  ((0x00F3u << 16) | (1u << 4) | (1u << 1) | (1u << 0))

#endif /* RK_EQOS_SOC_H */
