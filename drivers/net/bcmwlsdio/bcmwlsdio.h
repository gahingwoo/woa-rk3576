/*
 * bcmwlsdio.h - KMDF function driver for the Broadcom BCM43456 Wi-Fi
 * (AMPAK AP6256, TaishanPi 3M) and BCM43752 Wi-Fi (BW3752-50B1, ArmSoM
 * CM5) on the RK3576 SDIO controller.
 *
 * Stages 0 to 2 (W3 of docs/dev/wifi.md): open the SD bus driver's SDBUS
 * interface, talk CMD52/CMD53 to the card, identify the chip, download the
 * firmware, NVRAM and CLM blob, start the firmware and read its version.
 * Stage 3 (W4): a WiFiCx 1.0 Wi-Fi adapter for Windows' own Wi-Fi
 * (wificx.cpp, netadapter.c), when installed with bcmwlwifi.inf. The same
 * sources also build bcmwlwdi.sys (BWL_WDI): an NDIS WDI miniport for
 * Windows 10 (wdi.cpp, wdital.c), with the same WDI message handling
 * (wdicore.cpp) and the same bring-up (bringup.c). Everything
 * it learns goes to the device's registry key (Device Parameters), so a
 * board session can read it afterwards (flushed only from the bring-up work
 * item, see FlushThread).
 *
 * Copyright (c) 2026 Ga Hing Woo <gahing@gahingwoo.com>
 * SPDX-License-Identifier: GPL-2.0-only
 */

#pragma once

#include <ntddk.h>
#ifdef BWL_WDI
#include <ndis.h>
#endif
#include <wdf.h>
#ifdef BWL_WDI
#include <wdfminiport.h>
#endif
#include <ntstrsafe.h>
#include <ntddsd.h>
#ifndef BWL_WDI
#include <netadaptercx.h>
#include <net/virtualaddress.h>
#endif

EXTERN_C_START

#include "bwl.h"

struct _BWL_WIFI;                   /* wdicore.h */
struct _BWL_TAL;                    /* wdital.c (BWL_WDI) */

#define BWL_POOL_TAG    'lWcB'

#define BWL_LOG(fmt, ...) \
    DbgPrintEx(DPFLTR_IHVDRIVER_ID, DPFLTR_ERROR_LEVEL, "bcmwlsdio: " fmt "\n", __VA_ARGS__)

/*
 * Stage (DWORD under Device Parameters, set by both INFs to 0, kept across
 * updates):
 *   0  open the SDBUS interface and record what the bus driver says; no
 *      access to the card
 *   1  also identify: CCCR, chip ID, cores, RAM size (bwfm's attach)
 *   2  also download the firmware and start it, then read its version
 *   3  also the Wi-Fi adapter: firmware set-up, then WiFiCx (scan, connect,
 *      keys, data). Only on function 1, and only with bcmwlwifi.inf (Class
 *      Net); under bcmwlsdio.inf (Class System) 3 runs as 2. Read when the
 *      device is added, so a change needs a restart of the device.
 */
#define BWL_STAGE_OPEN      0
#define BWL_STAGE_IDENTIFY  1
#define BWL_STAGE_FIRMWARE  2
#define BWL_STAGE_NETWORK   3

#define BWL_DEFAULT_FW_DIR  L"\\SystemRoot\\System32\\drivers\\brcm"
#define BWL_FW_MAX_BYTES    (1024u * 1024u)
#define BWL_NVRAM_MAX_BYTES (16u * 1024u)
#define BWL_CLM_MAX_BYTES   (64u * 1024u)

