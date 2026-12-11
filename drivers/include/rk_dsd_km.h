/*
 * rk_dsd_km.h - read device properties from a device's ACPI _DSD
 *
 * The firmware writes Linux-style device properties into _DSD under the
 * device properties UUID daffd814-6eba-4d8c-8a91-bc9bbf4aa301 (the same
 * names the device tree uses). This reads _DSD once and looks names up in
 * it. Integers and boolean properties only: a boolean property is true when
 * it is present with a non-zero integer value (the ASL writes 1).
 *
 * Include after <ntddk.h>, <wdf.h> and <acpiioct.h>. PASSIVE_LEVEL only.
 *
 * Copyright (c) 2026 Ga Hing Woo <gahing@gahingwoo.com>
 * SPDX-License-Identifier: GPL-2.0-only
 */

#ifndef RK_DSD_KM_H
#define RK_DSD_KM_H

#define RK_DSD_MAX_BYTES    4096
#define RK_DSD_POOL_TAG     'DSDR'

typedef struct _RK_DSD {
    WDFMEMORY                   Memory;
    PACPI_EVAL_OUTPUT_BUFFER    Out;
    size_t                      Size;
} RK_DSD;

static const GUID RkDsdPropertiesUuid =
    { 0xdaffd814, 0x6eba, 0x4d8c, { 0x8a, 0x91, 0xbc, 0x9b, 0xbf, 0x4a, 0xa3, 0x01 } };

/* Evaluate _DSD. On success the caller calls RkDsdFree. */
_IRQL_requires_(PASSIVE_LEVEL)
static __inline NTSTATUS
RkDsdRead(
    _In_ WDFDEVICE Device,
    _Out_ RK_DSD *Dsd
    )
{
    ACPI_EVAL_INPUT_BUFFER_EX input;
    ACPI_EVAL_OUTPUT_BUFFER sizeOnly;
    WDF_MEMORY_DESCRIPTOR inDesc, sizeDesc, outDesc;
    WDF_OBJECT_ATTRIBUTES attr;
    size_t outSize;
    NTSTATUS status;

    RtlZeroMemory(Dsd, sizeof(*Dsd));
    RtlZeroMemory(&input, sizeof(input));
    input.Signature = ACPI_EVAL_INPUT_BUFFER_SIGNATURE_EX;
    input.MethodName[0] = '_';
    input.MethodName[1] = 'D';
    input.MethodName[2] = 'S';
    input.MethodName[3] = 'D';

    RtlZeroMemory(&sizeOnly, sizeof(sizeOnly));
    WDF_MEMORY_DESCRIPTOR_INIT_BUFFER(&inDesc, &input, (ULONG)sizeof(input));
    WDF_MEMORY_DESCRIPTOR_INIT_BUFFER(&sizeDesc, &sizeOnly, (ULONG)sizeof(sizeOnly));
    status = WdfIoTargetSendInternalIoctlSynchronously(WdfDeviceGetIoTarget(Device), NULL,
                                                       IOCTL_ACPI_EVAL_METHOD_EX,
                                                       &inDesc, &sizeDesc, NULL, NULL);
    if (status != STATUS_BUFFER_OVERFLOW) {
        return NT_SUCCESS(status) ? STATUS_NOT_FOUND : status;
    }
    if (sizeOnly.Length > RK_DSD_MAX_BYTES) {
        return STATUS_ACPI_INVALID_DATA;
    }
    outSize = FIELD_OFFSET(ACPI_EVAL_OUTPUT_BUFFER, Argument) + sizeOnly.Length;
    if (outSize < sizeof(ACPI_EVAL_OUTPUT_BUFFER)) {
        outSize = sizeof(ACPI_EVAL_OUTPUT_BUFFER);
    }

    WDF_OBJECT_ATTRIBUTES_INIT(&attr);
    attr.ParentObject = Device;
    status = WdfMemoryCreate(&attr, NonPagedPoolNx, RK_DSD_POOL_TAG, outSize,
                             &Dsd->Memory, (PVOID *)&Dsd->Out);
    if (!NT_SUCCESS(status)) {
        return status;
    }
    RtlZeroMemory(Dsd->Out, outSize);
    Dsd->Size = outSize;
    WDF_MEMORY_DESCRIPTOR_INIT_HANDLE(&outDesc, Dsd->Memory, NULL);
    status = WdfIoTargetSendInternalIoctlSynchronously(WdfDeviceGetIoTarget(Device), NULL,
                                                       IOCTL_ACPI_EVAL_METHOD_EX,
                                                       &inDesc, &outDesc, NULL, NULL);
    if (NT_SUCCESS(status) &&
        (Dsd->Out->Signature != ACPI_EVAL_OUTPUT_BUFFER_SIGNATURE || (Dsd->Out->Count % 2) != 0)) {
        status = STATUS_ACPI_INVALID_DATA;
    }
    if (!NT_SUCCESS(status)) {
        WdfObjectDelete(Dsd->Memory);
        RtlZeroMemory(Dsd, sizeof(*Dsd));
    }
    return status;
}

