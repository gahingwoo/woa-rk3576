/*
 * driver.c - Guestgood GP7101 I2C-to-PWM backlight (ACPI\RKCP7101)
 *
 * The LCKFB 3.1 inch screen of the TaishanPi 1M sets its backlight through
 * a GP7101 at I2C 0x58, with an enable GPIO. The protocol and the meaning of
 * the properties follow the mainline gp7101_bl driver: brightness 0 (off)
 * to max-brightness (254), written as an 8-bit duty, or as a 16-bit duty
 * when max-brightness is above 255; with guestgood,pwm-inverted (or the
 * Armbian name lckfb,pwm-inverted) the duty written is full scale minus the
 * brightness, as this screen needs (a larger duty is darker, full duty is
 * off). The REG_DWORD PwmInverted in Device Parameters overrides _DSD; the
 * INF sets it to 1, since the TaishanPi 1M DSDT does not carry the property.
 *
 * How Windows reaches it. On this board Windows runs on BasicDisplay, which
 * has no brightness control of its own, so the Settings slider has nothing
 * to drive. This driver registers the legacy brightness device interface
 * (GUID_DEVINTERFACE_BRIGHTNESS: IOCTL_VIDEO_QUERY_SUPPORTED_BRIGHTNESS,
 * _QUERY_DISPLAY_BRIGHTNESS, _SET_DISPLAY_BRIGHTNESS, levels in percent) and
 * names the device \\.\GP7101Backlight, so a tool (tools/gp7101) can set it.
 * The level set last is kept in Device Parameters (Brightness, percent) and
 * applied at every start; with none kept, the driver leaves the brightness
 * the firmware set.
 *
 * Copyright (c) 2026 Ga Hing Woo <gahing@gahingwoo.com>
 * SPDX-License-Identifier: GPL-2.0-only
 */

#include "gp7101.h"

DRIVER_INITIALIZE DriverEntry;
EVT_WDF_DRIVER_DEVICE_ADD GpEvtDeviceAdd;
EVT_WDF_DEVICE_PREPARE_HARDWARE GpEvtPrepareHardware;
EVT_WDF_DEVICE_RELEASE_HARDWARE GpEvtReleaseHardware;
EVT_WDF_DEVICE_D0_ENTRY GpEvtD0Entry;
EVT_WDF_IO_QUEUE_IO_DEVICE_CONTROL GpEvtIoDeviceControl;

/* GUID_DEVINTERFACE_BRIGHTNESS (ntddvdeo.h), kept here so that this file
 * does not need INITGUID for the WDK's copy. */
static const GUID GpBrightnessInterface =
    { 0xFDE5BBA4, 0xB3F9, 0x46FB, { 0xBD, 0xAA, 0x07, 0x28, 0xCE, 0x31, 0x00, 0xB4 } };

static
NTSTATUS
GpWrite(
    _In_ PGP_DEVICE_CONTEXT Ctx,
    _In_reads_bytes_(Length) PVOID Buffer,
    _In_ ULONG Length
    )
{
    WDF_MEMORY_DESCRIPTOR mem;
    WDF_REQUEST_SEND_OPTIONS opts;
    ULONG_PTR bytes = 0;
    NTSTATUS status;

    WDF_MEMORY_DESCRIPTOR_INIT_BUFFER(&mem, Buffer, Length);
    WDF_REQUEST_SEND_OPTIONS_INIT(&opts, WDF_REQUEST_SEND_OPTION_TIMEOUT);
    WDF_REQUEST_SEND_OPTIONS_SET_TIMEOUT(&opts, WDF_REL_TIMEOUT_IN_MS(GP_I2C_TIMEOUT_MS));
    status = WdfIoTargetSendWriteSynchronously(Ctx->SpbTarget, NULL, &mem, NULL, &opts, &bytes);
    if (NT_SUCCESS(status) && bytes != Length) {
        status = STATUS_DEVICE_PROTOCOL_ERROR;
    }
    return status;
}

