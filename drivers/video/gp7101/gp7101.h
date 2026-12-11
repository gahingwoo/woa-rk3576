/*
 * gp7101.h - Guestgood GP7101 I2C-to-PWM converter as a display backlight
 *
 * Copyright (c) 2026 Ga Hing Woo <gahing@gahingwoo.com>
 * SPDX-License-Identifier: GPL-2.0-only
 */

#pragma once

#include <ntddk.h>
#include <wdf.h>
#include <ntstrsafe.h>
#include <acpiioct.h>
#define RESHUB_USE_HELPER_ROUTINES
#include <reshub.h>
#include <spb.h>
#include <gpio.h>
#include <ntddvdeo.h>

#include "../../include/rk_dsd_km.h"

#define GP_POOL_TAG             '1017'

/*
 * GP7101 datasheet V1.3 (2019-10-08), 3.2.3 and 3.2.4: command 0x03 and one
 * byte sets the duty to DATA / 0xFF (8-bit mode); command 0x02 and two bytes,
 * low first, sets it to DATA / 0xFFFF (16-bit mode). The command sequence
 * that stores the value in the chip (3.2.5) is never sent.
 */
#define GP_CMD_PWM8             0x03
#define GP_CMD_PWM16            0x02

/* The mainline gp7101_bl driver: 0..254, 0 is off, 128 by default. */
#define GP_DEFAULT_MAX          254
#define GP_DEFAULT_BRIGHTNESS   128

#define GP_I2C_TIMEOUT_MS       100

/* User-mode name for tools: \\.\GP7101Backlight */
#define GP_DOS_NAME             L"\\DosDevices\\GP7101Backlight"

typedef struct _GP_DEVICE_CONTEXT {
    WDFDEVICE       Device;
    WDFIOTARGET     SpbTarget;
    WDFIOTARGET     EnableTarget;
    LARGE_INTEGER   SpbConnectionId;
    LARGE_INTEGER   EnableConnectionId;
    BOOLEAN         HaveSpb;
    BOOLEAN         HaveEnable;

    ULONG           Max;            /* max-brightness; above 255: 16-bit mode */
    BOOLEAN         Wide;
    BOOLEAN         Inverted;
    ULONG           Percent;        /* what Windows sees, 0..100 */
    BOOLEAN         UserSet;        /* Percent came from the registry or an IOCTL */
} GP_DEVICE_CONTEXT, *PGP_DEVICE_CONTEXT;

WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(GP_DEVICE_CONTEXT, GpGetContext)

#define GP_LOG(fmt, ...) \
    DbgPrintEx(DPFLTR_IHVDRIVER_ID, DPFLTR_ERROR_LEVEL, "gp7101: " fmt "\n", __VA_ARGS__)
