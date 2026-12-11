/*
 * driver.c - the audio codec of the Rockchip RK809 (and RK817) PMIC
 *
 * A KMDF function driver for ACPI\RKCP6809, the codec half of the RK809 on
 * the TaishanPi 1M (RK3566): \_SB.I2C0.CODC, I2C0 address 0x20, the same
 * chip and address as the PMIC (\_SB.I2C0.PMIC, RKCP0809, which the null
 * driver takes). The codec is the I2S slave of I2S1 (rk3xi2sbus and
 * csaudiork3x, ACPI\RKCP6004): the SoC drives MCLK (12.288 MHz, 256 fs),
 * BCLK (64 fs) and LRCK; the codec takes 16-bit I2S at 48 kHz and plays it
 * on its class D speaker output. The board has a speaker connector and no
 * headphone jack (Armbian bsp lckfb-tspi-1m-speaker sets "Playback Mux" to
 * SPK), so the headphone stage stays off and there is no capture yet.
 *
 * Nothing here is stream-driven: D0 entry powers the playback path up and
 * leaves it unmuted, D0 exit powers it down, as es8323 does for the ES8388.
 *
 * Register sequences: the Rockchip rk817 codec driver (sound/soc/codecs/
 * rk817_codec.c in the Rockchip kernel): rk817_reset, the playback power-up
 * list, the SPK_PATH case of rk817_playback_path_config for the internal
 * class D amplifier, rk817_hw_params for 48 kHz and 16 bits, then unmute.
 * The register names are those of include/linux/mfd/rk808.h.
 *
 * The codec registers are 0x12..0x4F; the PMIC's start above them. Every
 * write goes through RkcWrite, which refuses anything outside the codec
 * block: a wrong address here could switch a regulator off.
 *
 * Results of the last power-up go to the device's "Device Parameters" key
 * (ChipId, ChipVer, InitStatus, InitFailedReg, PowerUps, PowerDowns).
 *
 * Copyright (c) 2026 Ga Hing Woo <gahing@gahingwoo.com>
 * SPDX-License-Identifier: GPL-2.0-only
 */

#include <ntddk.h>
#include <wdf.h>
#define RESHUB_USE_HELPER_ROUTINES
#include <reshub.h>
#include <spb.h>

#define RKC_LOG(fmt, ...) \
    DbgPrintEx(DPFLTR_IHVDRIVER_ID, DPFLTR_ERROR_LEVEL, "rk809codec: " fmt "\n", __VA_ARGS__)

#define RKC_I2C_TIMEOUT_MS      100

/* Codec block, rk808.h RK817_CODEC_* */
#define RK817_CODEC_FIRST           0x12
#define RK817_CODEC_DTOP_VUCTIME    0x13
#define RK817_CODEC_DTOP_LPT_SRST   0x14
#define RK817_CODEC_DTOP_DIGEN_CLKE 0x15
#define RK817_CODEC_AREF_RTCFG1     0x17
#define RK817_CODEC_AADC_CFG0       0x18
#define RK817_CODEC_AMIC_CFG0       0x27
#define RK817_CODEC_ADAC_CFG1       0x2f
#define RK817_CODEC_DDAC_POPD_DACST 0x30
#define RK817_CODEC_DDAC_VOLL       0x31
#define RK817_CODEC_DDAC_VOLR       0x32
#define RK817_CODEC_DDAC_SR_LMT0    0x35
#define RK817_CODEC_DDAC_MUTE_MIXCTL 0x38
#define RK817_CODEC_AHP_CFG0        0x3d
#define RK817_CODEC_AHP_CP          0x3f
#define RK817_CODEC_ACLASSD_CFG1    0x40
#define RK817_CODEC_ACLASSD_CFG2    0x41
#define RK817_CODEC_APLL_CFG0       0x42
#define RK817_CODEC_APLL_CFG1       0x43
#define RK817_CODEC_APLL_CFG2       0x44
#define RK817_CODEC_APLL_CFG3       0x45
#define RK817_CODEC_APLL_CFG4       0x46
#define RK817_CODEC_APLL_CFG5       0x47
#define RK817_CODEC_DI2S_CKM        0x48
#define RK817_CODEC_DI2S_RSD        0x49
#define RK817_CODEC_DI2S_RXCR1      0x4a
#define RK817_CODEC_DI2S_RXCR2      0x4b
#define RK817_CODEC_DI2S_RXCMD_TSD  0x4c
#define RK817_CODEC_DI2S_TXCR2      0x4e
#define RK817_CODEC_LAST            0x4f

