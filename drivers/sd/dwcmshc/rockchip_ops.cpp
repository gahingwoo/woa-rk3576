/*++

Copyright (c) 2024 Mario Bălănică <mariobalanica02@gmail.com>
Copyright (c) 2014, Fuzhou Rockchip Electronics Co., Ltd

SPDX-License-Identifier: MIT

Module Name:

    rockchip_ops.cpp

Abstract:

    Rockchip specific abstractions

Environment:

    Kernel mode only.

--*/

#include "precomp.h"
#pragma hdrstop


#include "trace.h"
#include "rockchip_ops.tmh"

#include "dwcmshc.h"
#include "rockchip_ops.h"
#include "rk_mshc_soc.h"

#define NUM_PHASES              360
#define BAD_PHASES_TO_SKIP      20

#define SAMPLE_PHASE_DEFAULT    0

#define RANGE_INDEX_TO_PHASE(_Index, _NumPhases) \
        DIV_CEIL((_Index) * 360, (_NumPhases))

#define PHASE_TO_RANGE_INDEX(_Phase, _NumPhases) \
        DIV_CEIL((_Phase) * (_NumPhases), 360)

//
// Defined in dwcmshc.cpp.
//
extern BOOLEAN gCrashdumpMode;

//
// The card clock and the drive/sample phases, per SoC, are in
// rk_mshc_soc.h, with where each value comes from. In short:
//
//  - RK3576 (whose BL31 does not implement the Rockchip SiP SD/MMC service
//    the RK3588 driver calls): the card clock comes from CCLK_SRC_SDMMC0 /
//    CCLK_SRC_SDIO in the CRU, programmed here directly, and the drive and
//    sample phases live in the controller's own TIMING_CON0/1 (mainline
//    dw_mmc-rockchip.c sets internal_phase for rk3576), not in CRU phase
//    clocks.
//  - RK3566/RK3568: CLK_SDMMC0/1 in the CRU (a mux over fixed taps, no
//    divider) and the phases in the CRU's SDMMCn_CON0/1.
//

#define MSHC_TIMING_CON0                0x130   // drive phase
#define MSHC_TIMING_CON1                0x134   // sample phase

static
NTSTATUS
MshcRkSetPhase(
    _In_ PMSHC_EXTENSION MshcExtension,
    _In_ BOOLEAN Sample,
    _In_ ULONG Degrees
    )
{
    ULONG Rate;
    ULONG Value;

    //
    // The card clock, i.e. the CRU rate after the fixed divide-by-two.
    //
    Rate = MshcExtension->RkCardClockHz;
    if (Rate < 1000) {
        return STATUS_INVALID_DEVICE_STATE;
    }

    //
    // Same arithmetic as mainline rockchip_mmc_set_internal_phase() and
    // clk-mmc-phase.c (RkMmcPhaseValue): the remainder as a fraction of a
    // clock period, in 60 ps delay elements, into bits [11:1] with the
    // matching write-enable bits in the upper half.
    //
    Value = RkMmcPhaseValue(Rate, Degrees);

    if ((MshcExtension->RkMshc != NULL) && (MshcExtension->RkMshc->PhasePa != 0)) {
        //
        // Phases are CRU clocks on this SoC: drive, then sample, 4 bytes
        // apart. Not mapped in crashdump mode.
        //
        if (MshcExtension->RkCruPhase == NULL) {
            return STATUS_NOT_SUPPORTED;
        }
        WRITE_REGISTER_ULONG(
            (volatile ULONG *)(MshcExtension->RkCruPhase + (Sample ? 1 : 0)),
            Value);
        return STATUS_SUCCESS;
    }

    MshcWriteRegister(
        MshcExtension,
        Sample ? MSHC_TIMING_CON1 : MSHC_TIMING_CON0,
        Value);

    return STATUS_SUCCESS;
}

