/*
 * driver.c - FocalTech FT5x06 family touch controller (I2C) as a HID touch
 * screen
 *
 * A KMDF function driver for ACPI\RKCP5406 with vhf.sys as its lower
 * filter, built like gt9271: frames are read over SPB (rk3xi2c) when the
 * controller's interrupt fires through GpioClx (rk3xgpio), and handed to the
 * Virtual HID Framework, whose HID touch screen child the in-box HID stack
 * drives.
 *
 * The register protocol, the variant detection (M06, M09, M12, EV-FT,
 * generic) and the point decoding follow the Linux edt-ft5x06 driver. As
 * there, nothing is written to the controller in normal operation; the
 * reset line in _CRS is only used when the controller does not answer at
 * start (Linux resets it on every probe; the firmware already did).
 *
 * The panel geometry comes from _DSD as Linux reads it from the device
 * tree: touchscreen-size-x/-y, touchscreen-inverted-x/-y,
 * touchscreen-swapped-x-y, touchscreen-x-mm/-y-mm. REG_DWORD values InvertX,
 * InvertY and SwapXY in the device's Device Parameters key override them.
 *
 * Copyright (c) 2026 Ga Hing Woo <gahing@gahingwoo.com>
 * SPDX-License-Identifier: GPL-2.0-only
 */

#include "ft5x06.h"

DRIVER_INITIALIZE DriverEntry;
EVT_WDF_DRIVER_DEVICE_ADD FtEvtDeviceAdd;
EVT_WDF_OBJECT_CONTEXT_CLEANUP FtEvtDeviceCleanup;
EVT_WDF_DEVICE_PREPARE_HARDWARE FtEvtPrepareHardware;
EVT_WDF_DEVICE_RELEASE_HARDWARE FtEvtReleaseHardware;
EVT_WDF_DEVICE_D0_ENTRY FtEvtD0Entry;
EVT_WDF_DEVICE_D0_EXIT FtEvtD0Exit;
EVT_WDF_INTERRUPT_ISR FtEvtInterruptIsr;
EVT_WDF_TIMER FtEvtTimer;

static const char *FtVersionName[] = { "M06", "M09", "M12", "EV-FT", "generic" };

/* ------------------------------------------------------------------ I2C */

/* Write Out (if any), then read In, as one SPB sequence (repeated start). */
static
NTSTATUS
FtWriteRead(
    _In_ PFT_DEVICE_CONTEXT Ctx,
    _In_reads_bytes_(OutLength) PVOID Out,
    _In_ ULONG OutLength,
    _Out_writes_bytes_(InLength) PVOID In,
    _In_ ULONG InLength
    )
{
    SPB_TRANSFER_LIST_AND_ENTRIES(2) seq;
    WDF_MEMORY_DESCRIPTOR mem;
    WDF_REQUEST_SEND_OPTIONS opts;
    ULONG_PTR bytes = 0;
    NTSTATUS status;

    SPB_TRANSFER_LIST_INIT(&seq.List, 2);
    seq.List.Transfers[0] = SPB_TRANSFER_LIST_ENTRY_INIT_SIMPLE(
        SpbTransferDirectionToDevice, 0, Out, OutLength);
    seq.List.Transfers[1] = SPB_TRANSFER_LIST_ENTRY_INIT_SIMPLE(
        SpbTransferDirectionFromDevice, 0, In, InLength);

    WDF_MEMORY_DESCRIPTOR_INIT_BUFFER(&mem, &seq, sizeof(seq));
    WDF_REQUEST_SEND_OPTIONS_INIT(&opts, WDF_REQUEST_SEND_OPTION_TIMEOUT);
    WDF_REQUEST_SEND_OPTIONS_SET_TIMEOUT(&opts, WDF_REL_TIMEOUT_IN_MS(FT_I2C_TIMEOUT_MS));

    status = WdfIoTargetSendIoctlSynchronously(Ctx->SpbTarget, NULL,
                                               IOCTL_SPB_EXECUTE_SEQUENCE,
                                               &mem, NULL, &opts, &bytes);
    if (NT_SUCCESS(status) && bytes != (ULONG_PTR)OutLength + InLength) {
        status = STATUS_DEVICE_PROTOCOL_ERROR;
    }
    return status;
}

