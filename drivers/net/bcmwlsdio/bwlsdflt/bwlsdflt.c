/*
 * bwlsdflt.c - a WDM lower filter between the Wi-Fi FDO (bcmwlsdio's KMDF
 * FDO on Windows 11, NDIS's FDO for bcmwlwdi on Windows 10) and the SDIO
 * function PDO that sdport.sys creates. It passes everything down except
 * IRP_MN_QUERY_INTERFACE for two GUIDs, GUID_REENUMERATE_SELF_INTERFACE_STANDARD
 * and GUID_DEVICE_RESET_INTERFACE_STANDARD, which it completes untouched
 * (STATUS_NOT_SUPPORTED, as the IRP arrives).
 *
 * Why: sdport hands out both interfaces from the function PDO
 * (SdhostPdoGetReenumerationInterface, SdhostPdoGetDeviceResetInterface)
 * with a 0x18-byte pool block as the context, and both dereference
 * routines (SdhostReenumerationInterfaceDereference,
 * SdhostDeviceResetInterfaceDereference) free Context - 0x18 instead of
 * Context, whenever the 32-bit word at Context - 8 (inside the pool
 * header) happens to be 0. The address is never 16-byte aligned, so
 * ExFreePoolWithTag stops the system with BAD_POOL_CALLER 0xC2, P2 =
 * Context - 0x18; P1 depends on what the pool header in front of it looks
 * like (0x99 seen on 22621, 0xD on 19041). Same code in sdport 19041 and
 * 22621.
 *
 * - KMDF queries the reenumeration interface from the device below every
 *   FDO when the device starts (FxPkgFdo::QueryForReenumerationInterface)
 *   and dereferences it at IRP_MN_REMOVE_DEVICE
 *   (FxPkgFdo::ReleaseReenumerationInterface). It only uses it for
 *   WdfDeviceSetFailed(WdfDeviceFailedAttemptRestart).
 * - NDIS queries the device reset interface when it initializes a
 *   miniport (ndisMInitializeAdapter -> ndisQueryReenumerateSelfInterface,
 *   sent to the next lower device) and dereferences it at removal
 *   (ndisPnPIrpRemoveDevice -> ndisMDeleteMiniportBlockOnRemove). It only
 *   uses it to reset a failed adapter. Seen on Windows 10 19045 with
 *   bcmwlwdi: 0xC2/0xD about 100 ms after a failed open, 1 boot in 3.
 *
 * The filter must not be KMDF itself: a KMDF filter is an FxPkgFdo too
 * and would make the same query.
 *
 * Copyright (c) 2026 Ga Hing Woo <gahing@gahingwoo.com>
 * SPDX-License-Identifier: GPL-2.0-only
 */

#include <ntddk.h>
#include <initguid.h>
#include <wdmguid.h>

#define FLT_TAG 'tFwB'

#define FLT_LOG(fmt, ...) \
    DbgPrintEx(DPFLTR_IHVDRIVER_ID, DPFLTR_ERROR_LEVEL, "bwlsdflt: " fmt "\n", __VA_ARGS__)

typedef struct _FLT_EXT {
    PDEVICE_OBJECT Self;
    PDEVICE_OBJECT Lower;
    IO_REMOVE_LOCK RemoveLock;
    volatile LONG Refused;
} FLT_EXT, *PFLT_EXT;

DRIVER_INITIALIZE DriverEntry;
static DRIVER_ADD_DEVICE FltAddDevice;
static DRIVER_UNLOAD FltUnload;
_Dispatch_type_(IRP_MJ_PNP) static DRIVER_DISPATCH FltPnp;
static DRIVER_DISPATCH FltPass;

static NTSTATUS
FltPass(_In_ PDEVICE_OBJECT Device, _Inout_ PIRP Irp)
{
    PFLT_EXT x = (PFLT_EXT)Device->DeviceExtension;
    NTSTATUS status;

    status = IoAcquireRemoveLock(&x->RemoveLock, Irp);
    if (!NT_SUCCESS(status)) {
        Irp->IoStatus.Status = status;
        Irp->IoStatus.Information = 0;
        IoCompleteRequest(Irp, IO_NO_INCREMENT);
        return status;
    }
    IoSkipCurrentIrpStackLocation(Irp);
    status = IoCallDriver(x->Lower, Irp);
    IoReleaseRemoveLock(&x->RemoveLock, Irp);
    return status;
}