/* PMIC identity, read only */
#define RK817_CHIP_NAME             0xed
#define RK817_CHIP_VER              0xee
#define RK8XX_ID_MSK                0xfff0
#define RK809_ID                    0x8090
#define RK817_ID                    0x8170

/* Fields, rk817_codec.h */
#define DAC_DIG_CLK_MASK            0x0f    /* DIGEN_CLKE: DAC clocks, I2S RX */
#define DAC_DIG_CLK_EN              0x0e    /* everything but I2S RX enable */
#define I2SRX_EN                    0x01
#define PWD_DACBIAS_DOWN            0x08    /* ADAC_CFG1 */
#define PWD_DACD_DOWN               0x04    /* class D DAC */
#define PWD_DACL_DOWN               0x02
#define PWD_DACR_DOWN               0x01
#define DACMT_ENABLE                0x01    /* DDAC_MUTE_MIXCTL */
#define DACSRT_MASK                 0x07    /* DDAC_SR_LMT0 */
#define PLL_PW_DOWN                 0x01    /* APLL_CFG5 */
#define VDW_16BITS                  0x0f    /* DI2S_RXCR2 / TXCR2 */

/*
 * DDAC volume, 0.375 dB attenuation per step. The Rockchip driver's
 * default speaker volume (OUT_VOLUME) and its floor are both 3.
 */
#define RKC_SPK_VOLUME              0x03

typedef struct _RKC_CONTEXT {
    WDFDEVICE       Device;
    LARGE_INTEGER   Connection;
    WDFIOTARGET     Target;
    USHORT          ChipId;         /* (NAME << 8 | VER) & 0xfff0 */
    UCHAR           ChipVer;        /* VER & 0x0f: picks the APLL values */
    NTSTATUS        InitStatus;
    ULONG           InitFailedReg;
    ULONG           PowerUps;
    ULONG           PowerDowns;
} RKC_CONTEXT, *PRKC_CONTEXT;

WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(RKC_CONTEXT, RkcGetContext)

DRIVER_INITIALIZE DriverEntry;
EVT_WDF_DRIVER_DEVICE_ADD RkcEvtDeviceAdd;
EVT_WDF_DEVICE_PREPARE_HARDWARE RkcEvtPrepareHardware;
EVT_WDF_DEVICE_RELEASE_HARDWARE RkcEvtReleaseHardware;
EVT_WDF_DEVICE_D0_ENTRY RkcEvtD0Entry;
EVT_WDF_DEVICE_D0_EXIT RkcEvtD0Exit;

static
VOID
RkcSleepUs(
    _In_ ULONG Us
    )
{
    LARGE_INTEGER interval;

    /* 100 ns units, relative; at least one timer tick in practice. */
    interval.QuadPart = -(LONGLONG)Us * 10;
    KeDelayExecutionThread(KernelMode, FALSE, &interval);
}

static
NTSTATUS
RkcRead(
    _In_ PRKC_CONTEXT Ctx,
    _In_ UCHAR Reg,
    _Out_ PUCHAR Value
    )
{
    SPB_TRANSFER_LIST_AND_ENTRIES(2) seq;
    WDF_MEMORY_DESCRIPTOR in;
    WDF_REQUEST_SEND_OPTIONS opts;
    ULONG_PTR bytes = 0;
    NTSTATUS status;

    *Value = 0;
    SPB_TRANSFER_LIST_INIT(&seq.List, 2);
    seq.List.Transfers[0] = SPB_TRANSFER_LIST_ENTRY_INIT_SIMPLE(
        SpbTransferDirectionToDevice, 0, &Reg, 1);
    seq.List.Transfers[1] = SPB_TRANSFER_LIST_ENTRY_INIT_SIMPLE(
        SpbTransferDirectionFromDevice, 0, Value, 1);

    WDF_MEMORY_DESCRIPTOR_INIT_BUFFER(&in, &seq, sizeof(seq));
    WDF_REQUEST_SEND_OPTIONS_INIT(&opts, WDF_REQUEST_SEND_OPTION_TIMEOUT);
    WDF_REQUEST_SEND_OPTIONS_SET_TIMEOUT(&opts, WDF_REL_TIMEOUT_IN_MS(RKC_I2C_TIMEOUT_MS));

    status = WdfIoTargetSendIoctlSynchronously(Ctx->Target, NULL,
                                               IOCTL_SPB_EXECUTE_SEQUENCE,
                                               &in, NULL, &opts, &bytes);
    if (NT_SUCCESS(status) && bytes != 2) {
        status = STATUS_DEVICE_PROTOCOL_ERROR;
    }
    return status;
}