static
VOID
GpSetEnable(
    _In_ PGP_DEVICE_CONTEXT Ctx,
    _In_ BOOLEAN On
    )
{
    WDF_MEMORY_DESCRIPTOR in, out;
    UCHAR v = On ? 1 : 0;
    NTSTATUS status;

    if (Ctx->EnableTarget == NULL) {
        return;
    }
    WDF_MEMORY_DESCRIPTOR_INIT_BUFFER(&in, &v, sizeof(v));
    WDF_MEMORY_DESCRIPTOR_INIT_BUFFER(&out, &v, sizeof(v));
    status = WdfIoTargetSendIoctlSynchronously(Ctx->EnableTarget, NULL, IOCTL_GPIO_WRITE_PINS,
                                               &in, &out, NULL, NULL);
    if (!NT_SUCCESS(status)) {
        GP_LOG("enable GPIO write failed 0x%08X", status);
    }
}

/*
 * Percent (0..100) to the chip. As gp7101_bl_update_status: the enable line
 * goes low for 0 even if the write fails, and high only after a good write.
 */
static
NTSTATUS
GpApply(
    _In_ PGP_DEVICE_CONTEXT Ctx,
    _In_ ULONG Percent
    )
{
    ULONG level, full, duty;
    UCHAR buf[3];
    NTSTATUS status;

    if (Percent > 100) {
        Percent = 100;
    }
    level = (Percent * Ctx->Max + 50) / 100;
    if (Percent != 0 && level == 0) {
        level = 1;
    }
    full = Ctx->Wide ? 0xFFFF : 0xFF;
    duty = Ctx->Inverted ? full - level : level;

    if (Ctx->Wide) {
        buf[0] = GP_CMD_PWM16;
        buf[1] = (UCHAR)(duty & 0xFF);
        buf[2] = (UCHAR)(duty >> 8);
        status = GpWrite(Ctx, buf, 3);
    } else {
        buf[0] = GP_CMD_PWM8;
        buf[1] = (UCHAR)duty;
        status = GpWrite(Ctx, buf, 2);
    }

    if (level == 0) {
        GpSetEnable(Ctx, FALSE);
    }
    if (!NT_SUCCESS(status)) {
        GP_LOG("duty write failed 0x%08X", status);
        return status;
    }
    if (level != 0) {
        GpSetEnable(Ctx, TRUE);
    }
    Ctx->Percent = Percent;
    GP_LOG("%u%%: brightness %u of %u, duty 0x%X", Percent, level, Ctx->Max, duty);
    return STATUS_SUCCESS;
}

static
VOID
GpSaveLevel(
    _In_ PGP_DEVICE_CONTEXT Ctx
    )
{
    WDFKEY key;
    DECLARE_CONST_UNICODE_STRING(name, L"Brightness");

    if (NT_SUCCESS(WdfDeviceOpenRegistryKey(Ctx->Device, PLUGPLAY_REGKEY_DEVICE,
                                            KEY_SET_VALUE, WDF_NO_OBJECT_ATTRIBUTES, &key))) {
        (void)WdfRegistryAssignULong(key, &name, Ctx->Percent);
        WdfRegistryClose(key);
    }
}

static
VOID
GpReadConfig(
    _In_ PGP_DEVICE_CONTEXT Ctx
    )
{
    RK_DSD dsd;
    WDFKEY key;
    ULONG def = GP_DEFAULT_BRIGHTNESS;
    ULONG v;
    NTSTATUS status;

    Ctx->Max = GP_DEFAULT_MAX;
    Ctx->Inverted = FALSE;
    status = RkDsdRead(Ctx->Device, &dsd);
    if (NT_SUCCESS(status)) {
        (void)RkDsdGetU32(&dsd, "max-brightness", &Ctx->Max);
        (void)RkDsdGetU32(&dsd, "default-brightness", &def);
        Ctx->Inverted = RkDsdGetBool(&dsd, "guestgood,pwm-inverted") ||
                        RkDsdGetBool(&dsd, "lckfb,pwm-inverted");
        RkDsdFree(&dsd);
    } else {
        GP_LOG("no usable _DSD (0x%08X): 8-bit, 0..254", status);
    }
    if (Ctx->Max == 0 || Ctx->Max > 0xFFFE) {
        Ctx->Max = GP_DEFAULT_MAX;
    }
    Ctx->Wide = Ctx->Max > 0xFF;
    if (!Ctx->Wide && Ctx->Max > 0xFE) {
        Ctx->Max = 0xFE;        /* full duty is off on an inverted module */
    }
    if (def > Ctx->Max) {
        def = Ctx->Max;
    }
    Ctx->Percent = (def * 100 + Ctx->Max / 2) / Ctx->Max;
    Ctx->UserSet = FALSE;

    if (NT_SUCCESS(WdfDeviceOpenRegistryKey(Ctx->Device, PLUGPLAY_REGKEY_DEVICE,
                                            KEY_READ, WDF_NO_OBJECT_ATTRIBUTES, &key))) {
        DECLARE_CONST_UNICODE_STRING(inv, L"PwmInverted");
        DECLARE_CONST_UNICODE_STRING(bri, L"Brightness");

        if (NT_SUCCESS(WdfRegistryQueryULong(key, &inv, &v))) {
            Ctx->Inverted = v != 0;
        }
        if (NT_SUCCESS(WdfRegistryQueryULong(key, &bri, &v)) && v <= 100) {
            Ctx->Percent = v;
            Ctx->UserSet = TRUE;
        }
        WdfRegistryClose(key);
    }

    GP_LOG("%u-bit, max %u, %s, %u%%%s", Ctx->Wide ? 16 : 8, Ctx->Max,
           Ctx->Inverted ? "inverted" : "not inverted", Ctx->Percent,
           Ctx->UserSet ? " (saved)" : " (firmware's, not written)");
}