static NTSTATUS
FltPnp(_In_ PDEVICE_OBJECT Device, _Inout_ PIRP Irp)
{
    PFLT_EXT x = (PFLT_EXT)Device->DeviceExtension;
    PIO_STACK_LOCATION sp = IoGetCurrentIrpStackLocation(Irp);
    NTSTATUS status;

    status = IoAcquireRemoveLock(&x->RemoveLock, Irp);
    if (!NT_SUCCESS(status)) {
        Irp->IoStatus.Status = status;
        IoCompleteRequest(Irp, IO_NO_INCREMENT);
        return status;
    }

    if (sp->MinorFunction == IRP_MN_QUERY_INTERFACE && sp->Parameters.QueryInterface.InterfaceType != NULL &&
        (IsEqualGUID(sp->Parameters.QueryInterface.InterfaceType, &GUID_REENUMERATE_SELF_INTERFACE_STANDARD) ||
         IsEqualGUID(sp->Parameters.QueryInterface.InterfaceType, &GUID_DEVICE_RESET_INTERFACE_STANDARD))) {
        /* Not supported, as far as anyone above is concerned: do not touch the IRP's status. */
        status = Irp->IoStatus.Status;
        FLT_LOG("refused %s (%ld so far), status 0x%08X",
                IsEqualGUID(sp->Parameters.QueryInterface.InterfaceType, &GUID_DEVICE_RESET_INTERFACE_STANDARD)
                    ? "GUID_DEVICE_RESET_INTERFACE_STANDARD" : "GUID_REENUMERATE_SELF_INTERFACE_STANDARD",
                InterlockedIncrement(&x->Refused), status);
        IoCompleteRequest(Irp, IO_NO_INCREMENT);
        IoReleaseRemoveLock(&x->RemoveLock, Irp);
        return status;
    }

    if (sp->MinorFunction == IRP_MN_START_DEVICE) {
        /* sdport's answer, for the debugger: a start that fails here fails
         * before NDIS or the miniport see the device */
        (VOID)IoForwardIrpSynchronously(x->Lower, Irp);
        status = Irp->IoStatus.Status;
        FLT_LOG("start: sdport says 0x%08X", status);
        if (status == STATUS_IO_TIMEOUT) {
            /* A Broadcom chip the driver halted before (disable, driver
             * update) may sleep through sdport's first commands; they wake
             * it, and a second start works (CM5-IO, Windows 10). Once. */
            Irp->IoStatus.Status = STATUS_SUCCESS;
            (VOID)IoForwardIrpSynchronously(x->Lower, Irp);
            status = Irp->IoStatus.Status;
            FLT_LOG("start: sdport says 0x%08X the second time", status);
        }
        IoCompleteRequest(Irp, IO_NO_INCREMENT);
        IoReleaseRemoveLock(&x->RemoveLock, Irp);
        return status;
    }

    if (sp->MinorFunction == IRP_MN_REMOVE_DEVICE) {
        IoSkipCurrentIrpStackLocation(Irp);
        status = IoCallDriver(x->Lower, Irp);
        IoReleaseRemoveLockAndWait(&x->RemoveLock, Irp);
        IoDetachDevice(x->Lower);
        IoDeleteDevice(Device);
        return status;
    }

    IoSkipCurrentIrpStackLocation(Irp);
    status = IoCallDriver(x->Lower, Irp);
    IoReleaseRemoveLock(&x->RemoveLock, Irp);
    return status;
}

static NTSTATUS
FltAddDevice(_In_ PDRIVER_OBJECT Driver, _In_ PDEVICE_OBJECT Pdo)
{
    PDEVICE_OBJECT dev;
    PFLT_EXT x;
    NTSTATUS status;

    status = IoCreateDevice(Driver, sizeof(FLT_EXT), NULL, FILE_DEVICE_UNKNOWN,
                            FILE_DEVICE_SECURE_OPEN, FALSE, &dev);
    if (!NT_SUCCESS(status)) {
        return status;
    }
    x = (PFLT_EXT)dev->DeviceExtension;
    RtlZeroMemory(x, sizeof(*x));
    x->Self = dev;
    IoInitializeRemoveLock(&x->RemoveLock, FLT_TAG, 0, 0);
    x->Lower = IoAttachDeviceToDeviceStack(dev, Pdo);
    if (x->Lower == NULL) {
        IoDeleteDevice(dev);
        return STATUS_NO_SUCH_DEVICE;
    }
    dev->DeviceType = x->Lower->DeviceType;
    dev->Characteristics = x->Lower->Characteristics;
    dev->Flags |= x->Lower->Flags & (DO_BUFFERED_IO | DO_DIRECT_IO | DO_POWER_PAGABLE | DO_POWER_INRUSH);
    dev->Flags &= ~DO_DEVICE_INITIALIZING;
    FLT_LOG("attached above %p", Pdo);
    return STATUS_SUCCESS;
}

static VOID
FltUnload(_In_ PDRIVER_OBJECT Driver)
{
    UNREFERENCED_PARAMETER(Driver);
}

NTSTATUS
DriverEntry(_In_ PDRIVER_OBJECT Driver, _In_ PUNICODE_STRING RegistryPath)
{
    ULONG i;

    UNREFERENCED_PARAMETER(RegistryPath);
    for (i = 0; i <= IRP_MJ_MAXIMUM_FUNCTION; i++) {
#pragma warning(suppress: 28168 28169)  /* one pass-through for every major function */
        Driver->MajorFunction[i] = FltPass;
    }
    Driver->MajorFunction[IRP_MJ_PNP] = FltPnp;
    Driver->DriverExtension->AddDevice = FltAddDevice;
    Driver->DriverUnload = FltUnload;
    return STATUS_SUCCESS;
}