static
NTSTATUS
RkcWrite(
    _In_ PRKC_CONTEXT Ctx,
    _In_ UCHAR Reg,
    _In_ UCHAR Value
    )
{
    UCHAR buf[2];
    WDF_MEMORY_DESCRIPTOR in;
    WDF_REQUEST_SEND_OPTIONS opts;
    ULONG_PTR bytes = 0;
    NTSTATUS status;

    if (Reg < RK817_CODEC_FIRST || Reg > RK817_CODEC_LAST) {
        /* Not a codec register: never write the PMIC from here. */
        RKC_LOG("refused write 0x%02X to 0x%02X, outside the codec block", Value, Reg);
        return STATUS_INVALID_PARAMETER;
    }

    buf[0] = Reg;
    buf[1] = Value;
    WDF_MEMORY_DESCRIPTOR_INIT_BUFFER(&in, buf, sizeof(buf));
    WDF_REQUEST_SEND_OPTIONS_INIT(&opts, WDF_REQUEST_SEND_OPTION_TIMEOUT);
    WDF_REQUEST_SEND_OPTIONS_SET_TIMEOUT(&opts, WDF_REL_TIMEOUT_IN_MS(RKC_I2C_TIMEOUT_MS));

    status = WdfIoTargetSendWriteSynchronously(Ctx->Target, NULL, &in, NULL, &opts, &bytes);
    if (NT_SUCCESS(status) && bytes != sizeof(buf)) {
        status = STATUS_DEVICE_PROTOCOL_ERROR;
    }
    return status;
}

/*
 * The sequence helpers below stop at the first I2C failure and remember it:
 * Ctx->InitStatus holds the first failure of a power-up, InitFailedReg the
 * register it was for.
 */
static
VOID
RkcW(
    _In_ PRKC_CONTEXT Ctx,
    _In_ UCHAR Reg,
    _In_ UCHAR Value
    )
{
    NTSTATUS status;

    if (!NT_SUCCESS(Ctx->InitStatus)) {
        return;
    }
    status = RkcWrite(Ctx, Reg, Value);
    if (!NT_SUCCESS(status)) {
        Ctx->InitStatus = status;
        Ctx->InitFailedReg = Reg;
        RKC_LOG("write 0x%02X to 0x%02X failed 0x%08X", Value, Reg, status);
    }
}

static
VOID
RkcU(
    _In_ PRKC_CONTEXT Ctx,
    _In_ UCHAR Reg,
    _In_ UCHAR Mask,
    _In_ UCHAR Value
    )
{
    UCHAR old = 0;
    NTSTATUS status;

    if (!NT_SUCCESS(Ctx->InitStatus)) {
        return;
    }
    status = RkcRead(Ctx, Reg, &old);
    if (!NT_SUCCESS(status)) {
        Ctx->InitStatus = status;
        Ctx->InitFailedReg = Reg;
        RKC_LOG("read of 0x%02X failed 0x%08X", Reg, status);
        return;
    }
    RkcW(Ctx, Reg, (UCHAR)((old & ~Mask) | (Value & Mask)));
}

/* APLL_CFG0 and CFG4: chip versions up to 4 need other values. */
static
VOID
RkcApllVersion(
    _In_ PRKC_CONTEXT Ctx
    )
{
    if (Ctx->ChipVer <= 4) {
        RkcW(Ctx, RK817_CODEC_APLL_CFG0, 0x0c);
        RkcW(Ctx, RK817_CODEC_APLL_CFG4, 0x95);
    } else {
        RkcW(Ctx, RK817_CODEC_APLL_CFG0, 0x04);
        RkcW(Ctx, RK817_CODEC_APLL_CFG4, 0xa5);
    }
}