static
NTSTATUS
FtReadReg(
    _In_ PFT_DEVICE_CONTEXT Ctx,
    _In_ UCHAR Reg,
    _Out_writes_bytes_(Length) PVOID Buffer,
    _In_ ULONG Length
    )
{
    return FtWriteRead(Ctx, &Reg, 1, Buffer, Length);
}

static
BOOLEAN
FtStartsWithEp0(
    _In_reads_(3) const UCHAR *p
    )
{
    return (p[0] == 'E' || p[0] == 'e') &&
           (p[1] == 'P' || p[1] == 'p') &&
           p[2] == '0';
}

/*
 * Which firmware: edt_ft5x06_ts_identify. The model string at 0xBB starts
 * with a response byte on M06 and directly on M12; anything else is told
 * apart by the vendor id at 0xA8.
 */
static
NTSTATUS
FtIdentify(
    _In_ PFT_DEVICE_CONTEXT Ctx
    )
{
    UCHAR id[FT_IDENT_LEN + 1];
    UCHAR fw[2] = { 0 };
    UCHAR vendor = 0;
    NTSTATUS status;

    /*
     * Emulations of the FocalTech registers do not all have the model string
     * or the vendor id: the CST128-A on the TaishanPi 1M 3.1 inch screen
     * NACKs 0xBB and 0xA8 but answers 0x00, 0xA3 and 0xA6. A NACK on either
     * is not "nothing there"; the firmware version register decides that.
     */
    RtlZeroMemory(id, sizeof(id));
    status = FtReadReg(Ctx, FT_REG_IDENT, id, FT_IDENT_LEN);
    if (!NT_SUCCESS(status)) {
        RtlZeroMemory(id, sizeof(id));
    }

    if (NT_SUCCESS(status) && FtStartsWithEp0(&id[1])) {
        Ctx->Version = FtM06;
        FT_LOG("EDT M06 \"%.21s\"", (const char *)&id[1]);
        return STATUS_SUCCESS;
    }
    if (NT_SUCCESS(status) && FtStartsWithEp0(&id[0])) {
        Ctx->Version = FtM12;
        FT_LOG("EDT M12 \"%.21s\"", (const char *)&id[0]);
        return STATUS_SUCCESS;
    }

    Ctx->Version = FtGeneric;
    status = FtReadReg(Ctx, FT_REG_FW_VERSION, fw, 1);
    if (!NT_SUCCESS(status)) {
        status = FtReadReg(Ctx, FT_REG_CHIP_ID, fw, 1);
    }
    if (!NT_SUCCESS(status)) {
        return status;
    }
    if (!NT_SUCCESS(FtReadReg(Ctx, FT_REG_VENDOR_ID, &vendor, 1))) {
        vendor = 0;
    }

    switch (vendor) {
    case 0x11: case 0x35: case 0x43: case 0x50: case 0x57: case 0x70: case 0xA1:
        Ctx->Version = FtM09;
        break;
    case 0x59:
        Ctx->Version = FtEvFt;
        break;
    default:
        break;
    }
    FT_LOG("%s FocalTech firmware, vendor id 0x%02X, version 0x%02X",
           FtVersionName[Ctx->Version], vendor, fw[0]);
    return STATUS_SUCCESS;
}

/* -------------------------------------------------------------- reading */

static
BOOLEAN
FtM06CheckFrame(
    _In_reads_(Length) const UCHAR *Buf,
    _In_ ULONG Length
    )
{
    UCHAR crc = 0;
    ULONG i;

    if (Buf[0] != 0xAA || Buf[1] != 0xAA || Buf[2] != Length) {
        return FALSE;
    }
    for (i = 0; i < Length - 1; i++) {
        crc ^= Buf[i];
    }
    return crc == Buf[Length - 1];
}