static
NTSTATUS
GpOpen(
    _In_ PGP_DEVICE_CONTEXT Ctx,
    _In_ LARGE_INTEGER Id,
    _Out_ WDFIOTARGET *Target
    )
{
    DECLARE_UNICODE_STRING_SIZE(path, RESOURCE_HUB_PATH_SIZE);
    WDF_OBJECT_ATTRIBUTES attr;
    WDF_IO_TARGET_OPEN_PARAMS open;
    NTSTATUS status;

    *Target = NULL;
    status = RESOURCE_HUB_CREATE_PATH_FROM_ID(&path, Id.LowPart, Id.HighPart);
    if (!NT_SUCCESS(status)) {
        return status;
    }
    WDF_OBJECT_ATTRIBUTES_INIT(&attr);
    attr.ParentObject = Ctx->Device;
    status = WdfIoTargetCreate(Ctx->Device, &attr, Target);
    if (!NT_SUCCESS(status)) {
        return status;
    }
    WDF_IO_TARGET_OPEN_PARAMS_INIT_OPEN_BY_NAME(&open, &path, GENERIC_READ | GENERIC_WRITE);
    status = WdfIoTargetOpen(*Target, &open);
    if (!NT_SUCCESS(status)) {
        WdfObjectDelete(*Target);
        *Target = NULL;
    }
    return status;
}

NTSTATUS
GpEvtPrepareHardware(
    _In_ WDFDEVICE Device,
    _In_ WDFCMRESLIST ResourcesRaw,
    _In_ WDFCMRESLIST ResourcesTranslated
    )
{
    PGP_DEVICE_CONTEXT ctx = GpGetContext(Device);
    PCM_PARTIAL_RESOURCE_DESCRIPTOR d;
    ULONG count, i;
    NTSTATUS status;

    UNREFERENCED_PARAMETER(ResourcesRaw);

    ctx->HaveSpb = FALSE;
    ctx->HaveEnable = FALSE;
    count = WdfCmResourceListGetCount(ResourcesTranslated);
    for (i = 0; i < count; i++) {
        d = WdfCmResourceListGetDescriptor(ResourcesTranslated, i);
        if (d == NULL || d->Type != CmResourceTypeConnection) {
            continue;
        }
        if (d->u.Connection.Class == CM_RESOURCE_CONNECTION_CLASS_SERIAL &&
            d->u.Connection.Type == CM_RESOURCE_CONNECTION_TYPE_SERIAL_I2C && !ctx->HaveSpb) {
            ctx->SpbConnectionId.LowPart = d->u.Connection.IdLowPart;
            ctx->SpbConnectionId.HighPart = d->u.Connection.IdHighPart;
            ctx->HaveSpb = TRUE;
        } else if (d->u.Connection.Class == CM_RESOURCE_CONNECTION_CLASS_GPIO &&
                   d->u.Connection.Type == CM_RESOURCE_CONNECTION_TYPE_GPIO_IO && !ctx->HaveEnable) {
            ctx->EnableConnectionId.LowPart = d->u.Connection.IdLowPart;
            ctx->EnableConnectionId.HighPart = d->u.Connection.IdHighPart;
            ctx->HaveEnable = TRUE;
        }
    }
    if (!ctx->HaveSpb) {
        GP_LOG("no I2cSerialBus resource in _CRS%s", "");
        return STATUS_NOT_FOUND;
    }

    status = GpOpen(ctx, ctx->SpbConnectionId, &ctx->SpbTarget);
    if (!NT_SUCCESS(status)) {
        GP_LOG("opening the I2C connection failed 0x%08X", status);
        return status;
    }
    if (ctx->HaveEnable) {
        status = GpOpen(ctx, ctx->EnableConnectionId, &ctx->EnableTarget);
        if (!NT_SUCCESS(status)) {
            /* Not fatal: the firmware leaves the line high. */
            GP_LOG("opening the enable GPIO failed 0x%08X (is rk3xgpio installed?)", status);
        } else {
            /* The firmware left the backlight on: keep the line where it was. */
            GpSetEnable(ctx, TRUE);
        }
    }

    GpReadConfig(ctx);
    return STATUS_SUCCESS;
}