static
VOID
RkcSaveDiag(
    _In_ PRKC_CONTEXT Ctx
    )
{
    WDFKEY key;
    DECLARE_CONST_UNICODE_STRING(chipId, L"ChipId");
    DECLARE_CONST_UNICODE_STRING(chipVer, L"ChipVer");
    DECLARE_CONST_UNICODE_STRING(initStatus, L"InitStatus");
    DECLARE_CONST_UNICODE_STRING(failedReg, L"InitFailedReg");
    DECLARE_CONST_UNICODE_STRING(powerUps, L"PowerUps");
    DECLARE_CONST_UNICODE_STRING(powerDowns, L"PowerDowns");

    if (!NT_SUCCESS(WdfDeviceOpenRegistryKey(Ctx->Device, PLUGPLAY_REGKEY_DEVICE,
                                             KEY_SET_VALUE, WDF_NO_OBJECT_ATTRIBUTES, &key))) {
        return;
    }
    (VOID)WdfRegistryAssignULong(key, &chipId, Ctx->ChipId);
    (VOID)WdfRegistryAssignULong(key, &chipVer, Ctx->ChipVer);
    (VOID)WdfRegistryAssignULong(key, &initStatus, (ULONG)Ctx->InitStatus);
    (VOID)WdfRegistryAssignULong(key, &failedReg, Ctx->InitFailedReg);
    (VOID)WdfRegistryAssignULong(key, &powerUps, Ctx->PowerUps);
    (VOID)WdfRegistryAssignULong(key, &powerDowns, Ctx->PowerDowns);
    WdfRegistryClose(key);
}

/* rk817_restart_dac_digital_clk, with the APLL restart when Apll is TRUE. */
static
VOID
RkcRestartDacClock(
    _In_ PRKC_CONTEXT Ctx,
    _In_ BOOLEAN Apll
    )
{
    RkcU(Ctx, RK817_CODEC_ADAC_CFG1, PWD_DACBIAS_DOWN, PWD_DACBIAS_DOWN);
    RkcSleepUs(600);
    RkcU(Ctx, RK817_CODEC_DTOP_DIGEN_CLKE, DAC_DIG_CLK_MASK, 0);
    RkcSleepUs(600);
    RkcU(Ctx, RK817_CODEC_DTOP_DIGEN_CLKE, DAC_DIG_CLK_MASK, DAC_DIG_CLK_EN);
    if (Apll) {
        RkcU(Ctx, RK817_CODEC_APLL_CFG5, PLL_PW_DOWN, PLL_PW_DOWN);
        RkcSleepUs(60);
        RkcU(Ctx, RK817_CODEC_APLL_CFG5, PLL_PW_DOWN, 0);
    }
    RkcSleepUs(600);
    RkcU(Ctx, RK817_CODEC_ADAC_CFG1, PWD_DACBIAS_DOWN, 0);
}