/* Raw controller coordinates to reported ones: invert, then swap. */
static
VOID
FtTransform(
    _In_ const FT_GEOMETRY *G,
    _Inout_ ULONG *X,
    _Inout_ ULONG *Y
    )
{
    ULONG x = *X, y = *Y;

    if (x > G->SizeX - 1) {
        x = G->SizeX - 1;
    }
    if (y > G->SizeY - 1) {
        y = G->SizeY - 1;
    }
    if (G->InvertX) {
        x = G->SizeX - 1 - x;
    }
    if (G->InvertY) {
        y = G->SizeY - 1 - y;
    }
    if (G->SwapXY) {
        ULONG t = x;
        x = y;
        y = t;
    }
    *X = x;
    *Y = y;
}

/*
 * Read one frame and report it: edt_ft5x06_ts_isr. Each point updates the
 * slot of its track id; a reserved point leaves its slot alone, an up event
 * lifts it, M06's down events are skipped (their coordinates are bogus).
 * Lock held.
 */
static
VOID
FtServiceLocked(
    _In_ PFT_DEVICE_CONTEXT Ctx
    )
{
    UCHAR buf[FT_FRAME_MAX + 4];
    FT_POINT now[FT_MAX_POINTS];
    ULONG offset, pointLen, len, count = 0, i;
    NTSTATUS status;

    RtlZeroMemory(buf, sizeof(buf));
    if (Ctx->Version == FtM06) {
        UCHAR cmd = FT_M06_CMD_DATA;

        offset = FT_M06_OFFSET;
        pointLen = FT_M06_POINT_LEN;
        len = offset + pointLen * FT_MAX_POINTS + 1;
        status = FtWriteRead(Ctx, &cmd, 1, buf, len);
        if (NT_SUCCESS(status) && !FtM06CheckFrame(buf, len)) {
            status = STATUS_CRC_ERROR;
        }
    } else {
        offset = FT_GEN_OFFSET;
        pointLen = FT_GEN_POINT_LEN;
        len = offset + pointLen * FT_MAX_POINTS;
        status = FtReadReg(Ctx, FT_REG_DATA, buf, len);
    }
    if (!NT_SUCCESS(status)) {
        if (Ctx->ReadErrors++ < 10) {
            FT_LOG("frame read failed 0x%08X", status);
        }
        return;
    }

    for (i = 0; i < FT_MAX_POINTS; i++) {
        const UCHAR *p = &buf[offset + i * pointLen];
        ULONG type = p[0] >> 6;
        ULONG x = ((p[0] << 8) | p[1]) & 0x0FFF;
        ULONG y = ((p[2] << 8) | p[3]) & 0x0FFF;
        ULONG id = (p[2] >> 4) & 0x0F;

        if (type == FT_EVENT_RESERVED) {
            continue;
        }
        if (Ctx->Version == FtM06 && type == FT_EVENT_DOWN) {
            continue;
        }
        if (Ctx->Version == FtEvFt) {
            ULONG t = x;
            x = y;
            y = t;
        }
        if (id >= FT_MAX_POINTS) {
            continue;
        }
        if (type == FT_EVENT_UP) {
            Ctx->SlotDown[id] = FALSE;
            continue;
        }
        FtTransform(&Ctx->Geo, &x, &y);
        Ctx->SlotDown[id] = TRUE;
        Ctx->SlotX[id] = (USHORT)x;
        Ctx->SlotY[id] = (USHORT)y;
    }

    for (i = 0; i < FT_MAX_POINTS; i++) {
        if (Ctx->SlotDown[i]) {
            now[count].Id = (UCHAR)i;
            now[count].X = Ctx->SlotX[i];
            now[count].Y = Ctx->SlotY[i];
            count++;
        }
    }

    FtReportFrame(Ctx, now, count);
}

