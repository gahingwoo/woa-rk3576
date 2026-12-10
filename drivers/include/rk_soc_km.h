/*
 * rk_soc_km.h - the kernel half of rk_soc.h: read a device's hardware IDs,
 * and say in the System event log why a device was refused
 *
 * Include after <ntddk.h> (or <wdm.h>). PASSIVE_LEVEL only.
 *
 * The refusal is written as IO_ERR_CONFIGURATION_ERROR ("Driver or device is
 * incorrectly configured for %1.") with the reason as its insertion string.
 * The drivers that use it register no message file of their own, so Event
 * Viewer prints the reason itself under "the following information was
 * included with the event". The same text goes to the debugger.
 *
 * Copyright (c) 2026 Ga Hing Woo <gahing@gahingwoo.com>
 * SPDX-License-Identifier: GPL-2.0-only
 */

#ifndef RK_SOC_KM_H
#define RK_SOC_KM_H

#include <ntiologc.h>
#include "rk_soc.h"

/* ACPI\RKCP6D40, *RKCP6D40 and the two terminators fit with room to spare. */
#define RK_SOC_HWID_CHARS   128

/*
 * The hardware IDs of the device whose stack DeviceObject is in, as a
 * REG_MULTI_SZ into Buffer; *Chars is the number of characters returned.
 * DeviceObject may be the PDO or any device object above it: the PDO is
 * found by following AttachedTo down the stack (as dwcmshc has always found
 * its PDO), which at start time is stable. A KMDF driver passes
 * WdfDeviceWdmGetPhysicalDevice.
 */
_IRQL_requires_(PASSIVE_LEVEL)
static __inline NTSTATUS
RkSocQueryHardwareIds(
    _In_ PDEVICE_OBJECT DeviceObject,
    _Out_writes_(RK_SOC_HWID_CHARS) WCHAR *Buffer,
    _Out_ ULONG *Chars
    )
{
    PDEVICE_OBJECT pdo = DeviceObject;
    ULONG bytes = 0;
    ULONG depth;
    NTSTATUS status;

    *Chars = 0;
    RtlZeroMemory(Buffer, RK_SOC_HWID_CHARS * sizeof(WCHAR));
    if (pdo == NULL) {
        return STATUS_INVALID_PARAMETER;
    }

    for (depth = 0; depth < 16; depth++) {
        if (pdo->DeviceObjectExtension == NULL ||
            pdo->DeviceObjectExtension->AttachedTo == NULL) {
            break;
        }
        pdo = pdo->DeviceObjectExtension->AttachedTo;
    }

    status = IoGetDeviceProperty(pdo, DevicePropertyHardwareID,
                                 (RK_SOC_HWID_CHARS - 2) * sizeof(WCHAR), Buffer, &bytes);
    if (NT_SUCCESS(status)) {
        *Chars = bytes / sizeof(WCHAR);
    }
    return status;
}

/*
 * One System event log entry from IoObject (a device or driver object):
 * IO_ERR_CONFIGURATION_ERROR, FinalStatus Status, Text as the insertion
 * string (cut to what an entry can carry), and the same text to the
 * debugger.
 */
_IRQL_requires_(PASSIVE_LEVEL)
static __inline VOID
RkSocLogRefusal(
    _In_opt_ PVOID IoObject,
    _In_ NTSTATUS Status,
    _In_z_ PCWSTR Text
    )
{
    PIO_ERROR_LOG_PACKET packet;
    SIZE_T chars = 0;
    SIZE_T limit = ERROR_LOG_MAXIMUM_SIZE;
    SIZE_T room;
    SIZE_T size;

    while (Text[chars] != L'\0') {
        chars++;
    }
    DbgPrintEx(DPFLTR_IHVDRIVER_ID, DPFLTR_ERROR_LEVEL, "%ws\n", Text);

    if (IoObject == NULL) {
        return;
    }
    /* IoAllocateErrorLogEntry takes the size as a UCHAR. */
    if (limit > 255) {
        limit = 255;
    }
    room = (limit - sizeof(IO_ERROR_LOG_PACKET)) / sizeof(WCHAR);
    if (room < 2) {
        return;
    }
    if (chars > room - 1) {
        chars = room - 1;
    }
    size = sizeof(IO_ERROR_LOG_PACKET) + (chars + 1) * sizeof(WCHAR);

    packet = (PIO_ERROR_LOG_PACKET)IoAllocateErrorLogEntry(IoObject, (UCHAR)size);
    if (packet == NULL) {
        return;
    }
    RtlZeroMemory(packet, size);
    packet->ErrorCode = IO_ERR_CONFIGURATION_ERROR;
    packet->FinalStatus = Status;
    packet->NumberOfStrings = 1;
    packet->StringOffset = (USHORT)sizeof(IO_ERROR_LOG_PACKET);
    RtlCopyMemory((PUCHAR)packet + sizeof(IO_ERROR_LOG_PACKET), Text, chars * sizeof(WCHAR));
    IoWriteErrorLogEntry(packet);
}

#endif /* RK_SOC_KM_H */