static
NTSTATUS
RkcPowerUp(
    _In_ PRKC_CONTEXT Ctx
    )
{
    Ctx->InitStatus = STATUS_SUCCESS;
    Ctx->InitFailedReg = 0;

    /* rk817_reset; the SoC is the I2S master, the codec its slave. */
    RkcW(Ctx, RK817_CODEC_DTOP_LPT_SRST, 0x40);
    RkcW(Ctx, RK817_CODEC_DDAC_POPD_DACST, 0x02);
    RkcW(Ctx, RK817_CODEC_DI2S_CKM, 0x00);
    RkcW(Ctx, RK817_CODEC_DTOP_DIGEN_CLKE, 0xff);
    RkcW(Ctx, RK817_CODEC_APLL_CFG1, 0x58);
    RkcW(Ctx, RK817_CODEC_APLL_CFG2, 0x2d);
    RkcW(Ctx, RK817_CODEC_APLL_CFG3, 0x0c);
    RkcW(Ctx, RK817_CODEC_APLL_CFG5, 0x00);
    RkcW(Ctx, RK817_CODEC_DTOP_DIGEN_CLKE, 0x00);
    RkcApllVersion(Ctx);
    RkcW(Ctx, RK817_CODEC_DTOP_DIGEN_CLKE, 0x00);

    /* rk817_codec_power_up (playback) */
    RkcU(Ctx, RK817_CODEC_DTOP_DIGEN_CLKE, DAC_DIG_CLK_MASK, DAC_DIG_CLK_EN);
    RkcW(Ctx, RK817_CODEC_AREF_RTCFG1, 0x40);
    RkcW(Ctx, RK817_CODEC_DDAC_POPD_DACST, 0x02);
    RkcW(Ctx, RK817_CODEC_APLL_CFG1, 0x58);
    RkcW(Ctx, RK817_CODEC_APLL_CFG2, 0x2d);
    RkcW(Ctx, RK817_CODEC_APLL_CFG5, 0x00);
    RkcW(Ctx, RK817_CODEC_DI2S_RXCMD_TSD, 0x00);
    RkcW(Ctx, RK817_CODEC_DI2S_RSD, 0x00);
    RkcW(Ctx, RK817_CODEC_DI2S_RXCR1, 0x00);
    RkcW(Ctx, RK817_CODEC_DI2S_RXCMD_TSD, 0x20);
    RkcW(Ctx, RK817_CODEC_DTOP_VUCTIME, 0xf4);
    RkcW(Ctx, RK817_CODEC_DDAC_MUTE_MIXCTL, 0x00);
    RkcW(Ctx, RK817_CODEC_DDAC_VOLL, 0x0a);
    RkcW(Ctx, RK817_CODEC_DDAC_VOLR, 0x0a);
    RkcApllVersion(Ctx);
    RkcRestartDacClock(Ctx, FALSE);

    /* SPK_PATH, the internal class D amplifier: DAC bias and class D DAC
     * on, the headphone DACs off. */
    RkcW(Ctx, RK817_CODEC_ADAC_CFG1, PWD_DACL_DOWN | PWD_DACR_DOWN);
    RkcW(Ctx, RK817_CODEC_DDAC_MUTE_MIXCTL, 0x10);     /* class D mode */
    RkcW(Ctx, RK817_CODEC_ACLASSD_CFG1, 0xa5);         /* class D on */
    RkcW(Ctx, RK817_CODEC_ACLASSD_CFG2, 0xf7);         /* restart, OCPP/N */
    RkcW(Ctx, RK817_CODEC_DDAC_VOLL, RKC_SPK_VOLUME);
    RkcW(Ctx, RK817_CODEC_DDAC_VOLR, RKC_SPK_VOLUME);

    /* hw_params: 48 kHz (APLL_CFG3 0x0c, DAC rate 2), 16-bit I2S. */
    RkcApllVersion(Ctx);
    RkcW(Ctx, RK817_CODEC_APLL_CFG3, 0x0c);
    RkcU(Ctx, RK817_CODEC_DDAC_SR_LMT0, DACSRT_MASK, 0x02);
    RkcRestartDacClock(Ctx, TRUE);
    RkcW(Ctx, RK817_CODEC_DI2S_RXCR2, VDW_16BITS);
    RkcW(Ctx, RK817_CODEC_DI2S_TXCR2, VDW_16BITS);

    /* Unmute: I2S RX on, DAC mute off, the SPK_PATH DAC power again. */
    RkcU(Ctx, RK817_CODEC_DTOP_DIGEN_CLKE, I2SRX_EN, I2SRX_EN);
    RkcU(Ctx, RK817_CODEC_DDAC_MUTE_MIXCTL, DACMT_ENABLE, 0);
    RkcW(Ctx, RK817_CODEC_ADAC_CFG1, PWD_DACL_DOWN | PWD_DACR_DOWN);

    return Ctx->InitStatus;
}