static
VOID
FtArmTimer(
    _In_ PFT_DEVICE_CONTEXT Ctx
    )
{
    if (!Ctx->Running) {
        return;
    }
    if (Ctx->Polled) {
        WdfTimerStart(Ctx->Timer, WDF_REL_TIMEOUT_IN_MS(FT_POLL_MS));
    } else if (Ctx->DownCount != 0) {
        WdfTimerStart(Ctx->Timer, WDF_REL_TIMEOUT_IN_MS(FT_GUARD_POLL_MS));
    }
}

BOOLEAN
FtEvtInterruptIsr(
    _In_ WDFINTERRUPT Interrupt,
    _In_ ULONG MessageID
    )
{
    PFT_DEVICE_CONTEXT ctx = FtGetContext(WdfInterruptGetDevice(Interrupt));

    UNREFERENCED_PARAMETER(MessageID);

    /* Passive-level ISR (PassiveHandling): I2C right here. */
    WdfWaitLockAcquire(ctx->Lock, NULL);
    if (ctx->Running) {
        FtServiceLocked(ctx);
        FtArmTimer(ctx);
    }
    WdfWaitLockRelease(ctx->Lock);
    return TRUE;
}

/*
 * Without an interrupt: the poll. With one: while a contact is down, read
 * again so that a controller that does not pulse its line per frame still
 * tracks, and a missed edge cannot leave a contact stuck. The registers
 * hold the last frame, so reading it twice reports nothing new.
 */
VOID
FtEvtTimer(
    _In_ WDFTIMER Timer
    )
{
    PFT_DEVICE_CONTEXT ctx = FtGetContext(WdfTimerGetParentObject(Timer));

    WdfWaitLockAcquire(ctx->Lock, NULL);
    if (ctx->Running) {
        FtServiceLocked(ctx);
        FtArmTimer(ctx);
    }
    WdfWaitLockRelease(ctx->Lock);
}

/* ---------------------------------------------------------------- reset */

static
NTSTATUS
FtGpioWrite(
    _In_ WDFIOTARGET Target,
    _In_ UCHAR Value
    )
{
    WDF_MEMORY_DESCRIPTOR in, out;
    UCHAR v = Value;

    WDF_MEMORY_DESCRIPTOR_INIT_BUFFER(&in, &v, sizeof(v));
    WDF_MEMORY_DESCRIPTOR_INIT_BUFFER(&out, &v, sizeof(v));
    return WdfIoTargetSendIoctlSynchronously(Target, NULL, IOCTL_GPIO_WRITE_PINS,
                                             &in, &out, NULL, NULL);
}

static
VOID
FtSleepMs(
    _In_ ULONG Ms
    )
{
    LARGE_INTEGER t;

    t.QuadPart = -(LONGLONG)Ms * 10000;
    KeDelayExecutionThread(KernelMode, FALSE, &t);
}

/*
 * The reset Linux does at probe: the line (active low) asserted, 5 ms,
 * released, 300 ms for the controller's firmware to come up.
 */
static
NTSTATUS
FtReset(
    _In_ PFT_DEVICE_CONTEXT Ctx
    )
{
    DECLARE_UNICODE_STRING_SIZE(path, RESOURCE_HUB_PATH_SIZE);
    WDF_OBJECT_ATTRIBUTES attr;
    WDF_IO_TARGET_OPEN_PARAMS open;
    WDFIOTARGET target = NULL;
    NTSTATUS status;

    status = RESOURCE_HUB_CREATE_PATH_FROM_ID(&path, Ctx->ResetConnectionId.LowPart,
                                              Ctx->ResetConnectionId.HighPart);
    if (!NT_SUCCESS(status)) {
        return status;
    }
    WDF_OBJECT_ATTRIBUTES_INIT(&attr);
    attr.ParentObject = Ctx->Device;
    status = WdfIoTargetCreate(Ctx->Device, &attr, &target);
    if (!NT_SUCCESS(status)) {
        return status;
    }
    WDF_IO_TARGET_OPEN_PARAMS_INIT_OPEN_BY_NAME(&open, &path, GENERIC_READ | GENERIC_WRITE);
    status = WdfIoTargetOpen(target, &open);
    if (NT_SUCCESS(status)) {
        status = FtGpioWrite(target, 0);
        FtSleepMs(5);
        if (NT_SUCCESS(status)) {
            status = FtGpioWrite(target, 1);
        }
        FtSleepMs(300);
        WdfIoTargetClose(target);
    }
    WdfObjectDelete(target);
    return status;
}

