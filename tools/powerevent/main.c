/*
 * powerevent: print why the board last powered up or reset, as edk2-rk3576
 * recorded it at boot (Rk806I2cPowerOffDxe, volatile UEFI variable
 * RkPowerEvent, GUID 6954c8b6-778f-4603-aeea-ccaf87d97db0).
 *
 * Windows, as administrator:
 *     powerevent              read the variable and print it
 * Anywhere:
 *     powerevent --hex HEX    decode 24 bytes given as hex (for example
 *                             from UEFI Shell "dmpstore RkPowerEvent")
 *
 * Exit: 0 printed, 1 usage or bad input, 2 variable not present (older
 * firmware, or a board without the RK806 on I2C), 3 could not read it.
 *
 * ON_SOURCE and OFF_SOURCE are printed raw: their bits are not documented.
 * Compare them with known resets (Restart, power-button shutdown, a
 * watchdog reset from tools/wdthang, a power cut).
 *
 * Copyright (c) 2026, Jiaxing Hu <gahing@gahingwoo.com>
 * SPDX-License-Identifier: BSD-2-Clause-Patent
 */

#include <stdint.h>
#include <stdio.h>
#include <string.h>

#ifdef _WIN32
#include <windows.h>
#endif

#define PE_SIZE       24
#define PE_SIGNATURE  0x45504B52u   /* 'R','K','P','E' little endian */

static uint32_t Le32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static uint16_t Le16(const uint8_t *p)
{
    return (uint16_t)(p[0] | (p[1] << 8));
}

static void Bit(int set, const char *name, int *any)
{
    if (set) {
        printf("%s%s", *any ? ", " : " (", name);
        *any = 1;
    }
}

static void EndBits(int any)
{
    printf(any ? ")\n" : "\n");
}

/* Field names and positions: vendor kernel drivers/mfd/rk806-core.c. */
static int Decode(const uint8_t *b, size_t len)
{
    int any;

    if (len < PE_SIZE || Le32(b) != PE_SIGNATURE || Le16(b + 4) != 1 || Le16(b + 6) < PE_SIZE) {
        fprintf(stderr, "not an RkPowerEvent version 1 record (%u bytes)\n", (unsigned)len);
        return 1;
    }

    printf("RkPowerEvent v1%s\n", (b[12] & 1) ? "" : " (the PMIC did not answer every read: values may be 0)");

    printf("ON_SOURCE          0x%02x\n", b[18]);
    printf("OFF_SOURCE         0x%02x\n", b[19]);

    any = 0;
    printf("SYS_STS            0x%02x", b[13]);
    Bit(b[13] & 0x80, "PWRON", &any);
    Bit(b[13] & 0x40, "VDC", &any);
    Bit(b[13] & 0x20, "VB_UV", &any);
    Bit(b[13] & 0x10, "VB_LO", &any);
    Bit(b[13] & 0x08, "HOTDIE", &any);
    Bit(b[13] & 0x04, "TSD", &any);
    Bit(b[13] & 0x01, "VB_OV", &any);
    EndBits(any);

    any = 0;
    printf("INT_STS0           0x%02x", b[20]);
    Bit(b[20] & 0x01, "PWRON_FALL", &any);
    Bit(b[20] & 0x02, "PWRON_RISE", &any);
    Bit(b[20] & 0x04, "PWRON", &any);
    Bit(b[20] & 0x08, "PWRON_LP", &any);
    Bit(b[20] & 0x10, "HOTDIE", &any);
    Bit(b[20] & 0x20, "VDC_RISE", &any);
    Bit(b[20] & 0x40, "VDC_FALL", &any);
    Bit(b[20] & 0x80, "VB_LO", &any);
    EndBits(any);

    any = 0;
    printf("INT_STS1           0x%02x", b[21]);
    Bit(b[21] & 0x08, "CRC_ERROR", &any);
    Bit(b[21] & 0x10, "SLP3_GPIO", &any);
    Bit(b[21] & 0x20, "SLP2_GPIO", &any);
    Bit(b[21] & 0x40, "SLP1_GPIO", &any);
    Bit(b[21] & 0x80, "WDT", &any);
    EndBits(any);

    printf("SYS_CFG0           0x%02x (VB_LO_ACT %s, VB_LO_SEL %u)\n",
           b[14], (b[14] & 0x08) ? "interrupt" : "shutdown", b[14] & 7u);
    printf("SYS_CFG1           0x%02x\n", b[15]);
    printf("SYS_CFG3           0x%02x (RST_FUN %u)\n", b[16], (b[16] >> 6) & 3u);
    printf("PMIC watchdog      0x%02x (%s)\n", b[17], (b[17] & 0x08) ? "enabled" : "off");

    any = 0;
    printf("CRU_GLBRST_ST_NCLR 0x%04x", (unsigned)Le32(b + 8));
    Bit(Le32(b + 8) & 0x0004, "first global reset by TSADC", &any);
    Bit(Le32(b + 8) & 0x0008, "second global reset by TSADC", &any);
    Bit(Le32(b + 8) & 0x1000, "WDT_NS", &any);
    EndBits(any);
    return 0;
}

