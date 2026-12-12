/*
 * ft5x06.h - FocalTech FT5x06 family touch controller as a HID touch screen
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
#include <vhf.h>

#include "../../include/rk_dsd_km.h"

#define FT_POOL_TAG             ' 5TF'

/*
 * Register protocol, as the Linux edt-ft5x06 driver speaks it.
 *
 * M09, M12 and generic FocalTech firmware: one register byte, then a read.
 * A frame is read from 0x00: 3 bytes of header, then 6 bytes per point.
 *
 * M06 (old EDT firmware): a frame is the one-byte command 0xF9 followed by
 * a read of 0xAA 0xAA <length>, 2 more header bytes, 4 bytes per point and
 * an XOR checksum of everything before it.
 *
 * In both, a point is: [0] event (bits 7:6) and X bits 11:8, [1] X 7:0,
 * [2] id (bits 7:4) and Y bits 11:8, [3] Y 7:0.
 */
#define FT_REG_DATA             0x00
#define FT_REG_IDENT            0xBB    /* M06/M12: "EP0..." model string */
#define FT_REG_FW_VERSION       0xA6
#define FT_REG_CHIP_ID          0xA3
#define FT_REG_VENDOR_ID        0xA8
#define FT_M06_CMD_DATA         0xF9

#define FT_IDENT_LEN            22

#define FT_EVENT_DOWN           0
#define FT_EVENT_UP             1
#define FT_EVENT_ON             2
#define FT_EVENT_RESERVED       3

/* edt,edt-ft5406 (and edt-ft5x06) in Linux: five points. */
#define FT_MAX_POINTS           5

#define FT_GEN_OFFSET           3
#define FT_GEN_POINT_LEN        6
#define FT_M06_OFFSET           5
#define FT_M06_POINT_LEN        4
#define FT_FRAME_MAX            (FT_GEN_OFFSET + FT_GEN_POINT_LEN * FT_MAX_POINTS)

typedef enum _FT_VERSION {
    FtM06,
    FtM09,
    FtM12,
    FtEvFt,         /* EVERVISION FT5726: Y comes first */
    FtGeneric,
} FT_VERSION;

/* The 3.1 inch 480 x 800 panel of the TaishanPi 1M, if _DSD says nothing. */
#define FT_DEFAULT_SIZE_X       480
#define FT_DEFAULT_SIZE_Y       800
/* Pixel pitch of that panel, in 0.1 um: 3.1 in over 933 pixels diagonal. */
#define FT_DEFAULT_PITCH_100NM  844

#define FT_REPORT_ID_TOUCH      1
#define FT_REPORT_ID_MAX_COUNT  2

/* While a finger is down, read the controller this often even without an
 * interrupt: a controller that holds its line low while touched (instead of
 * pulsing it per frame) gives one edge per touch. */
#define FT_GUARD_POLL_MS        20
/* With no interrupt in _CRS at all. */
#define FT_POLL_MS              20

#define FT_I2C_TIMEOUT_MS       100

#include <pshpack1.h>
typedef struct _FT_HID_CONTACT {
    UCHAR   Flags;          /* bit 0 tip switch */
    UCHAR   ContactId;
    USHORT  X;
    USHORT  Y;
} FT_HID_CONTACT;

typedef struct _FT_HID_INPUT_REPORT {
    UCHAR           ReportId;
    FT_HID_CONTACT  Contact[FT_MAX_POINTS];
    USHORT          ScanTime;
    UCHAR           ContactCount;
} FT_HID_INPUT_REPORT;

typedef struct _FT_HID_FEATURE_MAX_COUNT {
    UCHAR   ReportId;
    UCHAR   ContactCountMaximum;
} FT_HID_FEATURE_MAX_COUNT;
#include <poppack.h>

C_ASSERT(sizeof(FT_HID_CONTACT) == 6);
C_ASSERT(sizeof(FT_HID_INPUT_REPORT) == 1 + 6 * FT_MAX_POINTS + 3);

typedef struct _FT_POINT {
    UCHAR   Id;
    USHORT  X;
    USHORT  Y;
} FT_POINT;

/* How raw controller coordinates become reported ones (Linux
 * touchscreen_report_pos order: invert on the raw axes, then swap). */
typedef struct _FT_GEOMETRY {
    ULONG   SizeX;          /* raw axis X, touchscreen-size-x */
    ULONG   SizeY;
    BOOLEAN InvertX;
    BOOLEAN InvertY;
    BOOLEAN SwapXY;
    ULONG   PhysX;          /* raw axis X length, 0.1 mm */
    ULONG   PhysY;
} FT_GEOMETRY;

#define FT_DESCRIPTOR_MAX       512

typedef struct _FT_DEVICE_CONTEXT {
    WDFDEVICE       Device;
    WDFIOTARGET     SpbTarget;
    LARGE_INTEGER   SpbConnectionId;
    BOOLEAN         HaveSpb;
    LARGE_INTEGER   ResetConnectionId;
    BOOLEAN         HaveReset;
    WDFINTERRUPT    Interrupt;
    WDFTIMER        Timer;
    WDFWAITLOCK     Lock;
    VHFHANDLE       Vhf;
    BOOLEAN         VhfStarted;
    BOOLEAN         Polled;
    BOOLEAN         Running;

    FT_VERSION      Version;
    FT_GEOMETRY     Geo;

    /* Per controller track id (0..FT_MAX_POINTS-1), as Linux keeps its MT
     * slots: a point marked "reserved" in a frame leaves its slot as it was. */
    BOOLEAN         SlotDown[FT_MAX_POINTS];
    USHORT          SlotX[FT_MAX_POINTS];
    USHORT          SlotY[FT_MAX_POINTS];

    /* Contacts down after the last frame sent. */
    FT_POINT        Down[FT_MAX_POINTS];
    ULONG           DownCount;

    ULONG           ReadErrors;

    UCHAR           Descriptor[FT_DESCRIPTOR_MAX];
    USHORT          DescriptorLength;
} FT_DEVICE_CONTEXT, *PFT_DEVICE_CONTEXT;

WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(FT_DEVICE_CONTEXT, FtGetContext)

#define FT_LOG(fmt, ...) \
    DbgPrintEx(DPFLTR_IHVDRIVER_ID, DPFLTR_ERROR_LEVEL, "ft5x06: " fmt "\n", __VA_ARGS__)

/* hid.c */
NTSTATUS FtBuildDescriptor(_Inout_ PFT_DEVICE_CONTEXT Ctx);
EVT_VHF_ASYNC_OPERATION FtEvtVhfGetFeature;
VOID FtReportFrame(_In_ PFT_DEVICE_CONTEXT Ctx, _In_reads_opt_(Count) const FT_POINT *Now, _In_ ULONG Count);