typedef struct _BWL_DEVICE_CONTEXT {
    WDFDEVICE Device;
    /* WDI miniport only (else NULL / empty): the device objects NDIS gave,
     * and the absolute path of Device Parameters (BwlOpenDeviceKey) */
    PDEVICE_OBJECT Pdo, NextDevice;
    UNICODE_STRING DevKeyPath;
    WDFWORKITEM BringUp;
    PUCHAR Bounce;              /* BWL_BOUNCE_MIN bytes, non-paged, from BwlBufAlloc */

    SDBUS_INTERFACE_STANDARD Sd;
    BOOLEAN SdOpen;
    UCHAR Function;             /* SDP_FUNCTION_NUMBER of this PDO, 0xFF until known */
    volatile LONG Gone;         /* surprise-removed: no card access from here on */
    volatile LONG Stopping;

    ULONG Stage;
    ULONG MaxBlocks;
    ULONG F2BlockMode;
    ULONG Verify;

    /* Counters (CMD52/CMD53 through sdbus) */
    ULONG Cmd52;
    ULONG Cmd53;
    ULONG Cmd52Errors;
    ULONG Cmd53Errors;
    NTSTATUS LastSdStatus;
    ULONG LastSdArg;
    ULONG LastR5Flags;
    ULONG Cmd53OutsideBounce;   /* a CMD53 buffer not inside the bounce buffer: refused */
    ULONG GuardErrors;          /* pool.c: buffers found written past their end */

    LONG StepSeq;

    /*
     * The one thread whose breadcrumbs are flushed to disk: the bring-up
     * work item (stage 0 to 2). Every other caller runs inside a PnP or
     * power callback, where the PnP worker holds the device tree lock, and
     * a hive flush there waited on its log write for minutes on the CM5-IO
     * (Windows 11 on NVMe, 2026-11-30). Those values reach the disk with
     * the registry's own lazy flush.
     */
    PKTHREAD FlushThread;

    /* Stage 3: decided in DeviceAdd (Class Net, function 1, Stage 3) */
    BOOLEAN WifiMode;
    BOOLEAN FwReady;                /* firmware up and BwlWlanInit done */
    UCHAR AddFunction;              /* the function number DeviceAdd found, 0xFF if none */
    CHAR FwVer[64];                 /* the running firmware's version number */

    /* the worker thread (stage 3): WDI requests, the poller, TX */
    PKTHREAD Worker;
    volatile LONG WorkerStop;
    KEVENT WakeEvent;
    ULONG PollMs, IdlePollMs;

    /* the network adapter (netadapter.c), or the WDI data path (wdital.c) */
#ifndef BWL_WDI
    NETADAPTER Adapter;
    NETPACKETQUEUE TxQueue, RxQueue;
#else
    struct _BWL_TAL *Tal;
#endif
    KSPIN_LOCK DataLock;            /* the queues and both FIFOs */
    BOOLEAN TxNotify, RxNotify;
    BOOLEAN RxHold;                 /* received frames wait until the association is indicated */
    bwl_frameq *TxQ, *RxQ;
    UCHAR TxGather[1700];           /* one packet's fragments (the TX queue serialises) */
    UCHAR TxEth[1700];              /* the gathered 802.11 frame as Ethernet */
    ULONG TxFrames, TxDrops, TxErrors, RxFrames, RxDrops;
    UCHAR TxEapolHdr[34];           /* diagnostics: Windows' last EAPOL frame, its 802.11 header and LLC */
    ULONG TxEapolHdrLen, TxEapolLen;

    struct _BWL_WIFI *Wifi;         /* wificx.cpp, from DeviceAdd on (stage 3 only) */

    bwl_dev Bwl;
} BWL_DEVICE_CONTEXT, *PBWL_DEVICE_CONTEXT;

WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(BWL_DEVICE_CONTEXT, BwlGetContext)

#ifndef BWL_WDI
typedef struct _BWL_ADAPTER_CONTEXT {
    PBWL_DEVICE_CONTEXT Device;
} BWL_ADAPTER_CONTEXT, *PBWL_ADAPTER_CONTEXT;

WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(BWL_ADAPTER_CONTEXT, BwlAdapterGetContext)
#endif

/* sdbus.c */
extern const bwl_bus_ops BwlSdOps;
NTSTATUS BwlSdOpen(_In_ PBWL_DEVICE_CONTEXT Ctx);
VOID BwlSdClose(_In_ PBWL_DEVICE_CONTEXT Ctx);
NTSTATUS BwlSdGetProperty(_In_ PBWL_DEVICE_CONTEXT Ctx, _In_ SDBUS_PROPERTY Property,
                          _Out_writes_bytes_(Length) PVOID Buffer, _In_ ULONG Length);
NTSTATUS BwlSdSetProperty(_In_ PBWL_DEVICE_CONTEXT Ctx, _In_ SDBUS_PROPERTY Property,
                          _In_reads_bytes_(Length) PVOID Buffer, _In_ ULONG Length);

/* files.c */
NTSTATUS BwlLoadFile(_In_ PBWL_DEVICE_CONTEXT Ctx, _In_ PCWSTR Name, _In_ ULONG MaxBytes,
                     _Out_ PUCHAR *Data, _Out_ PULONG Length);

/* pool.c: guarded buffers, see there */
PVOID BwlBufAlloc(_In_ POOL_FLAGS Flags, _In_ SIZE_T Size, _In_ PCSTR Name);
ULONG BwlBufCheck(_In_ PVOID Buf);
BOOLEAN BwlBufVerify(_In_opt_ PBWL_DEVICE_CONTEXT Ctx, _In_ PVOID Buf, _In_ PCSTR Where);
VOID BwlBufFree(_In_opt_ PBWL_DEVICE_CONTEXT Ctx, _In_opt_ PVOID Buf, _In_ PCSTR Where);