NTSTATUS
GpEvtReleaseHardware(
    _In_ WDFDEVICE Device,
    _In_ WDFCMRESLIST ResourcesTranslated
    )
{
    PGP_DEVICE_CONTEXT ctx = GpGetContext(Device);

    UNREFERENCED_PARAMETER(ResourcesTranslated);

    if (ctx->EnableTarget != NULL) {
        WdfIoTargetClose(ctx->EnableTarget);
        WdfObjectDelete(ctx->EnableTarget);
        ctx->EnableTarget = NULL;
    }
    if (ctx->SpbTarget != NULL) {
        WdfIoTargetClose(ctx->SpbTarget);
        WdfObjectDelete(ctx->SpbTarget);
        ctx->SpbTarget = NULL;
    }
    return STATUS_SUCCESS;
}

NTSTATUS
GpEvtD0Entry(
    _In_ WDFDEVICE Device,
    _In_ WDF_POWER_DEVICE_STATE PreviousState
    )
{
    PGP_DEVICE_CONTEXT ctx = GpGetContext(Device);

    UNREFERENCED_PARAMETER(PreviousState);

    /* A failed write here is logged, not fatal: the screen stays as the
     * firmware set it, and a later IOCTL tries again. */
    if (ctx->UserSet) {
        (void)GpApply(ctx, ctx->Percent);
    }
    return STATUS_SUCCESS;
}

VOID
GpEvtIoDeviceControl(
    _In_ WDFQUEUE Queue,
    _In_ WDFREQUEST Request,
    _In_ size_t OutputBufferLength,
    _In_ size_t InputBufferLength,
    _In_ ULONG IoControlCode
    )
{
    PGP_DEVICE_CONTEXT ctx = GpGetContext(WdfIoQueueGetDevice(Queue));
    NTSTATUS status = STATUS_INVALID_DEVICE_REQUEST;
    ULONG_PTR info = 0;
    PVOID buf;
    size_t len;

    UNREFERENCED_PARAMETER(OutputBufferLength);
    UNREFERENCED_PARAMETER(InputBufferLength);

    switch (IoControlCode) {
    case IOCTL_VIDEO_QUERY_SUPPORTED_BRIGHTNESS:
        /* Every percent from 1 to 100, ascending. */
        status = WdfRequestRetrieveOutputBuffer(Request, 1, &buf, &len);
        if (NT_SUCCESS(status)) {
            PUCHAR levels = (PUCHAR)buf;
            ULONG i, n = len < 100 ? (ULONG)len : 100;

            for (i = 0; i < n; i++) {
                levels[i] = (UCHAR)(i + 1);
            }
            info = n;
        }
        break;

    case IOCTL_VIDEO_QUERY_DISPLAY_BRIGHTNESS:
        status = WdfRequestRetrieveOutputBuffer(Request, sizeof(DISPLAY_BRIGHTNESS), &buf, &len);
        if (NT_SUCCESS(status)) {
            PDISPLAY_BRIGHTNESS b = (PDISPLAY_BRIGHTNESS)buf;

            b->ucDisplayPolicy = DISPLAYPOLICY_BOTH;
            b->ucACBrightness = (UCHAR)ctx->Percent;
            b->ucDCBrightness = (UCHAR)ctx->Percent;
            info = sizeof(DISPLAY_BRIGHTNESS);
        }
        break;

    case IOCTL_VIDEO_SET_DISPLAY_BRIGHTNESS:
        status = WdfRequestRetrieveInputBuffer(Request, sizeof(DISPLAY_BRIGHTNESS), &buf, &len);
        if (NT_SUCCESS(status)) {
            PDISPLAY_BRIGHTNESS b = (PDISPLAY_BRIGHTNESS)buf;
            ULONG pct = (b->ucDisplayPolicy & DISPLAYPOLICY_AC) ? b->ucACBrightness
                                                               : b->ucDCBrightness;

            if (pct > 100) {
                status = STATUS_INVALID_PARAMETER;
                break;
            }
            status = GpApply(ctx, pct);
            if (NT_SUCCESS(status)) {
                ctx->UserSet = TRUE;
                GpSaveLevel(ctx);
            }
        }
        break;

    default:
        break;
    }

    WdfRequestCompleteWithInformation(Request, status, info);
}