/* ------------------------------------------------------------------ PnP */

NTSTATUS
FtEvtPrepareHardware(
    _In_ WDFDEVICE Device,
    _In_ WDFCMRESLIST ResourcesRaw,
    _In_ WDFCMRESLIST ResourcesTranslated
    )
{
    PFT_DEVICE_CONTEXT ctx = FtGetContext(Device);
    PCM_PARTIAL_RESOURCE_DESCRIPTOR raw, trans;
    WDF_INTERRUPT_CONFIG icfg;
    WDF_OBJECT_ATTRIBUTES attr;
    WDF_IO_TARGET_OPEN_PARAMS open;
    DECLARE_UNICODE_STRING_SIZE(path, RESOURCE_HUB_PATH_SIZE);
    ULONG count, i;
    NTSTATUS status;

    ctx->HaveSpb = FALSE;
    ctx->HaveReset = FALSE;
    ctx->Interrupt = NULL;

    count = WdfCmResourceListGetCount(ResourcesTranslated);
    for (i = 0; i < count; i++) {
        trans = WdfCmResourceListGetDescriptor(ResourcesTranslated, i);
        raw = WdfCmResourceListGetDescriptor(ResourcesRaw, i);
        if (trans == NULL || raw == NULL) {
            continue;
        }

        switch (trans->Type) {
        case CmResourceTypeConnection:
            if (trans->u.Connection.Class == CM_RESOURCE_CONNECTION_CLASS_SERIAL &&
                trans->u.Connection.Type == CM_RESOURCE_CONNECTION_TYPE_SERIAL_I2C &&
                !ctx->HaveSpb) {
                ctx->SpbConnectionId.LowPart = trans->u.Connection.IdLowPart;
                ctx->SpbConnectionId.HighPart = trans->u.Connection.IdHighPart;
                ctx->HaveSpb = TRUE;
            } else if (trans->u.Connection.Class == CM_RESOURCE_CONNECTION_CLASS_GPIO &&
                       trans->u.Connection.Type == CM_RESOURCE_CONNECTION_TYPE_GPIO_IO &&
                       !ctx->HaveReset) {
                ctx->ResetConnectionId.LowPart = trans->u.Connection.IdLowPart;
                ctx->ResetConnectionId.HighPart = trans->u.Connection.IdHighPart;
                ctx->HaveReset = TRUE;
            }
            break;

        case CmResourceTypeInterrupt:
            if (ctx->Interrupt != NULL) {
                break;
            }
            WDF_INTERRUPT_CONFIG_INIT(&icfg, FtEvtInterruptIsr, NULL);
            icfg.PassiveHandling = TRUE;
            icfg.InterruptRaw = raw;
            icfg.InterruptTranslated = trans;
            status = WdfInterruptCreate(Device, &icfg, WDF_NO_OBJECT_ATTRIBUTES,
                                        &ctx->Interrupt);
            if (!NT_SUCCESS(status)) {
                FT_LOG("WdfInterruptCreate failed 0x%08X", status);
                return status;
            }
            break;

        default:
            break;
        }
    }

    if (!ctx->HaveSpb) {
        FT_LOG("no I2cSerialBus resource in _CRS%s", "");
        return STATUS_NOT_FOUND;
    }

    ctx->Polled = (ctx->Interrupt == NULL);

    status = RESOURCE_HUB_CREATE_PATH_FROM_ID(&path,
                                              ctx->SpbConnectionId.LowPart,
                                              ctx->SpbConnectionId.HighPart);
    if (!NT_SUCCESS(status)) {
        return status;
    }

    WDF_OBJECT_ATTRIBUTES_INIT(&attr);
    attr.ParentObject = Device;
    status = WdfIoTargetCreate(Device, &attr, &ctx->SpbTarget);
    if (!NT_SUCCESS(status)) {
        FT_LOG("WdfIoTargetCreate failed 0x%08X", status);
        return status;
    }

    WDF_IO_TARGET_OPEN_PARAMS_INIT_OPEN_BY_NAME(&open, &path,
                                                GENERIC_READ | GENERIC_WRITE);
    status = WdfIoTargetOpen(ctx->SpbTarget, &open);
    if (!NT_SUCCESS(status)) {
        FT_LOG("opening the I2C connection failed 0x%08X", status);
        WdfObjectDelete(ctx->SpbTarget);
        ctx->SpbTarget = NULL;
        return status;
    }

    /*
     * Is it there? With no screen plugged in nothing answers at 0x38, and
     * the start fails (code 10). If the controller is there but silent, a
     * reset through the GpioIo in _CRS, then one more try.
     */
    status = FtIdentify(ctx);
    if (!NT_SUCCESS(status) && ctx->HaveReset) {
        NTSTATUS rs = FtReset(ctx);
        FT_LOG("no answer (0x%08X), reset the controller: 0x%08X", status, rs);
        status = FtIdentify(ctx);
    }
    if (!NT_SUCCESS(status)) {
        FT_LOG("no FT5x06 controller answered at the I2C address in _CRS (0x%08X)", status);
        WdfIoTargetClose(ctx->SpbTarget);
        WdfObjectDelete(ctx->SpbTarget);
        ctx->SpbTarget = NULL;
        return status;
    }

    FT_LOG("%ux%u, invert x %u y %u, swap %u, %s",
           ctx->Geo.SizeX, ctx->Geo.SizeY, ctx->Geo.InvertX, ctx->Geo.InvertY,
           ctx->Geo.SwapXY, ctx->Polled ? "polled (no interrupt in _CRS)" : "interrupt");

    if (!ctx->VhfStarted) {
        status = VhfStart(ctx->Vhf);
        if (!NT_SUCCESS(status)) {
            FT_LOG("VhfStart failed 0x%08X", status);
            return status;
        }
        ctx->VhfStarted = TRUE;
    }

    return STATUS_SUCCESS;
}

