/*
 * rk_soc.h - which Rockchip SoC a device is on, from its ACPI hardware ID
 *
 * A driver in this repository that writes a register outside its own _CRS
 * window (a clock select in the CRU, a phase register) must know which SoC
 * it is running on: the same physical address is the CRU on one SoC and
 * DRAM on another (0x27200464, the RK3576 eMMC clock select, is ordinary
 * memory on an RK3566). The firmware says which SoC it is through the _HID
 * it gives the device: each SoC's controllers get HIDs of their own where a
 * driver needs to tell them apart (RKCP0D40 is the RK3576 eMMC, RKCP6D40
 * the RK3566 one). Where a HID was there first, the register base tells the
 * SoCs apart instead: edk2-rk3588 gives its eMMC RKCP0D40 too, at
 * 0xFE2E0000, which is DRAM on an RK3576. Each driver keeps a table of the
 * (HID, register base) pairs it knows, with the SoC and that controller's
 * constants; a device
 * whose pair is not in the table is refused before anything outside its
 * own window is mapped. Nothing here maps or writes anything.
 *
 * Plain C with no headers: the same file builds into the drivers (C and
 * C++, kernel mode) and into the host test (tools/socidtest). Hardware IDs
 * are UTF-16, as Windows returns them; the host has a 4-byte wchar_t, so
 * the type is spelled out.
 *
 * Copyright (c) 2026 Ga Hing Woo <gahing@gahingwoo.com>
 * SPDX-License-Identifier: GPL-2.0-only
 */

#ifndef RK_SOC_H
#define RK_SOC_H

typedef unsigned short RK_SOC_WCHAR;

typedef enum _RK_SOC {
    RkSocUnknown = 0,
    RkSocRk3576 = 1,
    RkSocRk3566 = 2,
    RkSocRk3568 = 3,
    RkSocRk3588 = 4
} RK_SOC;

static __inline const char *
RkSocName(RK_SOC Soc)
{
    switch (Soc) {
    case RkSocRk3576: return "RK3576";
    case RkSocRk3566: return "RK3566";
    case RkSocRk3568: return "RK3568";
    case RkSocRk3588: return "RK3588";
    default:          return "unknown SoC";
    }
}

static __inline int
RkSocUpper(int c)
{
    return (c >= 'a' && c <= 'z') ? c - 'a' + 'A' : c;
}

/*
 * Is the hardware ID Id (Len characters, not terminated) exactly
 * "ACPI\<Hid>" or "*<Hid>"? Case does not matter. These are the two forms
 * the ACPI bus driver reports for a _HID.
 */
static __inline int
RkSocIdIsHid(const RK_SOC_WCHAR *Id, unsigned long Len, const char *Hid)
{
    unsigned long skip;
    unsigned long n;
    unsigned long i;

    if (Len >= 5 && RkSocUpper(Id[0]) == 'A' && RkSocUpper(Id[1]) == 'C' &&
        RkSocUpper(Id[2]) == 'P' && RkSocUpper(Id[3]) == 'I' && Id[4] == '\\') {
        skip = 5;
    } else if (Len >= 1 && Id[0] == '*') {
        skip = 1;
    } else {
        return 0;
    }

    for (n = 0; Hid[n] != '\0'; n++) {
    }
    if (n == 0 || Len - skip != n) {
        return 0;
    }
    for (i = 0; i < n; i++) {
        if (RkSocUpper(Id[skip + i]) != RkSocUpper((unsigned char)Hid[i])) {
            return 0;
        }
    }
    return 1;
}

/*
 * The first of Hids[0..Count-1] that the REG_MULTI_SZ list Ids (Chars
 * characters, which may or may not include the terminators) names, or -1.
 * The list order decides when it names several: Hids are tried in turn
 * against every string of the list.
 */
static __inline int
RkSocMatchHid(const RK_SOC_WCHAR *Ids, unsigned long Chars,
              const char *const *Hids, unsigned int Count)
{
    unsigned int h;

    if (Ids == 0) {
        return -1;
    }
    for (h = 0; h < Count; h++) {
        unsigned long i = 0;

        while (i < Chars && Ids[i] != 0) {
            unsigned long len = 0;

            while (i + len < Chars && Ids[i + len] != 0) {
                len++;
            }
            if (RkSocIdIsHid(&Ids[i], len, Hids[h])) {
                return (int)h;
            }
            i += len + 1;
        }
    }
    return -1;
}

/* Same characters, as far as the shorter string goes and both end there. */
static __inline int
RkSocHidEqual(const char *A, const char *B)
{
    while (*A != '\0' && RkSocUpper((unsigned char)*A) == RkSocUpper((unsigned char)*B)) {
        A++;
        B++;
    }
    return *A == '\0' && *B == '\0';
}

#endif /* RK_SOC_H */