static __inline VOID
RkDsdFree(
    _Inout_ RK_DSD *Dsd
    )
{
    if (Dsd->Memory != NULL) {
        WdfObjectDelete(Dsd->Memory);
    }
    RtlZeroMemory(Dsd, sizeof(*Dsd));
}

/* The value of property Name, or NULL. */
static __inline PACPI_METHOD_ARGUMENT
RkDsdFind(
    _In_ const RK_DSD *Dsd,
    _In_z_ PCSTR Name
    )
{
    PACPI_METHOD_ARGUMENT arg;
    PUCHAR end;
    size_t len = strlen(Name);
    ULONG i;

    if (Dsd->Out == NULL) {
        return NULL;
    }
    end = (PUCHAR)Dsd->Out + Dsd->Size;
    arg = &Dsd->Out->Argument[0];
    for (i = 0; i + 1 < Dsd->Out->Count; i += 2) {
        PACPI_METHOD_ARGUMENT uuidArg = arg;
        PACPI_METHOD_ARGUMENT pkgArg;
        PACPI_METHOD_ARGUMENT prop;
        PUCHAR pkgEnd;

        if ((PUCHAR)uuidArg + FIELD_OFFSET(ACPI_METHOD_ARGUMENT, Data) > end ||
            (PUCHAR)ACPI_METHOD_NEXT_ARGUMENT(uuidArg) > end) {
            break;
        }
        pkgArg = ACPI_METHOD_NEXT_ARGUMENT(uuidArg);
        if ((PUCHAR)pkgArg + FIELD_OFFSET(ACPI_METHOD_ARGUMENT, Data) > end ||
            (PUCHAR)ACPI_METHOD_NEXT_ARGUMENT(pkgArg) > end) {
            break;
        }
        arg = ACPI_METHOD_NEXT_ARGUMENT(pkgArg);
        if (uuidArg->Type != ACPI_METHOD_ARGUMENT_BUFFER ||
            uuidArg->DataLength != sizeof(GUID) ||
            pkgArg->Type != ACPI_METHOD_ARGUMENT_PACKAGE ||
            RtlCompareMemory(uuidArg->Data, &RkDsdPropertiesUuid, sizeof(GUID)) != sizeof(GUID)) {
            continue;
        }

        pkgEnd = pkgArg->Data + pkgArg->DataLength;
        for (prop = (PACPI_METHOD_ARGUMENT)pkgArg->Data;
             (PUCHAR)prop + FIELD_OFFSET(ACPI_METHOD_ARGUMENT, Data) <= pkgEnd &&
             (PUCHAR)ACPI_METHOD_NEXT_ARGUMENT(prop) <= pkgEnd;
             prop = ACPI_METHOD_NEXT_ARGUMENT(prop)) {
            PACPI_METHOD_ARGUMENT name, value;
            PUCHAR propEnd = prop->Data + prop->DataLength;

            if (prop->Type != ACPI_METHOD_ARGUMENT_PACKAGE) {
                continue;
            }
            name = (PACPI_METHOD_ARGUMENT)prop->Data;
            if ((PUCHAR)name + FIELD_OFFSET(ACPI_METHOD_ARGUMENT, Data) > propEnd ||
                (PUCHAR)ACPI_METHOD_NEXT_ARGUMENT(name) > propEnd) {
                continue;
            }
            value = ACPI_METHOD_NEXT_ARGUMENT(name);
            if ((PUCHAR)value + FIELD_OFFSET(ACPI_METHOD_ARGUMENT, Data) > propEnd ||
                (PUCHAR)ACPI_METHOD_NEXT_ARGUMENT(value) > propEnd) {
                continue;
            }
            if (name->Type == ACPI_METHOD_ARGUMENT_STRING &&
                name->DataLength == len + 1 &&
                RtlCompareMemory(name->Data, Name, len) == len) {
                return value;
            }
        }
    }
    return NULL;
}

/* An integer property. Returns FALSE (and leaves *Value) if absent. */
static __inline BOOLEAN
RkDsdGetU32(
    _In_ const RK_DSD *Dsd,
    _In_z_ PCSTR Name,
    _Inout_ ULONG *Value
    )
{
    PACPI_METHOD_ARGUMENT v = RkDsdFind(Dsd, Name);
    ULONG64 q = 0;

    if (v == NULL || v->Type != ACPI_METHOD_ARGUMENT_INTEGER) {
        return FALSE;
    }
    RtlCopyMemory(&q, v->Data, min(v->DataLength, sizeof(q)));
    *Value = (ULONG)q;
    return TRUE;
}

/* A boolean property: present with a non-zero integer. */
static __inline BOOLEAN
RkDsdGetBool(
    _In_ const RK_DSD *Dsd,
    _In_z_ PCSTR Name
    )
{
    ULONG v = 0;

    return RkDsdGetU32(Dsd, Name, &v) && v != 0;
}

#endif /* RK_DSD_KM_H */