NTSTATUS
FtEvtReleaseHardware(
    _In_ WDFDEVICE Device,
    _In_ WDFCMRESLIST ResourcesTranslated
    )
{
    PFT_DEVICE_CONTEXT ctx = FtGetContext(Device);

    UNREFERENCED_PARAMETER(ResourcesTranslated);

    if (ctx->SpbTarget != NULL) {
        WdfIoTargetClose(ctx->SpbTarget);
        WdfObjectDelete(ctx->SpbTarget);
        ctx->SpbTarget = NULL;
    }
    ctx->Interrupt = NULL;
    return STATUS_SUCCESS;
}

NTSTATUS
FtEvtD0Entry(
    _In_ WDFDEVICE Device,
    _In_ WDF_POWER_DEVICE_STATE PreviousState
    )
{
    PFT_DEVICE_CONTEXT ctx = FtGetContext(Device);

    UNREFERENCED_PARAMETER(PreviousState);

    WdfWaitLockAcquire(ctx->Lock, NULL);
    ctx->DownCount = 0;
    RtlZeroMemory(ctx->SlotDown, sizeof(ctx->SlotDown));
    ctx->ReadErrors = 0;
    ctx->Running = TRUE;
    FtArmTimer(ctx);
    WdfWaitLockRelease(ctx->Lock);

    return STATUS_SUCCESS;
}