NTSTATUS
GpEvtDeviceAdd(
    _In_ WDFDRIVER Driver,
    _Inout_ PWDFDEVICE_INIT DeviceInit
    )
{
    WDF_PNPPOWER_EVENT_CALLBACKS pnp;
    WDF_OBJECT_ATTRIBUTES attr;
    WDF_IO_QUEUE_CONFIG qcfg;
    WDFDEVICE device;
    PGP_DEVICE_CONTEXT ctx;
    DECLARE_CONST_UNICODE_STRING(dosName, GP_DOS_NAME);
    NTSTATUS status;

    UNREFERENCED_PARAMETER(Driver);

    WDF_PNPPOWER_EVENT_CALLBACKS_INIT(&pnp);
    pnp.EvtDevicePrepareHardware = GpEvtPrepareHardware;
    pnp.EvtDeviceReleaseHardware = GpEvtReleaseHardware;
    pnp.EvtDeviceD0Entry = GpEvtD0Entry;
    WdfDeviceInitSetPnpPowerEventCallbacks(DeviceInit, &pnp);
    WdfDeviceInitSetDeviceType(DeviceInit, FILE_DEVICE_VIDEO);

    WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&attr, GP_DEVICE_CONTEXT);
    status = WdfDeviceCreate(&DeviceInit, &attr, &device);
    if (!NT_SUCCESS(status)) {
        GP_LOG("WdfDeviceCreate failed 0x%08X", status);
        return status;
    }
    ctx = GpGetContext(device);
    ctx->Device = device;

    /* Requests arrive one at a time and at passive level: I2C and the
     * registry are used from the handler. */
    WDF_IO_QUEUE_CONFIG_INIT_DEFAULT_QUEUE(&qcfg, WdfIoQueueDispatchSequential);
    qcfg.EvtIoDeviceControl = GpEvtIoDeviceControl;
    WDF_OBJECT_ATTRIBUTES_INIT(&attr);
    attr.ExecutionLevel = WdfExecutionLevelPassive;
    status = WdfIoQueueCreate(device, &qcfg, &attr, WDF_NO_HANDLE);
    if (!NT_SUCCESS(status)) {
        GP_LOG("WdfIoQueueCreate failed 0x%08X", status);
        return status;
    }

    status = WdfDeviceCreateDeviceInterface(device, &GpBrightnessInterface, NULL);
    if (!NT_SUCCESS(status)) {
        GP_LOG("brightness interface failed 0x%08X", status);
        return status;
    }
    status = WdfDeviceCreateSymbolicLink(device, &dosName);
    if (!NT_SUCCESS(status)) {
        /* Only the tool's shortcut; the interface still works. */
        GP_LOG("symbolic link failed 0x%08X", status);
    }
    return STATUS_SUCCESS;
}

NTSTATUS
DriverEntry(
    _In_ PDRIVER_OBJECT DriverObject,
    _In_ PUNICODE_STRING RegistryPath
    )
{
    WDF_DRIVER_CONFIG config;

    WDF_DRIVER_CONFIG_INIT(&config, GpEvtDeviceAdd);
    return WdfDriverCreate(DriverObject, RegistryPath, WDF_NO_OBJECT_ATTRIBUTES,
                           &config, WDF_NO_HANDLE);
}