static int HexValue(char c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

/* Hex digits; spaces, colons and dashes between bytes are skipped. */
static int DecodeHex(const char *s)
{
    uint8_t b[64];
    size_t  n = 0;
    int     hi = -1;

    for (; *s != '\0'; s++) {
        int v = HexValue(*s);
        if (v < 0) {
            if (*s == ' ' || *s == ':' || *s == '-') continue;
            fprintf(stderr, "bad hex digit '%c'\n", *s);
            return 1;
        }
        if (hi < 0) {
            hi = v;
        } else {
            if (n == sizeof(b)) {
                fprintf(stderr, "too many bytes\n");
                return 1;
            }
            b[n++] = (uint8_t)((hi << 4) | v);
            hi = -1;
        }
    }
    if (hi >= 0) {
        fprintf(stderr, "odd number of hex digits\n");
        return 1;
    }
    return Decode(b, n);
}

#ifdef _WIN32
static int ReadVariable(void)
{
    HANDLE           token;
    TOKEN_PRIVILEGES tp;
    uint8_t          b[64];
    DWORD            len, err;

    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_ADJUST_PRIVILEGES | TOKEN_QUERY, &token) ||
        !LookupPrivilegeValueW(NULL, L"SeSystemEnvironmentPrivilege", &tp.Privileges[0].Luid)) {
        fprintf(stderr, "cannot open the process token (%lu)\n", GetLastError());
        return 3;
    }
    tp.PrivilegeCount = 1;
    tp.Privileges[0].Attributes = SE_PRIVILEGE_ENABLED;
    AdjustTokenPrivileges(token, FALSE, &tp, 0, NULL, NULL);
    err = GetLastError();
    CloseHandle(token);
    if (err != ERROR_SUCCESS) {
        fprintf(stderr, "SeSystemEnvironmentPrivilege not available (%lu): run as administrator\n", err);
        return 3;
    }

    len = GetFirmwareEnvironmentVariableW(L"RkPowerEvent", L"{6954c8b6-778f-4603-aeea-ccaf87d97db0}", b, sizeof(b));
    if (len == 0) {
        err = GetLastError();
        if (err == ERROR_ENVVAR_NOT_FOUND) {
            printf("RkPowerEvent not present: the firmware predates it, or this board has no RK806 on I2C\n");
            return 2;
        }
        fprintf(stderr, "GetFirmwareEnvironmentVariable failed (%lu)\n", err);
        return 3;
    }
    return Decode(b, len);
}
#endif

int main(int argc, char **argv)
{
    if (argc == 3 && strcmp(argv[1], "--hex") == 0) {
        return DecodeHex(argv[2]);
    }
    if (argc == 1) {
#ifdef _WIN32
        return ReadVariable();
#else
        fprintf(stderr, "reading the variable needs Windows; use --hex\n");
        return 1;
#endif
    }
    fprintf(stderr, "usage: powerevent [--hex HEX]\n");
    return 1;
}