NTSTATUS
FtEvtD0Exit(
    _In_ WDFDEVICE Device,
    _In_ WDF_POWER_DEVICE_STATE TargetState
    )
{
    PFT_DEVICE_CONTEXT ctx = FtGetContext(Device);

    UNREFERENCED_PARAMETER(TargetState);

    WdfWaitLockAcquire(ctx->Lock, NULL);
    ctx->Running = FALSE;
    FtReportFrame(ctx, NULL, 0);
    WdfWaitLockRelease(ctx->Lock);

    WdfTimerStop(ctx->Timer, TRUE);
    return STATUS_SUCCESS;
}

VOID
FtEvtDeviceCleanup(
    _In_ WDFOBJECT Object
    )
{
    PFT_DEVICE_CONTEXT ctx = FtGetContext((WDFDEVICE)Object);

    if (ctx->Vhf != NULL) {
        VhfDelete(ctx->Vhf, TRUE);
        ctx->Vhf = NULL;
    }
}

static
VOID
FtRegOverride(
    _In_opt_ WDFKEY Key,
    _In_ PCWSTR Name,
    _Inout_ BOOLEAN *Value
    )
{
    UNICODE_STRING name;
    ULONG v;

    if (Key == NULL) {
        return;
    }
    RtlInitUnicodeString(&name, Name);
    if (NT_SUCCESS(WdfRegistryQueryULong(Key, &name, &v))) {
        *Value = v != 0;
    }
}

/*
 * The panel geometry, before VhfCreate needs the descriptor. Without a
 * usable _DSD the defaults are the TaishanPi 1M's 3.1 inch screen.
 */
static
VOID
FtReadGeometry(
    _In_ PFT_DEVICE_CONTEXT Ctx
    )
{
    FT_GEOMETRY *g = &Ctx->Geo;
    RK_DSD dsd;
    WDFKEY key = NULL;
    ULONG xmm = 0, ymm = 0;
    NTSTATUS status;

    g->SizeX = FT_DEFAULT_SIZE_X;
    g->SizeY = FT_DEFAULT_SIZE_Y;
    g->InvertX = TRUE;
    g->InvertY = FALSE;
    g->SwapXY = FALSE;

    status = RkDsdRead(Ctx->Device, &dsd);
    if (NT_SUCCESS(status)) {
        g->InvertX = RkDsdGetBool(&dsd, "touchscreen-inverted-x");
        g->InvertY = RkDsdGetBool(&dsd, "touchscreen-inverted-y");
        g->SwapXY = RkDsdGetBool(&dsd, "touchscreen-swapped-x-y");
        (void)RkDsdGetU32(&dsd, "touchscreen-size-x", &g->SizeX);
        (void)RkDsdGetU32(&dsd, "touchscreen-size-y", &g->SizeY);
        (void)RkDsdGetU32(&dsd, "touchscreen-x-mm", &xmm);
        (void)RkDsdGetU32(&dsd, "touchscreen-y-mm", &ymm);
        RkDsdFree(&dsd);
    } else {
        FT_LOG("no usable _DSD (0x%08X): 480x800, X inverted", status);
    }

    /* 12-bit coordinates. */
    if (g->SizeX < 2 || g->SizeX > 4096) {
        g->SizeX = FT_DEFAULT_SIZE_X;
    }
    if (g->SizeY < 2 || g->SizeY > 4096) {
        g->SizeY = FT_DEFAULT_SIZE_Y;
    }
    g->PhysX = xmm ? xmm * 10 : (g->SizeX * FT_DEFAULT_PITCH_100NM + 500) / 1000;
    g->PhysY = ymm ? ymm * 10 : (g->SizeY * FT_DEFAULT_PITCH_100NM + 500) / 1000;

    if (NT_SUCCESS(WdfDeviceOpenRegistryKey(Ctx->Device, PLUGPLAY_REGKEY_DEVICE,
                                            KEY_READ, WDF_NO_OBJECT_ATTRIBUTES, &key))) {
        FtRegOverride(key, L"InvertX", &g->InvertX);
        FtRegOverride(key, L"InvertY", &g->InvertY);
        FtRegOverride(key, L"SwapXY", &g->SwapXY);
        WdfRegistryClose(key);
    }
}