/* rk817_codec_power_down (RK817_CODEC_ALL), best effort. */
static
VOID
RkcPowerDown(
    _In_ PRKC_CONTEXT Ctx
    )
{
    Ctx->InitStatus = STATUS_SUCCESS;

    RkcU(Ctx, RK817_CODEC_DDAC_MUTE_MIXCTL, DACMT_ENABLE, DACMT_ENABLE);
    RkcU(Ctx, RK817_CODEC_DTOP_DIGEN_CLKE, I2SRX_EN, 0);
    RkcW(Ctx, RK817_CODEC_DDAC_MUTE_MIXCTL, 0x01);
    RkcW(Ctx, RK817_CODEC_ADAC_CFG1,
         PWD_DACBIAS_DOWN | PWD_DACD_DOWN | PWD_DACL_DOWN | PWD_DACR_DOWN);
    RkcW(Ctx, RK817_CODEC_AHP_CFG0, 0xe0);
    RkcW(Ctx, RK817_CODEC_AHP_CP, 0x09);
    RkcW(Ctx, RK817_CODEC_ACLASSD_CFG1, 0x69);
    RkcW(Ctx, RK817_CODEC_AADC_CFG0, 0xc8);
    RkcW(Ctx, RK817_CODEC_AMIC_CFG0, 0x70);
    RkcW(Ctx, RK817_CODEC_DTOP_DIGEN_CLKE, 0x00);
    RkcW(Ctx, RK817_CODEC_APLL_CFG5, 0x01);
    RkcW(Ctx, RK817_CODEC_AREF_RTCFG1, 0x06);
}

NTSTATUS
RkcEvtD0Entry(
    _In_ WDFDEVICE Device,
    _In_ WDF_POWER_DEVICE_STATE PreviousState
    )
{
    PRKC_CONTEXT ctx = RkcGetContext(Device);
    NTSTATUS status;

    UNREFERENCED_PARAMETER(PreviousState);

    status = RkcPowerUp(ctx);
    ctx->PowerUps++;
    RKC_LOG("power-up: 0x%08X (register 0x%02X)", status, ctx->InitFailedReg);
    RkcSaveDiag(ctx);

    /*
     * As es8323: an I2C failure does not fail D0, so the device stays
     * started and the failure shows in InitStatus.
     */
    return STATUS_SUCCESS;
}

NTSTATUS
RkcEvtD0Exit(
    _In_ WDFDEVICE Device,
    _In_ WDF_POWER_DEVICE_STATE TargetState
    )
{
    PRKC_CONTEXT ctx = RkcGetContext(Device);
    NTSTATUS saved = ctx->InitStatus;
    ULONG savedReg = ctx->InitFailedReg;

    UNREFERENCED_PARAMETER(TargetState);

    RkcPowerDown(ctx);
    ctx->PowerDowns++;
    /* InitStatus reports the power-up, not this. */
    ctx->InitStatus = saved;
    ctx->InitFailedReg = savedReg;
    RkcSaveDiag(ctx);
    return STATUS_SUCCESS;
}