_Use_decl_annotations_
NTSTATUS
MshcRockchipSetClock(
    PMSHC_EXTENSION MshcExtension,
    ULONG FrequencyKhz
    )
{
    const RK_MSHC_SOC *Soc;
    ULONG Value;
    unsigned int CardHz;

    //
    // MshcSlotInitialize refuses a controller with no table entry; this is
    // only a second line.
    //
    Soc = MshcExtension->RkMshc;
    if (Soc == NULL) {
        return STATUS_NOT_SUPPORTED;
    }

    //
    // Map the card clock select (and the CRU phase pair where the SoC has
    // one) on first use. They lie outside this device's _CRS. Not in
    // crashdump mode, where the memory manager is off limits: there the
    // clock stays where the running system left it, which is why crashdump
    // to an SD card is not supported.
    //
    if ((MshcExtension->RkCruClkSel == NULL) && !gCrashdumpMode) {
        PHYSICAL_ADDRESS CruClkSel;

        CruClkSel.QuadPart = (LONGLONG)Soc->ClkSelPa;
        MshcExtension->RkCruClkSel = (volatile ULONG *)MmMapIoSpaceEx(
            CruClkSel,
            sizeof(ULONG),
            PAGE_READWRITE | PAGE_NOCACHE);
    }

    if ((Soc->PhasePa != 0) && (MshcExtension->RkCruPhase == NULL) && !gCrashdumpMode) {
        PHYSICAL_ADDRESS CruPhase;

        CruPhase.QuadPart = (LONGLONG)Soc->PhasePa;
        MshcExtension->RkCruPhase = (volatile ULONG *)MmMapIoSpaceEx(
            CruPhase,
            2 * sizeof(ULONG),
            PAGE_READWRITE | PAGE_NOCACHE);
    }

    if (MshcExtension->RkCruClkSel == NULL) {
        MSHC_LOG_WARN(
            MshcExtension->LogHandle,
            MshcExtension,
            "CRU not mapped, clock left unchanged");
        return STATUS_NOT_SUPPORTED;
    }

    //
    // The controller sees the CRU rate divided by two. Pick the parent and
    // divider that come closest to the target without exceeding it; below
    // what the slowest setting reaches, go as low as the hardware allows
    // (RkMshcClockSelect).
    //
    Value = RkMshcClockSelect(Soc, FrequencyKhz, &CardHz);
    WRITE_REGISTER_ULONG((volatile ULONG *)MshcExtension->RkCruClkSel, Value);

    MshcExtension->RkCardClockHz = CardHz;

    //
    // Never faster than asked, so the controller's own divider stays at
    // bypass, as it does on RK3588 after a successful SiP call.
    //
    MshcExtension->Capabilities.BaseClockFrequencyKhz = FrequencyKhz;

    MSHC_LOG_INFO(
        MshcExtension->LogHandle,
        MshcExtension,
        "Card clock %u kHz asked, %u Hz set (clock select 0x%08X)",
        FrequencyKhz,
        MshcExtension->RkCardClockHz,
        Value);

    if (FrequencyKhz <= 400) {
        (VOID)MshcRkSetPhase(MshcExtension, TRUE, SAMPLE_PHASE_DEFAULT);
    }

    (VOID)MshcRkSetPhase(MshcExtension, FALSE, (FrequencyKhz >= 100000) ? 180 : 90);

    return STATUS_SUCCESS;
}

_Use_decl_annotations_
NTSTATUS
MshcRockchipSetVoltage(
    PMSHC_EXTENSION MshcExtension,
    SDPORT_BUS_VOLTAGE Voltage
    )
{
    UNREFERENCED_PARAMETER(MshcExtension);
    UNREFERENCED_PARAMETER(Voltage);

    //
    // vmmc is vcc_3v3_s3 on both RK3576 boards: fixed and always on. There is
    // no external supply the OS can switch, so report card power control as
    // unsupported. The controller's own PWREN is handled by the caller.
    //
    return STATUS_NOT_SUPPORTED;
}

_Use_decl_annotations_
NTSTATUS
MshcRockchipSetSignalingVoltage(
    PMSHC_EXTENSION MshcExtension,
    SDPORT_SIGNALING_VOLTAGE Voltage
    )
{
    UNREFERENCED_PARAMETER(MshcExtension);

    //
    // vqmmc (vccio_sd_s0, an RK806 LDO) stays at 3.3 V: nothing reachable from
    // here can reprogram the PMIC. The firmware publishes "no-1-8-v" so that
    // 1.8 V is never offered; refuse it outright if it is asked for anyway.
    //
    return (Voltage == SdSignalingVoltage33) ? STATUS_SUCCESS : STATUS_NOT_SUPPORTED;
}

VOID
MshcRockchipCleanup(
    _In_ PMSHC_EXTENSION MshcExtension
    )
{
    if (MshcExtension->RkCruClkSel != NULL) {
        MmUnmapIoSpace((PVOID)MshcExtension->RkCruClkSel, sizeof(ULONG));
        MshcExtension->RkCruClkSel = NULL;
    }
    if (MshcExtension->RkCruPhase != NULL) {
        MmUnmapIoSpace((PVOID)MshcExtension->RkCruPhase, 2 * sizeof(ULONG));
        MshcExtension->RkCruPhase = NULL;
    }
}