NTSTATUS
FtEvtDeviceAdd(
    _In_ WDFDRIVER Driver,
    _Inout_ PWDFDEVICE_INIT DeviceInit
    )
{
    WDF_PNPPOWER_EVENT_CALLBACKS pnp;
    WDF_OBJECT_ATTRIBUTES attr;
    WDF_TIMER_CONFIG tcfg;
    WDFDEVICE device;
    PFT_DEVICE_CONTEXT ctx;
    VHF_CONFIG vcfg;
    NTSTATUS status;

    UNREFERENCED_PARAMETER(Driver);

    WDF_PNPPOWER_EVENT_CALLBACKS_INIT(&pnp);
    pnp.EvtDevicePrepareHardware = FtEvtPrepareHardware;
    pnp.EvtDeviceReleaseHardware = FtEvtReleaseHardware;
    pnp.EvtDeviceD0Entry = FtEvtD0Entry;
    pnp.EvtDeviceD0Exit = FtEvtD0Exit;
    WdfDeviceInitSetPnpPowerEventCallbacks(DeviceInit, &pnp);

    WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&attr, FT_DEVICE_CONTEXT);
    attr.EvtCleanupCallback = FtEvtDeviceCleanup;
    status = WdfDeviceCreate(&DeviceInit, &attr, &device);
    if (!NT_SUCCESS(status)) {
        FT_LOG("WdfDeviceCreate failed 0x%08X", status);
        return status;
    }

    ctx = FtGetContext(device);
    ctx->Device = device;

    WDF_OBJECT_ATTRIBUTES_INIT(&attr);
    attr.ParentObject = device;
    status = WdfWaitLockCreate(&attr, &ctx->Lock);
    if (!NT_SUCCESS(status)) {
        return status;
    }

    WDF_TIMER_CONFIG_INIT(&tcfg, FtEvtTimer);
    tcfg.AutomaticSerialization = FALSE;
    WDF_OBJECT_ATTRIBUTES_INIT(&attr);
    attr.ParentObject = device;
    attr.ExecutionLevel = WdfExecutionLevelPassive;
    status = WdfTimerCreate(&tcfg, &attr, &ctx->Timer);
    if (!NT_SUCCESS(status)) {
        FT_LOG("WdfTimerCreate failed 0x%08X", status);
        return status;
    }

    FtReadGeometry(ctx);
    status = FtBuildDescriptor(ctx);
    if (!NT_SUCCESS(status)) {
        FT_LOG("HID descriptor does not fit 0x%08X", status);
        return status;
    }

    VHF_CONFIG_INIT(&vcfg, WdfDeviceWdmGetDeviceObject(device),
                    ctx->DescriptorLength, ctx->Descriptor);
    vcfg.VhfClientContext = ctx;
    vcfg.EvtVhfAsyncOperationGetFeature = FtEvtVhfGetFeature;
    status = VhfCreate(&vcfg, &ctx->Vhf);
    if (!NT_SUCCESS(status)) {
        FT_LOG("VhfCreate failed 0x%08X (is vhf the lower filter?)", status);
        ctx->Vhf = NULL;
        return status;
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

    WDF_DRIVER_CONFIG_INIT(&config, FtEvtDeviceAdd);
    return WdfDriverCreate(DriverObject, RegistryPath, WDF_NO_OBJECT_ATTRIBUTES,
                           &config, WDF_NO_HANDLE);
}