NTSTATUS
RkcEvtPrepareHardware(
    _In_ WDFDEVICE Device,
    _In_ WDFCMRESLIST ResourcesRaw,
    _In_ WDFCMRESLIST ResourcesTranslated
    )
{
    PRKC_CONTEXT ctx = RkcGetContext(Device);
    PCM_PARTIAL_RESOURCE_DESCRIPTOR desc;
    DECLARE_UNICODE_STRING_SIZE(path, RESOURCE_HUB_PATH_SIZE);
    WDF_OBJECT_ATTRIBUTES attr;
    WDF_IO_TARGET_OPEN_PARAMS open;
    BOOLEAN found = FALSE;
    UCHAR name = 0, ver = 0;
    ULONG count, i;
    NTSTATUS status;

    UNREFERENCED_PARAMETER(ResourcesRaw);

    count = WdfCmResourceListGetCount(ResourcesTranslated);
    for (i = 0; i < count && !found; i++) {
        desc = WdfCmResourceListGetDescriptor(ResourcesTranslated, i);
        if (desc != NULL && desc->Type == CmResourceTypeConnection &&
            desc->u.Connection.Class == CM_RESOURCE_CONNECTION_CLASS_SERIAL &&
            desc->u.Connection.Type == CM_RESOURCE_CONNECTION_TYPE_SERIAL_I2C) {
            ctx->Connection.LowPart = desc->u.Connection.IdLowPart;
            ctx->Connection.HighPart = desc->u.Connection.IdHighPart;
            found = TRUE;
        }
    }
    if (!found) {
        RKC_LOG("no I2cSerialBus in _CRS%s", "");
        return STATUS_NOT_FOUND;
    }

    status = RESOURCE_HUB_CREATE_PATH_FROM_ID(&path, ctx->Connection.LowPart,
                                              ctx->Connection.HighPart);
    if (!NT_SUCCESS(status)) {
        return status;
    }
    WDF_OBJECT_ATTRIBUTES_INIT(&attr);
    attr.ParentObject = Device;
    status = WdfIoTargetCreate(Device, &attr, &ctx->Target);
    if (!NT_SUCCESS(status)) {
        return status;
    }
    WDF_IO_TARGET_OPEN_PARAMS_INIT_OPEN_BY_NAME(&open, &path, GENERIC_READ | GENERIC_WRITE);
    status = WdfIoTargetOpen(ctx->Target, &open);
    if (!NT_SUCCESS(status)) {
        RKC_LOG("opening the I2C connection failed 0x%08X", status);
        WdfObjectDelete(ctx->Target);
        ctx->Target = NULL;
        return status;
    }

    /* Is it an RK809 or RK817? Anything else at 0x20 is left alone. */
    status = RkcRead(ctx, RK817_CHIP_NAME, &name);
    if (NT_SUCCESS(status)) {
        status = RkcRead(ctx, RK817_CHIP_VER, &ver);
    }
    ctx->ChipId = (USHORT)(((name << 8) | ver) & RK8XX_ID_MSK);
    ctx->ChipVer = (UCHAR)(ver & 0x0f);
    RKC_LOG("chip 0x%04X version %u (0x%08X)", ctx->ChipId, ctx->ChipVer, status);
    if (!NT_SUCCESS(status)) {
        return status;
    }
    if (ctx->ChipId != RK809_ID && ctx->ChipId != RK817_ID) {
        RkcSaveDiag(ctx);
        return STATUS_DEVICE_NOT_CONNECTED;
    }
    return STATUS_SUCCESS;
}

NTSTATUS
RkcEvtReleaseHardware(
    _In_ WDFDEVICE Device,
    _In_ WDFCMRESLIST ResourcesTranslated
    )
{
    PRKC_CONTEXT ctx = RkcGetContext(Device);

    UNREFERENCED_PARAMETER(ResourcesTranslated);

    if (ctx->Target != NULL) {
        WdfIoTargetClose(ctx->Target);
        WdfObjectDelete(ctx->Target);
        ctx->Target = NULL;
    }
    return STATUS_SUCCESS;
}

NTSTATUS
RkcEvtDeviceAdd(
    _In_ WDFDRIVER Driver,
    _Inout_ PWDFDEVICE_INIT DeviceInit
    )
{
    WDF_PNPPOWER_EVENT_CALLBACKS pnp;
    WDF_OBJECT_ATTRIBUTES attr;
    WDFDEVICE device;
    PRKC_CONTEXT ctx;
    NTSTATUS status;

    UNREFERENCED_PARAMETER(Driver);

    WDF_PNPPOWER_EVENT_CALLBACKS_INIT(&pnp);
    pnp.EvtDevicePrepareHardware = RkcEvtPrepareHardware;
    pnp.EvtDeviceReleaseHardware = RkcEvtReleaseHardware;
    pnp.EvtDeviceD0Entry = RkcEvtD0Entry;
    pnp.EvtDeviceD0Exit = RkcEvtD0Exit;
    WdfDeviceInitSetPnpPowerEventCallbacks(DeviceInit, &pnp);

    WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&attr, RKC_CONTEXT);
    status = WdfDeviceCreate(&DeviceInit, &attr, &device);
    if (!NT_SUCCESS(status)) {
        RKC_LOG("WdfDeviceCreate failed 0x%08X", status);
        return status;
    }
    ctx = RkcGetContext(device);
    ctx->Device = device;
    return STATUS_SUCCESS;
}

NTSTATUS
DriverEntry(
    _In_ PDRIVER_OBJECT DriverObject,
    _In_ PUNICODE_STRING RegistryPath
    )
{
    WDF_DRIVER_CONFIG config;

    WDF_DRIVER_CONFIG_INIT(&config, RkcEvtDeviceAdd);
    return WdfDriverCreate(DriverObject, RegistryPath, WDF_NO_OBJECT_ATTRIBUTES,
                           &config, WDF_NO_HANDLE);
}