NTSTATUS
MshcRockchipExecuteTuning(
    _In_ PMSHC_EXTENSION MshcExtension
    )
{
    NTSTATUS Status;
    ULONG Index;
    BOOLEAN CurrentTuneCmdOk;
    BOOLEAN PreviousTuneCmdOk;
    BOOLEAN FirstTuneCmdOk;
    ULONG RangeCount;
    LONG LongestRangeLength;
    LONG LongestRange;
    LONG MiddlePhase;

    struct {
        LONG Start;
        LONG End;
    } Ranges[NUM_PHASES / 2 + 1] = { 0 };

    PreviousTuneCmdOk = FALSE;
    FirstTuneCmdOk = FALSE;
    RangeCount = 0;
    LongestRangeLength = -1;
    LongestRange = -1;

    //
    // Try each phase and extract good ranges.
    //
    for (Index = 0; Index < NUM_PHASES;) {
        Status = MshcRkSetPhase(
            MshcExtension,
            TRUE,
            RANGE_INDEX_TO_PHASE(Index, NUM_PHASES));

        if (!NT_SUCCESS(Status)) {
            MSHC_LOG_WARN(
                MshcExtension->LogHandle,
                MshcExtension,
                "Failed to set sample phase to %d. Status=%!STATUS!",
                RANGE_INDEX_TO_PHASE(Index, NUM_PHASES),
                Status);
        } else {
            Status = MshcSendTuningCommand(MshcExtension);
        }
        CurrentTuneCmdOk = NT_SUCCESS(Status);

        if (Index == 0) {
            FirstTuneCmdOk = CurrentTuneCmdOk;
        }

        if (CurrentTuneCmdOk) {
            if (!PreviousTuneCmdOk) {
                RangeCount++;
                Ranges[RangeCount - 1].Start = Index;
            }
            Ranges[RangeCount - 1].End = Index;
            Index++;
        } else if (Index == NUM_PHASES - 1) {
            // No extra skipping rules if we're at the end.
            Index++;
        } else {
            //
            // No need to check too close to an invalid one since testing
            // bad phases is slow. Skip a few degrees.
            //
            Index += PHASE_TO_RANGE_INDEX(BAD_PHASES_TO_SKIP, NUM_PHASES);

            // Don't skip too far.
            if (Index >= NUM_PHASES) {
                Index = NUM_PHASES - 1;
            }
        }

        PreviousTuneCmdOk = CurrentTuneCmdOk;
    }

    if (RangeCount == 0) {
        MSHC_LOG_ERROR(
            MshcExtension->LogHandle,
            MshcExtension,
            "All phases bad!");

        return STATUS_IO_DEVICE_ERROR;
    }

    // Wrap around case (e.g. 340 - 12 degrees), merge the end points.
    if ((RangeCount > 1) && FirstTuneCmdOk && CurrentTuneCmdOk) {
        Ranges[0].Start = Ranges[RangeCount - 1].Start;
        RangeCount--;
    }

    if ((Ranges[0].Start == 0) && (Ranges[0].End == NUM_PHASES - 1)) {
        MSHC_LOG_INFO(
            MshcExtension->LogHandle,
            MshcExtension,
            "All phases good - using default phase %d",
            SAMPLE_PHASE_DEFAULT);

        Status = MshcRkSetPhase(
            MshcExtension,
            TRUE,
            SAMPLE_PHASE_DEFAULT);

        if (!NT_SUCCESS(Status)) {
            MSHC_LOG_WARN(
                MshcExtension->LogHandle,
                MshcExtension,
                "Failed to set sample phase to %d. Status=%!STATUS!",
                SAMPLE_PHASE_DEFAULT,
                Status);
        }

        return STATUS_SUCCESS;
    }

    //
    // Find the longest range.
    //
    for (Index = 0; Index < RangeCount; Index++) {
        LONG Length = (Ranges[Index].End - Ranges[Index].Start + 1);

        if (Length < 0) {
            Length += NUM_PHASES;
        }

        if (LongestRangeLength < Length) {
            LongestRangeLength = Length;
            LongestRange = Index;
        }

        MSHC_LOG_INFO(
            MshcExtension->LogHandle,
            MshcExtension,
            "Good phase range %d-%d (Length=%d)",
            RANGE_INDEX_TO_PHASE(Ranges[Index].Start, NUM_PHASES),
            RANGE_INDEX_TO_PHASE(Ranges[Index].End, NUM_PHASES),
            Length);
    }

    MSHC_LOG_INFO(
        MshcExtension->LogHandle,
        MshcExtension,
        "Best phase range %d-%d (Length=%d)",
        RANGE_INDEX_TO_PHASE(Ranges[LongestRange].Start, NUM_PHASES),
        RANGE_INDEX_TO_PHASE(Ranges[LongestRange].End, NUM_PHASES),
        LongestRangeLength);

    // Sampling point should be in the middle of a good range.
    MiddlePhase = Ranges[LongestRange].Start + LongestRangeLength / 2;
    MiddlePhase %= NUM_PHASES;

    MSHC_LOG_INFO(
        MshcExtension->LogHandle,
        MshcExtension,
        "Successfully tuned phase to %d",
        RANGE_INDEX_TO_PHASE(MiddlePhase, NUM_PHASES));

    Status = MshcRkSetPhase(
        MshcExtension,
        TRUE,
        RANGE_INDEX_TO_PHASE(MiddlePhase, NUM_PHASES));

    if (!NT_SUCCESS(Status)) {
        MSHC_LOG_WARN(
            MshcExtension->LogHandle,
            MshcExtension,
            "Failed to set sample phase to %d. Status=%!STATUS!",
            RANGE_INDEX_TO_PHASE(MiddlePhase, NUM_PHASES),
            Status);
    }

    return STATUS_SUCCESS;
}