/* bringup.c: records, breadcrumbs, the bring-up and the worker; PASSIVE_LEVEL */
NTSTATUS BwlOpenDeviceKey(_In_ PBWL_DEVICE_CONTEXT Ctx, _In_ ACCESS_MASK Access, _Out_ WDFKEY *Key);
/* Stage 0-2 as Stage says; TRUE when the firmware runs and answered. */
BOOLEAN BwlBringUp(_In_ PBWL_DEVICE_CONTEXT Ctx);
/* The bring-up, then the station's firmware set-up (stage 3). */
BOOLEAN BwlNetworkUp(_In_ PBWL_DEVICE_CONTEXT Ctx);
/* The worker thread runs BwlWifiRun (wdicore.cpp) until BwlStopWorker. */
NTSTATUS BwlStartWorker(_In_ PBWL_DEVICE_CONTEXT Ctx);
VOID BwlStopWorker(_In_ PBWL_DEVICE_CONTEXT Ctx);
/* The worker stopped, then the chip's CPU halted and F1/F2 off (unless surprise-removed). */
VOID BwlStopChip(_In_ PBWL_DEVICE_CONTEXT Ctx);
VOID BwlCrumb(_In_ PBWL_DEVICE_CONTEXT Ctx, _In_ PCSTR Step);
VOID BwlPutULong(_In_ PBWL_DEVICE_CONTEXT Ctx, _In_ PCWSTR Name, _In_ ULONG Value);
VOID BwlPutString(_In_ PBWL_DEVICE_CONTEXT Ctx, _In_ PCWSTR Name, _In_ PCSTR Value);
VOID BwlPutWString(_In_ PBWL_DEVICE_CONTEXT Ctx, _In_ PCWSTR Name, _In_ PCWSTR Value);
VOID BwlPutBinary(_In_ PBWL_DEVICE_CONTEXT Ctx, _In_ PCWSTR Name, _In_reads_bytes_(Len) const VOID *Value, _In_ ULONG Len);
/* The firmware console's buffer to FwConsole. */
VOID BwlRecordConsole(_In_ PBWL_DEVICE_CONTEXT Ctx);
ULONG BwlGetULong(_In_ PBWL_DEVICE_CONTEXT Ctx, _In_ PCWSTR Name, _In_ ULONG Default);
/* A REG_SZ setting as ASCII (other characters become '?'); 0 if absent. */
ULONG BwlGetAscii(_In_ PBWL_DEVICE_CONTEXT Ctx, _In_ PCWSTR Name, _Out_writes_(Cap) PCHAR Out, _In_ ULONG Cap);
VOID BwlPutCounters(_In_ PBWL_DEVICE_CONTEXT Ctx);
VOID BwlDelayMs(_In_ ULONG Ms);

/* netadapter.c (WiFiCx) or wdital.c (WDI): the data path */
#ifndef BWL_WDI
NTSTATUS BwlNetCreateAdapter(_In_ PBWL_DEVICE_CONTEXT Ctx, _Inout_ NETADAPTER_INIT *Init);
NTSTATUS BwlNetStart(_In_ PBWL_DEVICE_CONTEXT Ctx);
#endif
VOID BwlNetFree(_In_ PBWL_DEVICE_CONTEXT Ctx);
VOID BwlNetRxRelease(_In_ PBWL_DEVICE_CONTEXT Ctx);
/* The worker: send what the TX FIFO holds while the firmware takes it. TRUE if anything went out. */
BOOLEAN BwlNetTxPump(_In_ PBWL_DEVICE_CONTEXT Ctx);
/* Before a pairwise key: let what Windows queued (message 4) leave first. */
VOID BwlNetTxDrain(_In_ PBWL_DEVICE_CONTEXT Ctx, _In_ ULONG MaxMs);
VOID BwlNetFlush(_In_ PBWL_DEVICE_CONTEXT Ctx);
/* WDI only (no-ops under WiFiCx): the AP's peer on the data path, made
 * when the association succeeds and gone with it; the TAL's counters. */
VOID BwlNetPeerUp(_In_ PBWL_DEVICE_CONTEXT Ctx, _In_reads_(6) const UCHAR *Bssid);
VOID BwlNetPeerDown(_In_ PBWL_DEVICE_CONTEXT Ctx);
VOID BwlNetPutCounters(_In_ PBWL_DEVICE_CONTEXT Ctx);
extern const bwl_net_ops BwlNetOps;

/* wificx.cpp: the WiFiCx front end (stage 3) */
#ifndef BWL_WDI
NTSTATUS BwlWifiPreDeviceCreate(_Inout_ PWDFDEVICE_INIT DeviceInit);
NTSTATUS BwlWifiPostDeviceCreate(_In_ PBWL_DEVICE_CONTEXT Ctx);
NTSTATUS BwlWifiReportCapabilities(_In_ PBWL_DEVICE_CONTEXT Ctx);
#endif
/* wdicore.cpp: WDI messages, both front ends */
VOID BwlWifiRun(_In_ PBWL_DEVICE_CONTEXT Ctx);
VOID BwlWifiScanBss(_In_ void *Ctx, _In_ const bwl_bss *Bss, _In_reads_(Len) const u8 *Body, _In_ u32 Len);
VOID BwlWifiReleaseHardware(_In_ PBWL_DEVICE_CONTEXT Ctx);
/* Suspend (the worker has stopped): refuse and fail WDI requests; Restart: take them again. */
VOID BwlWifiPause(_In_ PBWL_DEVICE_CONTEXT Ctx);
VOID BwlWifiResume(_In_ PBWL_DEVICE_CONTEXT Ctx);
VOID BwlWifiCleanup(_In_ PBWL_DEVICE_CONTEXT Ctx);

EXTERN_C_END
