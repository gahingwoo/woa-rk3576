#include "precomp.h"
#include "device.h"
#include "rxqueue.h"
#include "txqueue.h"
#include "queue_common.h"
#include "registers.h"
#include "trace.h"
#include "dwc_eqos_perf_data.h"

#define CTRPP_VERIFY_COUNTER_SIZES 1
#if DWC_EQOS_NETCX20
// The ctrpp helpers register with PCW_CURRENT_VERSION, which the 26100 WDK
// makes PCW_VERSION_2 (20348 and later). Windows 10 19041's PcwRegister takes
// only PCW_VERSION_1 and fails anything else with STATUS_INVALID_PARAMETER_2.
#undef PCW_CURRENT_VERSION
#define PCW_CURRENT_VERSION PCW_VERSION_1
#endif
#include <dwc_eqos_perf.h>

#include <acpiutil.hpp>
#include <bcrypt.h>
#include <rk_soc_km.h>
#include "rk_eqos_soc.h"

/*
Lifecycle:

PrepareHardware     ReleaseHardware
D0Entry             D0Exit
(InterruptEnable)   (InterruptDisable)
CreateRxQueue       DestroyCallback
CreateTxQueue       DestroyCallback
(PacketQueueStart)  (PacketQueueCancel, PacketQueueStop)
(DisarmWake)        (ArmWake)
*/

static auto constexpr DefaultCsrRate = 125'000'000u;
static auto constexpr BusBytes = 8u;
static auto constexpr QueuesSupported = 1u; // TODO: Support multiple queues?
static auto constexpr InterruptLinkStatus = 0x80000000u;
static auto constexpr InterruptChannel0StatusMask = ~InterruptLinkStatus;
static UINT16 constexpr JumboPacketMin = 1514u;
static UINT16 constexpr JumboPacketMax = 9014u;

// D637828D-556C-4829-966A-237072F00FF1
static GUID constexpr DsmGuid = { 0xD637828D, 0x556C, 0x4829, 0x96, 0x6A, 0x23, 0x70, 0x72, 0xF0, 0x0F, 0xF1 };
static auto constexpr DsmSetTxClockRevision = 0u;
static auto constexpr DsmSetTxClockIndex = 1u;

// Updated by DevicePerfRegister/DevicePerfUnregister.
static WDFWAITLOCK g_devicesLock = nullptr; // Guards g_devices.
static WDFCOLLECTION g_devices = nullptr;   // Guarded by g_devicesLock.
// The ctrpp Unregister helpers hand PcwUnregister whatever the Register
// helper left in the registration handle, and PcwUnregister(nullptr)
// faults (19041: pcw.sys+0xc090, ldr x0, [x20, #0x20]):
// unregister only what registered.
static bool g_perfMacRegistered = false;
static bool g_perfDebugRegistered = false;

enum InterruptsWanted : UCHAR
{
    InterruptsNone  = 0,
    InterruptsState = 1 << 0, // mac.LinkStatus, ch0.AbnormalInterruptSummary, ch0.FatalBusError
    InterruptsRx    = 1 << 1, // ch0.Rx
    InterruptsTx    = 1 << 2, // ch0.Tx
    InterruptsAll   = static_cast<InterruptsWanted>(-1),
};
DEFINE_ENUM_FLAG_OPERATORS(InterruptsWanted);

struct DeviceContext
{
    // Const after initialization.

    MacRegisters* regs;
    NETADAPTER adapter;
    WDFSPINLOCK queueLock;
    WDFWORKITEM updateLinkStateWorkItem;
    DEVICE_OBJECT* devicePdo;
    WDFINTERRUPT interrupt;
    WDFDMAENABLER dma;
    UINT32 perfCounterDeviceId; // = (regs physical address) >> 4
    MacHwFeature0_t feature0;
    MacHwFeature1_t feature1;
    MacHwFeature2_t feature2;
    MacHwFeature3_t feature3;
    UINT8 permanentMacAddress[ETHERNET_LENGTH_OF_ADDRESS];
    UINT8 currentMacAddress[ETHERNET_LENGTH_OF_ADDRESS];
    DeviceConfig config;

    // Which SoC (rk_eqos_soc.h), or nullptr for a GMAC in no entry, which is
    // driven as on RK3576: TX clock through the _DSM, nothing outside the
    // controller's registers. On SoCs whose entry says so: the CRU mux of the
    // RGMII speed clock, and the GRF CON0/CON1 pair of this GMAC (mapped only
    // when the _DSD gives the delays).
    UINT64 regsPhysical;
    RK_EQOS_SOC const* soc;
    ULONG volatile* cruSpeedClk;
    ULONG volatile* grfCon;
    bool haveRgmiiDelays;
    UINT32 rgmiiTxDelay;
    UINT32 rgmiiRxDelay;

    // Mutable.

    ChannelStatus_t interruptStatus;    // Channel0 + InterruptLinkStatus. Interlocked update.
    char updateLinkStateBusy;           // 0 = idle, 1 = busy. Interlocked update.

    InterruptsWanted interruptsWanted;  // Guarded by interrupt lock.
    NETPACKETQUEUE rxQueue;             // Guarded by queueLock.
    NETPACKETQUEUE txQueue;             // Guarded by queueLock.
#if DWC_EQOS_NETCX20
    UINT32 packetFilter20;              // NET_PACKET_FILTER_FLAGS from NetAdapterCx 2.0.
    PHYSICAL_ADDRESS maxPhysicalAddress20;
    RxPool20 rxPool20;                  // Driver-managed receive buffers (rxqueue.cpp).
    TxBounce20 txBounce20;              // Transmit copies (txqueue.cpp).
#endif

    // Diagnostics/statistics.

    UINT32 isrHandled; // Updated only in ISR.
    UINT32 isrIgnored; // Updated only in ISR.
    UINT32 dpcLinkState; // Updated only in DPC.
    UINT32 dpcRx; // Updated only in DPC.
    UINT32 dpcTx; // Updated only in DPC.
    UINT32 dpcAbnormalStatus; // Updated only in DPC.
    UINT32 dpcFatalBusError; // Updated only in DPC.
    UINT32 rxOwnDescriptors; // Updated only during RxQueueAdvance.
    UINT32 rxDoneFragments; // Updated only during RxQueueAdvance.
    UINT32 txDoneFragments; // Updated only during TxQueueAdvance.
#if DWC_EQOS_NETCX20
    UINT32 rxStarvedKicks; // Advances asked for by AdapterReturnRxBuffer20, under queueLock.
#endif
};
WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(DeviceContext, DeviceGetContext)

#if DWC_EQOS_NETCX20
RxPool20*
DeviceGetRxPool20(_In_ DeviceContext* context)
{
    return &context->rxPool20;
}

PHYSICAL_ADDRESS
DeviceGetMaxPhysicalAddress(_In_ DeviceContext* context)
{
    return context->maxPhysicalAddress20;
}

TxBounce20*
DeviceGetTxBounce20(_In_ DeviceContext* context)
{
    return &context->txBounce20;
}
#endif

struct AdapterContext
{
    WDFDEVICE device;
};
WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(AdapterContext, AdapterGetContext)

static void
SetOneMacAddress(_Inout_ MacRegisters* regs, unsigned index, _In_reads_(6) UINT8 const* addr, bool enable)
{
    // PASSIVE_LEVEL, nonpaged (resume path)
    MacAddressRegisters addrRegs = {};
    addrRegs.Low.Addr0 = addr[0];
    addrRegs.Low.Addr1 = addr[1];
    addrRegs.Low.Addr2 = addr[2];
    addrRegs.Low.Addr3 = addr[3];
    addrRegs.High.Addr4 = addr[4];
    addrRegs.High.Addr5 = addr[5];
    addrRegs.High.AddressEnable = enable;

    Write32(&regs->Mac_Address[index].High, addrRegs.High);
    Write32(&regs->Mac_Address[index].Low, addrRegs.Low);

    TraceEntryExit(SetOneMacAddress, LEVEL_VERBOSE,
        TraceLoggingUInt32(index),
        TraceLoggingHexInt32(addrRegs.High.Value32, "MacHi"),
        TraceLoggingHexInt32(addrRegs.Low.Value32, "MacLo"));
}

// Perform a software reset, then set mac address 0 to the specified value.
// Returns either STATUS_SUCCESS or STATUS_TIMEOUT.
_IRQL_requires_(PASSIVE_LEVEL)
__declspec(code_seg("PAGE"))
static NTSTATUS
DeviceReset(_Inout_ MacRegisters* regs, _In_reads_(6) UINT8 const* mac0)
{
    // PASSIVE_LEVEL
    PAGED_CODE();

    Write32(&regs->Dma_Mode, 1); // Software reset.

    // This loop counted down from 0 (retry -= 1), so it gave up only after
    // 2^32 - 1000 polls of 20 us, about a day: a reset that does not finish
    // (the SWR needs every MAC clock domain running, the PHY's RX clock
    // included) hung PrepareHardware and with it the PnP thread instead of
    // failing the start. Both builds count up; the Windows 10 build also
    // says how long the reset took on the debugger.
    for (unsigned retry = 0; retry != 1000; retry += 1)
    {
        KeStallExecutionProcessor(20);
        auto const dmaMode = Read32(&regs->Dma_Mode);
        if (0 == (dmaMode & 1))
        {
            SetOneMacAddress(regs, 0, mac0, true);
            TraceEntryExit(DeviceReset, LEVEL_INFO,
                TraceLoggingUInt32(retry));
#if DWC_EQOS_NETCX20
            DbgPrintEx(DPFLTR_IHVNETWORK_ID, DPFLTR_ERROR_LEVEL,
                "dwc_eqos: software reset done after %u polls\n", retry + 1);
#endif
            return STATUS_SUCCESS;
        }
    }

    TraceWrite("DeviceReset-timeout", LEVEL_ERROR);
#if DWC_EQOS_NETCX20
    DbgPrintEx(DPFLTR_IHVNETWORK_ID, DPFLTR_ERROR_LEVEL,
        "dwc_eqos: software reset did not finish in 20 ms (DMA_Mode 0x%08x, MAC_Debug 0x%08x)\n",
        Read32(&regs->Dma_Mode), Read32(&regs->Mac_Debug));
#endif
    return STATUS_TIMEOUT;
}

#if DWC_EQOS_NETCX20

// Read-only MDIO access for the debugger dump below; the driver never
// configures the PHY (the firmware does). CR 4 = CSR clock / 102, under
// 2.5 MHz MDC for any CSR clock up to 250 MHz. Returns -1 on a timeout.
_IRQL_requires_max_(PASSIVE_LEVEL)
static int
DeviceMdioRead20(_Inout_ MacRegisters* regs, unsigned phy, unsigned reg)
{
    for (unsigned i = 0; Read32(&regs->Mac_Mdio_Address) & 1u; i += 1)
    {
        if (i == 1000)
        {
            return -1;
        }
        KeStallExecutionProcessor(10);
    }

    Write32(&regs->Mac_Mdio_Address,
        ULONG((phy & 0x1Fu) << 21 | (reg & 0x1Fu) << 16 | 4u << 8 | 3u << 2 | 1u));

    for (unsigned i = 0; i != 1000; i += 1)
    {
        KeStallExecutionProcessor(10);
        if (0 == (Read32(&regs->Mac_Mdio_Address) & 1u))
        {
            return static_cast<int>(Read32(&regs->Mac_Mdio_Data) & 0xFFFFu);
        }
    }

    return -1;
}

// What the MAC and the PHY look like at a PnP or power transition, on the
// debugger: an in-session disable/enable lost the network, and the trace
// has to say whether the link, the reset, the MAC address or the data path
// is what differs from a cold start. PHY address 1 (YT8531 on CM5-IO);
// 0x11 is the YT8531 specific status (bit 10 real-time link).
_IRQL_requires_max_(PASSIVE_LEVEL)
static void
DeviceDump20(_In_ DeviceContext const* context, _In_z_ char const* where)
{
    auto const regs = context->regs;
    if (regs == nullptr)
    {
        return;
    }

    auto const mac0hi = Read32(&regs->Mac_Address[0].High);
    auto const mac0lo = Read32(&regs->Mac_Address[0].Low);
    DbgPrintEx(DPFLTR_IHVNETWORK_ID, DPFLTR_ERROR_LEVEL,
        "dwc_eqos: %s: PHYIF 0x%08x MACCFG 0x%08x PKTFLT 0x%08x DMAMODE 0x%08x MACDBG 0x%08x "
        "CH0 ctl 0x%08x tx 0x%08x rx 0x%08x st 0x%08x dbg 0x%08x MAC0 %08x:%08x\n",
        where,
        Read32(&regs->Mac_PhyIf_Control_Status).Value32,
        Read32(&regs->Mac_Configuration).Value32,
        Read32(&regs->Mac_Packet_Filter).Value32,
        Read32(&regs->Dma_Mode),
        Read32(&regs->Mac_Debug),
        Read32(&regs->Dma_Ch[0].Control).Value32,
        Read32(&regs->Dma_Ch[0].Tx_Control).Value32,
        Read32(&regs->Dma_Ch[0].Rx_Control).Value32,
        Read32(&regs->Dma_Ch[0].Status).Value32,
        Read32(&regs->Dma_Debug_Status0),
        mac0hi.Value32, mac0lo.Value32);

    DbgPrintEx(DPFLTR_IHVNETWORK_ID, DPFLTR_ERROR_LEVEL,
        "dwc_eqos: %s: PHY1 BMCR 0x%04x BMSR 0x%04x STAT 0x%04x; isr %u/%u ignored, dpc link %u rx %u tx %u abn %u fbe %u, "
        "rx frags %u, tx frags %u, starved kicks %u, filter 0x%x\n",
        where,
        DeviceMdioRead20(regs, 1, 0),
        DeviceMdioRead20(regs, 1, 1),
        DeviceMdioRead20(regs, 1, 0x11),
        context->isrHandled, context->isrIgnored,
        context->dpcLinkState, context->dpcRx, context->dpcTx,
        context->dpcAbnormalStatus, context->dpcFatalBusError,
        context->rxDoneFragments, context->txDoneFragments,
        context->rxStarvedKicks,
        context->packetFilter20);
}

#endif // DWC_EQOS_NETCX20

_IRQL_requires_max_(PASSIVE_LEVEL)
static void
UpdateLinkState(_In_ DeviceContext const* context)
{
    // PASSIVE_LEVEL, nonpaged (resume path)
    auto const controlStatus = Read32(&context->regs->Mac_PhyIf_Control_Status); // Clears LinkStatus interrupt.
    auto const oldConfig = Read32(&context->regs->Mac_Configuration);
    auto newConfig = oldConfig;
    newConfig.FullDuplex = controlStatus.FullDuplex;

    UINT32 clockVal;
    UINT32 speed;
    switch (controlStatus.Speed)
    {
    case PhyIfSpeed_2_5M:
        speed = 10'000'000u;
        clockVal = 10;
        newConfig.PortSelectSpeed = PortSelectSpeed_10M;
        break;
    case PhyIfSpeed_25M:
        speed = 100'000'000u;
        clockVal = 100;
        newConfig.PortSelectSpeed = PortSelectSpeed_100M;
        break;
    case PhyIfSpeed_125M:
        speed = 1'000'000'000u;
        clockVal = 1000;
        newConfig.PortSelectSpeed = PortSelectSpeed_1000M;
        break;
    default:
        speed = 0;
        clockVal = 1000;
        break;
    }

    ACPI_EVAL_OUTPUT_BUFFER UNALIGNED* returnBufferPtr = nullptr;
    ACPI_METHOD_ARGUMENT clockArg = {};
    ACPI_METHOD_SET_ARGUMENT_INTEGER((&clockArg), clockVal);
    NTSTATUS status = AcpiExecuteDsmFunction(
        context->devicePdo,
        &DsmGuid,
        DsmSetTxClockRevision,
        DsmSetTxClockIndex,
        &clockArg,
        sizeof(clockArg),
        &returnBufferPtr);
    if (returnBufferPtr != nullptr)
    {
        ExFreePoolWithTag(returnBufferPtr, ACPI_TAG_EVAL_OUTPUT_BUFFER);
    }
    if (!NT_SUCCESS(status) && context->cruSpeedClk != nullptr)
    {
        // A firmware with no TX clock _DSM, on a SoC whose table entry has
        // the clock (RK3566): the RGMII speed clock mux in the CRU, as
        // mainline rk_set_clk_mac_speed sets it.
        WRITE_REGISTER_ULONG(context->cruSpeedClk, RkEqosSpeedClkValue(context->soc, clockVal));
        TraceWrite("UpdateLinkState-SetTxClock-cru", LEVEL_INFO,
            TraceLoggingNTStatus(status, "dsmStatus"));
        status = STATUS_SUCCESS;
    }
    if (!NT_SUCCESS(status))
    {
        TraceWrite("UpdateLinkState-SetTxClock", LEVEL_WARNING,
            TraceLoggingNTStatus(status));
    }

    if (oldConfig.Value32 != newConfig.Value32)
    {
        Write32(&context->regs->Mac_Configuration, newConfig);
    }

    NET_ADAPTER_LINK_STATE linkState;
    NET_ADAPTER_LINK_STATE_INIT(
        &linkState,
        speed,
        controlStatus.LinkUp ? MediaConnectStateConnected : MediaConnectStateDisconnected,
        controlStatus.FullDuplex ? MediaDuplexStateFull : MediaDuplexStateHalf,
        NetAdapterPauseFunctionTypeUnsupported, // TODO: Pause functions?
        NetAdapterAutoNegotiationFlagXmitLinkSpeedAutoNegotiated |
        NetAdapterAutoNegotiationFlagRcvLinkSpeedautoNegotiated |
        NetAdapterAutoNegotiationFlagDuplexAutoNegotiated);
    NetAdapterSetLinkState(context->adapter, &linkState);

#if DWC_EQOS_NETCX20
    DbgPrintEx(DPFLTR_IHVNETWORK_ID, DPFLTR_ERROR_LEVEL,
        "dwc_eqos: link %s, %u Mbit/s %s duplex (PHYIF 0x%08x, MACCFG 0x%08x -> 0x%08x, TX clock _DSM 0x%08x)\n",
        controlStatus.LinkUp ? "up" : "down", speed / 1'000'000u, controlStatus.FullDuplex ? "full" : "half",
        controlStatus.Value32, oldConfig.Value32, newConfig.Value32, status);
#endif

    TraceEntryExit(UpdateLinkState, LEVEL_INFO,
        TraceLoggingHexInt32(controlStatus.Value32, "PhyIfControlStatus"),
        TraceLoggingHexInt32(oldConfig.Value32, "OldMacConfig"),
        TraceLoggingHexInt32(newConfig.Value32, "NewMacConfig"));
}

// Cleared by reading Mac_PhyIf_Control_Status.
_IRQL_requires_max_(HIGH_LEVEL)
static MacInterruptEnable_t
MakeMacInterruptEnable(InterruptsWanted wanted)
{
    // HIGH_LEVEL
    MacInterruptEnable_t interruptEnable = {};
    interruptEnable.LinkStatus = 0 != (wanted & InterruptsState);
    return interruptEnable;
}

// Cleared by writing Channel.Status.
_IRQL_requires_max_(HIGH_LEVEL)
static ChannelInterruptEnable_t
MakeChannelInterruptEnable(InterruptsWanted wanted)
{
    // HIGH_LEVEL
    ChannelInterruptEnable_t interruptEnable = {};
    interruptEnable.Rx = 0 != (wanted & InterruptsRx);
    interruptEnable.Tx = 0 != (wanted & InterruptsTx);
    interruptEnable.NormalInterruptSummary = 1;
    interruptEnable.FatalBusError = 0 != (wanted & InterruptsState);
    interruptEnable.AbnormalInterruptSummary = 0 != (wanted & InterruptsState);
    return interruptEnable;
}

_IRQL_requires_max_(HIGH_LEVEL)
static void
DeviceInterruptSet_Locked(_Inout_ MacRegisters* regs, InterruptsWanted wanted)
{
    // HIGH_LEVEL
    Write32(&regs->Mac_Interrupt_Enable, MakeMacInterruptEnable(wanted));
    Write32(&regs->Dma_Ch[0].Interrupt_Enable, MakeChannelInterruptEnable(wanted));
}

_IRQL_requires_max_(DISPATCH_LEVEL)
static void
DeviceInterruptEnable(_Inout_ DeviceContext* context, InterruptsWanted bitsToEnable)
{
    // DISPATCH_LEVEL

    WdfInterruptAcquireLock(context->interrupt); // DISPATCH_LEVEL --> HIGH_LEVEL
    auto const oldWanted = context->interruptsWanted;
    auto const newWanted = static_cast<InterruptsWanted>(oldWanted | bitsToEnable);
    if (oldWanted != newWanted)
    {
        context->interruptsWanted = newWanted;
        DeviceInterruptSet_Locked(context->regs, newWanted);
    }
    WdfInterruptReleaseLock(context->interrupt); // HIGH_LEVEL --> DISPATCH_LEVEL

    if (oldWanted != newWanted)
    {
        TraceEntryExit(DeviceInterruptEnable, LEVEL_VERBOSE,
            TraceLoggingHexInt32(oldWanted, "old"),
            TraceLoggingHexInt32(newWanted, "new"));
    }
}

_IRQL_requires_max_(DISPATCH_LEVEL)
static void
DeviceInterruptDisable(_Inout_ DeviceContext* context, InterruptsWanted bitsToDisable)
{
    // DISPATCH_LEVEL

    WdfInterruptAcquireLock(context->interrupt); // DISPATCH_LEVEL --> HIGH_LEVEL
    auto const oldWanted = context->interruptsWanted;
    auto const newWanted = static_cast<InterruptsWanted>(oldWanted & ~bitsToDisable);
    if (oldWanted != newWanted)
    {
        context->interruptsWanted = newWanted;
        DeviceInterruptSet_Locked(context->regs, newWanted);
    }
    WdfInterruptReleaseLock(context->interrupt); // HIGH_LEVEL --> DISPATCH_LEVEL

    if (oldWanted != newWanted)
    {
        TraceWrite("DeviceInterruptDisable", LEVEL_VERBOSE,
            TraceLoggingHexInt32(oldWanted, "old"),
            TraceLoggingHexInt32(newWanted, "new"));
    }
}

static EVT_WDF_INTERRUPT_ISR DeviceInterruptIsr;
static BOOLEAN
DeviceInterruptIsr(
    _In_ WDFINTERRUPT interrupt,
    _In_ ULONG messageId)
{
    // HIGH_LEVEL
    UNREFERENCED_PARAMETER(messageId);
    auto const context = DeviceGetContext(WdfInterruptGetDevice(interrupt));
    auto const regs = context->regs;

    ChannelStatus_t newInterruptStatus = {};

    auto const mac = Read32(&regs->Mac_Interrupt_Status);
    if (mac.LinkStatus)
    {
        newInterruptStatus.Value32 |= InterruptLinkStatus;
        (void)Read32(&regs->Mac_PhyIf_Control_Status); // Clears interrupt status.
    }

    auto const channel0 = Read32(&regs->Dma_Ch[0].Status);
    newInterruptStatus.Value32 |= channel0.Value32 & InterruptChannel0StatusMask;

    if (newInterruptStatus.Value32 != 0)
    {
        Write32(&regs->Dma_Ch[0].Status, channel0); // Clears Dma_Ch0.Status.

        // Disable interrupts until DPC runs.
        DeviceInterruptSet_Locked(regs, InterruptsNone); // Interrupt lock is already held.

        if (newInterruptStatus.Rx)
        {
            context->interruptsWanted &= ~InterruptsRx;
        }

        if (newInterruptStatus.Tx)
        {
            context->interruptsWanted &= ~InterruptsTx;
        }

        static_assert(sizeof(long) == sizeof(context->interruptStatus));
        InterlockedOrNoFence(reinterpret_cast<long*>(&context->interruptStatus), newInterruptStatus.Value32);
        WdfInterruptQueueDpcForIsr(interrupt);

        context->isrHandled += 1;
        return true;
    }

    context->isrIgnored += 1;
    return false;
}

static EVT_WDF_INTERRUPT_DPC DeviceInterruptDpc;
static void
DeviceInterruptDpc(
    _In_ WDFINTERRUPT interrupt,
    _In_ WDFOBJECT associatedObject)
{
    // DISPATCH_LEVEL
    UNREFERENCED_PARAMETER(interrupt);
    auto const context = DeviceGetContext(associatedObject);
    NT_ASSERT(context->interrupt == interrupt);

    for (;;)
    {
        static_assert(sizeof(long) == sizeof(context->interruptStatus));
        auto const newInterruptStatus =
            ChannelStatus_t(InterlockedExchangeNoFence(reinterpret_cast<long*>(&context->interruptStatus), 0));
        if (newInterruptStatus.Value32 == 0)
        {
            break;
        }

        if (newInterruptStatus.Value32 & InterruptLinkStatus)
        {
            context->dpcLinkState += 1;
            Read32(&context->regs->Mac_PhyIf_Control_Status); // Clears LinkStatus interrupt.
            WdfWorkItemEnqueue(context->updateLinkStateWorkItem);
        }

        if (newInterruptStatus.Rx || newInterruptStatus.Tx)
        {
            WdfSpinLockAcquire(context->queueLock);

            auto const rxQueue = context->rxQueue;
            if (rxQueue && newInterruptStatus.Rx)
            {
                context->dpcRx += 1;
                NetRxQueueNotifyMoreReceivedPacketsAvailable(rxQueue);
                context->rxQueue = nullptr;
            }

            auto const txQueue = context->txQueue;
            if (txQueue && newInterruptStatus.Tx)
            {
                context->dpcTx += 1;
                NetTxQueueNotifyMoreCompletedPacketsAvailable(txQueue);
                context->txQueue = nullptr;
            }

            WdfSpinLockRelease(context->queueLock);
        }

        if (newInterruptStatus.AbnormalInterruptSummary || newInterruptStatus.FatalBusError)
        {
            // TODO - error recovery?
            context->dpcAbnormalStatus += newInterruptStatus.AbnormalInterruptSummary;
            context->dpcFatalBusError += newInterruptStatus.FatalBusError;
            TraceWrite("DeviceInterruptDpc-ERROR", LEVEL_ERROR,
                TraceLoggingHexInt32(newInterruptStatus.Value32, "status"));
        }
        else
        {
            TraceWrite("DeviceInterruptDpc", LEVEL_VERBOSE,
                TraceLoggingHexInt32(newInterruptStatus.Value32, "status"));
        }

        // Enable interrupts if disabled by ISR.
        WdfInterruptAcquireLock(context->interrupt); // DISPATCH_LEVEL --> HIGH_LEVEL
        if (context->interruptsWanted != InterruptsNone)
        {
            DeviceInterruptSet_Locked(context->regs, context->interruptsWanted);
        }
        WdfInterruptReleaseLock(context->interrupt); // HIGH_LEVEL --> DISPATCH_LEVEL
    }
}

static EVT_WDF_WORKITEM DeviceLinkStateWorkItem;
static void
DeviceLinkStateWorkItem(
    _In_ WDFWORKITEM workItem)
{
    // PASSIVE_LEVEL, nonpaged (resume path)
    auto const context = DeviceGetContext(WdfWorkItemGetParentObject(workItem));
    NT_ASSERT(context->updateLinkStateWorkItem == workItem);
    if (0 == InterlockedExchangeNoFence8(&context->updateLinkStateBusy, 1))
    {
        UpdateLinkState(context);
        InterlockedExchangeNoFence8(&context->updateLinkStateBusy, 0);
    }
}

static EVT_NET_ADAPTER_CREATE_TXQUEUE AdapterCreateTxQueue;
static NTSTATUS
AdapterCreateTxQueue(
    _In_ NETADAPTER adapter,
    _Inout_ NETTXQUEUE_INIT* queueInit)
{
    // PASSIVE_LEVEL, nonpaged (resume path)
    auto const context = DeviceGetContext(AdapterGetContext(adapter)->device);
    NT_ASSERT(context->txQueue == nullptr);
    return TxQueueCreate(
        context,
        context->config,
        queueInit,
        context->dma,
        &context->regs->Dma_Ch[0],
        &context->regs->Mtl_Q[0]);
}

static EVT_NET_ADAPTER_CREATE_RXQUEUE AdapterCreateRxQueue;
static NTSTATUS
AdapterCreateRxQueue(
    _In_ NETADAPTER adapter,
    _Inout_ NETRXQUEUE_INIT* queueInit)
{
    // PASSIVE_LEVEL, nonpaged (resume path)
    auto const context = DeviceGetContext(AdapterGetContext(adapter)->device);
    NT_ASSERT(context->rxQueue == nullptr);
    return RxQueueCreate(
        context,
        context->config,
        queueInit,
        context->dma,
        &context->regs->Dma_Ch[0]);
}

#if DWC_EQOS_NETCX20

// NetAdapterCx 2.0 (Windows 10 19041 to 19045) answers
// OID_GEN_CURRENT_PACKET_FILTER with STATUS_NOT_SUPPORTED unless the driver
// declared packet filter capabilities, and tcpip then fails to bind
// (Tcpip event 4207). Its translator handles that OID itself, so no driver
// hook sees it. The declarations exist, NetAdapterSetPacketFilterCapabilities
// and NetAdapterSetMulticastCapabilities, but only in the preview part of
// the 2.0 function table that the public headers and stub library leave
// out (index 82 and 83 of the 100 entries in NetAdapterCx 10.0.19041.x,
// from its public symbols). Find that table in NetAdapterCx.sys by the 75
// public entries the stub was given, check its header, and take the two
// from it. If anything does not match, nothing is called and the adapter
// works as before, without a packet filter.

typedef UINT32 NET20_PACKET_FILTER_FLAGS;
enum : UINT32
{
    Net20PacketFilterFlagDirected = 0x00000001,
    Net20PacketFilterFlagMulticast = 0x00000002,
    Net20PacketFilterFlagAllMulticast = 0x00000004,
    Net20PacketFilterFlagBroadcast = 0x00000008,
    Net20PacketFilterFlagPromiscuous = 0x00000020,
};

typedef void NET20_SET_PACKET_FILTER(
    _In_ NETADAPTER adapter,
    _In_ NET20_PACKET_FILTER_FLAGS packetFilter);

typedef void NET20_SET_MULTICAST_LIST(
    _In_ NETADAPTER adapter,
    _In_ ULONG multicastAddressCount,
    _In_reads_opt_(multicastAddressCount) NET_ADAPTER_LINK_LAYER_ADDRESS* multicastAddressList);

// Layout checked against imp_NetAdapterSetPacketFilterCapabilities and
// imp_NetAdapterSetMulticastCapabilities: Size must be 16.
struct NET20_PACKET_FILTER_CAPABILITIES
{
    ULONG Size;
    NET20_PACKET_FILTER_FLAGS SupportedPacketFilters;
    NET20_SET_PACKET_FILTER* EvtSetPacketFilter;
};
static_assert(sizeof(NET20_PACKET_FILTER_CAPABILITIES) == 16, "2.0 ABI");

struct NET20_MULTICAST_CAPABILITIES
{
    ULONG Size;
    ULONG MaximumMulticastAddresses;
    NET20_SET_MULTICAST_LIST* EvtSetMulticastList;
};
static_assert(sizeof(NET20_MULTICAST_CAPABILITIES) == 16, "2.0 ABI");

typedef void NET20_ADAPTER_SET_PACKET_FILTER_CAPABILITIES(
    _In_ PNET_DRIVER_GLOBALS globals,
    _In_ NETADAPTER adapter,
    _In_ NET20_PACKET_FILTER_CAPABILITIES const* capabilities);

typedef void NET20_ADAPTER_SET_MULTICAST_CAPABILITIES(
    _In_ PNET_DRIVER_GLOBALS globals,
    _In_ NETADAPTER adapter,
    _In_ NET20_MULTICAST_CAPABILITIES const* capabilities);

static constexpr unsigned Net20PublicFunctionCount = NetFunctionTableNumEntries; // 75
static constexpr unsigned Net20FullFunctionCount = 100;
static constexpr unsigned Net20SetPacketFilterCapabilitiesIndex = 82;
static constexpr unsigned Net20SetMulticastCapabilitiesIndex = 83;
static constexpr ULONG Net20MaxMulticastAddresses = 32; // All multicast passes anyway.
static_assert(Net20PublicFunctionCount == 75, "NetAdapterCx 2.0 headers expected");

struct Net20PreviewFunctions
{
    NET20_ADAPTER_SET_PACKET_FILTER_CAPABILITIES* setPacketFilterCapabilities;
    NET20_ADAPTER_SET_MULTICAST_CAPABILITIES* setMulticastCapabilities;
};

// Returns true and fills 'functions' only when every check passes.
_IRQL_requires_(PASSIVE_LEVEL)
__declspec(code_seg("PAGE"))
static bool
Net20FindPreviewFunctions(_Out_ Net20PreviewFunctions* functions)
{
    PAGED_CODE();
    *functions = {};

    auto const firstPublic = reinterpret_cast<UINT_PTR>(NetFunctions[0]);
    char const* failure = nullptr;
    UINT_PTR imageBase = 0;
    ULONG imageSize = 0;
    UINT_PTR tableAddress = 0;
    ULONG tableHeader[2] = {};
    AUX_MODULE_EXTENDED_INFO* modules = nullptr;

    NTSTATUS status = AuxKlibInitialize();
    ULONG modulesSize = 0;
    if (NT_SUCCESS(status))
    {
        status = AuxKlibQueryModuleInformation(&modulesSize, sizeof(AUX_MODULE_EXTENDED_INFO), nullptr);
    }
    if (!NT_SUCCESS(status) || modulesSize == 0)
    {
        failure = "module-list";
        goto Done;
    }

    modules = static_cast<AUX_MODULE_EXTENDED_INFO*>(ExAllocatePool2(POOL_FLAG_PAGED, modulesSize, 'qEwD'));
    if (modules == nullptr)
    {
        failure = "module-alloc";
        goto Done;
    }

    status = AuxKlibQueryModuleInformation(&modulesSize, sizeof(AUX_MODULE_EXTENDED_INFO), modules);
    if (!NT_SUCCESS(status))
    {
        failure = "module-query";
        goto Done;
    }

    for (ULONG i = 0; i != modulesSize / sizeof(AUX_MODULE_EXTENDED_INFO); i += 1)
    {
        auto const base = reinterpret_cast<UINT_PTR>(modules[i].BasicInfo.ImageBase);
        if (firstPublic >= base && firstPublic - base < modules[i].ImageSize)
        {
            auto const name = reinterpret_cast<char const*>(modules[i].FullPathName + modules[i].FileNameOffset);
            if (0 == _stricmp(name, "netadaptercx.sys"))
            {
                imageBase = base;
                imageSize = modules[i].ImageSize;
            }
            break;
        }
    }

    if (imageBase == 0)
    {
        failure = "not-netadaptercx";
        goto Done;
    }

    {
        auto const dos = reinterpret_cast<IMAGE_DOS_HEADER const*>(imageBase);
        if (dos->e_magic != IMAGE_DOS_SIGNATURE ||
            dos->e_lfanew <= 0 || static_cast<ULONG>(dos->e_lfanew) > imageSize - sizeof(IMAGE_NT_HEADERS64))
        {
            failure = "pe-dos";
            goto Done;
        }

        auto const nt = reinterpret_cast<IMAGE_NT_HEADERS64 const*>(imageBase + dos->e_lfanew);
        if (nt->Signature != IMAGE_NT_SIGNATURE)
        {
            failure = "pe-nt";
            goto Done;
        }

        auto const sections = IMAGE_FIRST_SECTION(nt);
        for (unsigned s = 0; s != nt->FileHeader.NumberOfSections && tableAddress == 0; s += 1)
        {
            auto const& section = sections[s];
            if ((section.Characteristics & (IMAGE_SCN_MEM_EXECUTE | IMAGE_SCN_MEM_DISCARDABLE)) != 0 ||
                (section.Characteristics & IMAGE_SCN_MEM_READ) == 0 ||
                section.VirtualAddress >= imageSize ||
                section.Misc.VirtualSize > imageSize - section.VirtualAddress)
            {
                continue;
            }

            auto const start = imageBase + section.VirtualAddress;
            auto const size = section.Misc.VirtualSize & ~7u;
            if (size < (1 + Net20FullFunctionCount) * sizeof(UINT_PTR)) // Header + table.
            {
                continue;
            }

            // The table is 8-byte aligned, preceded by { ULONG Size; ULONG FuncCount; }.
            for (UINT_PTR p = start + 8; p + Net20FullFunctionCount * sizeof(UINT_PTR) <= start + size; p += 8)
            {
                auto const table = reinterpret_cast<UINT_PTR const*>(p);
                if (table[0] != firstPublic)
                {
                    continue;
                }

                unsigned matched = 1;
                while (matched != Net20PublicFunctionCount &&
                    table[matched] == reinterpret_cast<UINT_PTR>(NetFunctions[matched]))
                {
                    matched += 1;
                }

                if (matched == Net20PublicFunctionCount)
                {
                    tableAddress = p;
                    break;
                }
            }
        }

        if (tableAddress == 0)
        {
            failure = "table-not-found";
            goto Done;
        }

        auto const header = reinterpret_cast<ULONG const*>(tableAddress - 8);
        tableHeader[0] = header[0];
        tableHeader[1] = header[1];
        if (tableHeader[1] != Net20FullFunctionCount ||
            tableHeader[0] != 8 + Net20FullFunctionCount * sizeof(UINT_PTR))
        {
            failure = "table-header";
            goto Done;
        }

        // Both entries must point at code in NetAdapterCx.
        auto const table = reinterpret_cast<UINT_PTR const*>(tableAddress);
        UINT_PTR const wanted[] = {
            table[Net20SetPacketFilterCapabilitiesIndex],
            table[Net20SetMulticastCapabilitiesIndex] };
        for (auto const fn : wanted)
        {
            bool inCode = false;
            for (unsigned s = 0; s != nt->FileHeader.NumberOfSections; s += 1)
            {
                auto const& section = sections[s];
                if ((section.Characteristics & IMAGE_SCN_MEM_EXECUTE) != 0 &&
                    fn >= imageBase + section.VirtualAddress &&
                    fn - (imageBase + section.VirtualAddress) < section.Misc.VirtualSize)
                {
                    inCode = true;
                }
            }

            if (!inCode)
            {
                failure = "entry-not-code";
                goto Done;
            }
        }

        functions->setPacketFilterCapabilities =
            reinterpret_cast<NET20_ADAPTER_SET_PACKET_FILTER_CAPABILITIES*>(wanted[0]);
        functions->setMulticastCapabilities =
            reinterpret_cast<NET20_ADAPTER_SET_MULTICAST_CAPABILITIES*>(wanted[1]);
    }

Done:

    if (modules != nullptr)
    {
        ExFreePoolWithTag(modules, 'qEwD');
    }

    TraceWrite("Net20FindPreviewFunctions", LEVEL_INFO,
        TraceLoggingString(failure ? failure : "ok", "result"),
        TraceLoggingNTStatus(status),
        TraceLoggingPointer(reinterpret_cast<void*>(imageBase), "image"),
        TraceLoggingPointer(reinterpret_cast<void*>(tableAddress), "table"),
        TraceLoggingHexInt32(tableHeader[0], "tableSize"),
        TraceLoggingUInt32(tableHeader[1], "tableCount"));
    if (failure)
    {
        DbgPrintEx(DPFLTR_IHVNETWORK_ID, DPFLTR_ERROR_LEVEL,
            "dwc_eqos: NetAdapterCx 2.0 packet filter API not found (%s)\n", failure);
    }
    else
    {
        DbgPrintEx(DPFLTR_IHVNETWORK_ID, DPFLTR_ERROR_LEVEL,
            "dwc_eqos: NetAdapterCx 2.0 packet filter API at %p, %p\n",
            functions->setPacketFilterCapabilities, functions->setMulticastCapabilities);
    }

    return failure == nullptr;
}

// The MAC always passes its own address and every multicast (IPv6 neighbour
// discovery, mDNS): the multicast list is a subset of that. Broadcast and
// promiscuous follow the packet filter, re-applied at every D0Entry.
static void
DeviceApplyReceiveFilter20(_Inout_ DeviceContext* context)
{
    auto const flags = context->packetFilter20;

    MacPacketFilter_t filter = {};
    if (flags & Net20PacketFilterFlagPromiscuous)
    {
        filter.PromiscuousMode = true;
    }
    else
    {
        filter.PassAllMulticast = true;
        filter.DisableBroadcast = flags != 0 && 0 == (flags & Net20PacketFilterFlagBroadcast);
    }

    SetOneMacAddress(context->regs, 0, context->currentMacAddress, true);
    auto const macAddrCount = context->feature0.MacAddrCount;
    for (unsigned i = 1; i < macAddrCount; i += 1)
    {
        static constexpr UINT8 zero[ETHERNET_LENGTH_OF_ADDRESS] = {};
        SetOneMacAddress(context->regs, i, zero, false);
    }

    Write32(&context->regs->Mac_Packet_Filter, filter);
}

static NET20_SET_PACKET_FILTER AdapterSetPacketFilter20;
static void
AdapterSetPacketFilter20(
    _In_ NETADAPTER adapter,
    _In_ NET20_PACKET_FILTER_FLAGS packetFilter)
{
    auto const context = DeviceGetContext(AdapterGetContext(adapter)->device);
    context->packetFilter20 = packetFilter;
    DeviceApplyReceiveFilter20(context);
    TraceEntryExit(AdapterSetPacketFilter20, LEVEL_INFO,
        TraceLoggingHexInt32(packetFilter));
}

static EVT_NET_ADAPTER_RETURN_RX_BUFFER AdapterReturnRxBuffer20;
static void
AdapterReturnRxBuffer20(
    _In_ NETADAPTER adapter,
    _In_ NET_FRAGMENT_RETURN_CONTEXT_HANDLE rxReturnContext)
{
    // <= DISPATCH_LEVEL
    auto const context = DeviceGetContext(AdapterGetContext(adapter)->device);
    if (!RxPool20Return(&context->rxPool20, rxReturnContext))
    {
        return;
    }

    // An advance ran out of buffers (rxqueue.cpp). If NetAdapterCx waits for
    // a notification, give it one as the receive DPC does; if it is polling,
    // it advances anyway.
    WdfSpinLockAcquire(context->queueLock);
    auto const rxQueue = context->rxQueue;
    if (rxQueue)
    {
        context->rxStarvedKicks += 1;
        NetRxQueueNotifyMoreReceivedPacketsAvailable(rxQueue);
        context->rxQueue = nullptr;
    }
    WdfSpinLockRelease(context->queueLock);
}

static NET20_SET_MULTICAST_LIST AdapterSetMulticastList20;
static void
AdapterSetMulticastList20(
    _In_ NETADAPTER adapter,
    _In_ ULONG multicastAddressCount,
    _In_reads_opt_(multicastAddressCount) NET_ADAPTER_LINK_LAYER_ADDRESS* multicastAddressList)
{
    UNREFERENCED_PARAMETER(adapter);
    UNREFERENCED_PARAMETER(multicastAddressList);
    TraceEntryExit(AdapterSetMulticastList20, LEVEL_INFO,
        TraceLoggingUInt32(multicastAddressCount));
}

static EVT_NET_ADAPTER_OFFLOAD_SET_CHECKSUM AdapterOffloadSetChecksum;
static void
AdapterOffloadSetChecksum(
    _In_ NETADAPTER adapter,
    _In_ NETOFFLOAD offload)
{
    // PASSIVE_LEVEL, nonpaged (resume path)
    UNREFERENCED_PARAMETER(adapter);
    auto const IPv4 = NetOffloadIsChecksumIPv4Enabled(offload);
    auto const Tcp = NetOffloadIsChecksumTcpEnabled(offload);
    auto const Udp = NetOffloadIsChecksumUdpEnabled(offload);
    TraceEntryExit(AdapterOffloadSetChecksum, LEVEL_INFO,
        TraceLoggingBoolean(IPv4),
        TraceLoggingBoolean(Tcp),
        TraceLoggingBoolean(Udp));
}

#else // DWC_EQOS_NETCX20

static EVT_NET_ADAPTER_SET_RECEIVE_FILTER AdapterSetReceiveFilter;
static void
AdapterSetReceiveFilter(
    _In_ NETADAPTER adapter,
    _In_ NETRECEIVEFILTER receiveFilter)
{
    // PASSIVE_LEVEL, nonpaged (resume path)
    auto const context = DeviceGetContext(AdapterGetContext(adapter)->device);

    auto const flags = NetReceiveFilterGetPacketFilter(receiveFilter);
    auto const mcastCount = (flags & NetPacketFilterFlagMulticast)
        ? NetReceiveFilterGetMulticastAddressCount(receiveFilter)
        : 0;
    auto const mcast = mcastCount > 0
        ? NetReceiveFilterGetMulticastAddressList(receiveFilter)
        : nullptr;

    MacPacketFilter_t filter = {};
    if (flags & NetPacketFilterFlagPromiscuous)
    {
        filter.PromiscuousMode = true;
    }
    else
    {
        auto const macAddrCount = context->feature0.MacAddrCount;
        auto const mcastSlots = macAddrCount > 1 ? macAddrCount - 1u : 0u;
        filter.PassAllMulticast = 0 != (flags & NetPacketFilterFlagAllMulticast)
            || mcastCount > mcastSlots;
        filter.DisableBroadcast = 0 == (flags & NetPacketFilterFlagBroadcast);

        SetOneMacAddress(context->regs, 0, context->currentMacAddress,
            0 != (flags & NetPacketFilterFlagDirected)); // Address[0] can't really be disabled...

        // Could use hash-based filtering for additional mcast support, but this seems okay.
        for (unsigned i = 1; i < macAddrCount; i += 1)
        {
            static constexpr UINT8 zero[ETHERNET_LENGTH_OF_ADDRESS] = {};
            bool const enable = mcastCount > i - 1 && mcast[i - 1].Length >= ETHERNET_LENGTH_OF_ADDRESS;
            auto const addr = enable ? mcast[i - 1].Address : zero;
            SetOneMacAddress(context->regs, i, addr, enable);
        }
    }

    Write32(&context->regs->Mac_Packet_Filter, filter);

    TraceEntryExit(AdapterSetReceiveFilter, LEVEL_INFO,
        TraceLoggingHexInt32(flags),
        TraceLoggingUIntPtr(mcastCount));
}

static EVT_NET_ADAPTER_OFFLOAD_SET_TX_CHECKSUM AdapterOffloadSetTxChecksum;
static void
AdapterOffloadSetTxChecksum(
    _In_ NETADAPTER adapter,
    _In_ NETOFFLOAD offload)
{
    // PASSIVE_LEVEL, nonpaged (resume path)
    UNREFERENCED_PARAMETER(adapter);
    auto const IPv4 = NetOffloadIsTxChecksumIPv4Enabled(offload);
    auto const Tcp = NetOffloadIsTxChecksumTcpEnabled(offload);
    auto const Udp = NetOffloadIsTxChecksumUdpEnabled(offload);
    TraceEntryExit(AdapterOffloadSetTxChecksum, LEVEL_INFO,
        TraceLoggingBoolean(IPv4),
        TraceLoggingBoolean(Tcp),
        TraceLoggingBoolean(Udp));
}

static EVT_NET_ADAPTER_OFFLOAD_SET_RX_CHECKSUM AdapterOffloadSetRxChecksum;
static void
AdapterOffloadSetRxChecksum(
    _In_ NETADAPTER adapter,
    _In_ NETOFFLOAD offload)
{
    // PASSIVE_LEVEL, nonpaged (resume path)
    UNREFERENCED_PARAMETER(adapter);
    auto const IPv4 = NetOffloadIsRxChecksumIPv4Enabled(offload);
    auto const Tcp = NetOffloadIsRxChecksumTcpEnabled(offload);
    auto const Udp = NetOffloadIsRxChecksumUdpEnabled(offload);
    TraceEntryExit(AdapterOffloadSetRxChecksum, LEVEL_INFO,
        TraceLoggingBoolean(IPv4),
        TraceLoggingBoolean(Tcp),
        TraceLoggingBoolean(Udp));
}

static EVT_NET_ADAPTER_OFFLOAD_SET_GSO AdapterOffloadSetGso;
static void
AdapterOffloadSetGso(
    _In_ NETADAPTER adapter,
    _In_ NETOFFLOAD offload)
{
    // PASSIVE_LEVEL, nonpaged (resume path)
    UNREFERENCED_PARAMETER(adapter);
    auto const LsoIPv4 = NetOffloadIsLsoIPv4Enabled(offload);
    auto const LsoIPv6 = NetOffloadIsLsoIPv6Enabled(offload);
    auto const UsoIPv4 = NetOffloadIsUsoIPv4Enabled(offload);
    auto const UsoIPv6 = NetOffloadIsUsoIPv6Enabled(offload);
    TraceEntryExit(AdapterOffloadSetGso, LEVEL_INFO,
        TraceLoggingBoolean(LsoIPv4),
        TraceLoggingBoolean(LsoIPv6),
        TraceLoggingBoolean(UsoIPv4),
        TraceLoggingBoolean(UsoIPv6));
}

#endif // DWC_EQOS_NETCX20

// Multicast list size offered to NetAdapterCx; entries beyond the MAC's
// address registers are covered by passing all multicast.
static constexpr ULONG MulticastListMaximum = 32;

static EVT_WDF_DEVICE_D0_ENTRY DeviceD0Entry;
static NTSTATUS
DeviceD0Entry(
    _In_ WDFDEVICE device,
    _In_ WDF_POWER_DEVICE_STATE previousState)
{
    // PASSIVE_LEVEL, nonpaged (resume path)
    NTSTATUS status = STATUS_SUCCESS;
    auto const context = DeviceGetContext(device);

    // TX configuration.

    UINT32 const txFifoSize =
        context->feature1.TxFifoSize > 23 ? 0x80000000 // Probably can't happen.
        : 128u << context->feature1.TxFifoSize; // RK3588 has 16KB.
    UINT32 const txQueueSize =
        txFifoSize / QueuesSupported > 0x100000 ? 0x100000 // QueueSize field can express up to 1MB (assuming that 6 Reserved bits are actually QueueSize).
        : txFifoSize / QueuesSupported;

    MacTxFlowCtrl_t txFlowCtrl = {};
    txFlowCtrl.TransmitFlowControlEnable = context->config.txFlowControl;
    txFlowCtrl.PauseTime = 0xFFFF;
    Write32(&context->regs->Mac_Tx_Flow_Ctrl, txFlowCtrl); // TxFlow control, pause time.

    MtlTxOperationMode_t txOperationMode = {};
    txOperationMode.StoreAndForward = true;
    txOperationMode.QueueEnable = MtlTxQueueEnable_Enabled;
    txOperationMode.QueueSize = txQueueSize / 256u - 1;
    Write32(&context->regs->Mtl_Q[0].Tx_Operation_Mode, txOperationMode);

    // RX configuration.

    UINT32 const rxFifoSize =
        context->feature1.RxFifoSize > 23 ? 0x80000000 // Probably can't happen.
        : 128u << context->feature1.RxFifoSize; // RK3588 has 32KB.
    UINT32 const rxQueueSize =
        rxFifoSize / QueuesSupported > 0x100000 ? 0x100000 // QueueSize field can express up to 1MB (assuming that the 5 Reserved bits are actually QueueSize).
        : rxFifoSize / QueuesSupported;
    UINT32 const rxFlowControlActivate =
        rxQueueSize < 65536 ? rxQueueSize / 2u  // Limited queue: pause when 1/2 remains.
        : 32768u;                               // Large queue: pause when 32KB remains.
    UINT32 const rxFlowControlDeactivate =
        rxFlowControlActivate + rxFlowControlActivate / 2u; // Unpause when 3/4 or 48KB remains.

    Write32(&context->regs->Mac_Rx_Flow_Ctrl, context->config.rxFlowControl ? 0x3 : 0x0); // Rx flow control, pause packet detect.
    Write32(&context->regs->Mac_RxQ_Ctrl0, 0x2); // RxQ0 enabled for DCB/generic.

    MtlRxOperationMode_t rxOperationMode = {};
    rxOperationMode.StoreAndForward = true;
    rxOperationMode.DisableDropTcpChecksumError = true;
    rxOperationMode.ForwardErrorPackets = false;
    rxOperationMode.ForwardUndersizedGoodPackets = true;
    rxOperationMode.QueueSize = rxQueueSize / 256u - 1;
    rxOperationMode.HardwareFlowControl = context->config.rxFlowControl && rxQueueSize >= 2048;
    rxOperationMode.FlowControlActivate = (rxFlowControlActivate / 512u) - 2u;
    rxOperationMode.FlowControlDeactivate = (rxFlowControlDeactivate / 512u) - 2u;
    Write32(&context->regs->Mtl_Q[0].Rx_Operation_Mode, rxOperationMode);

    // MAC configuration.

    MacConfiguration_t macConfig = {};
    macConfig.ReceiverEnable = true;
    macConfig.TransmitterEnable = true;
    macConfig.DisableCarrierSenseDuringTransmit = true;
    macConfig.DisableReceiveOwn = true;
    macConfig.JabberDisable = context->config.jumboFrame > 2000;
    macConfig.PacketBurstEnable = true;
    //macConfig.PadOrCrcStripEnable = true;   // Why doesn't this work?
    //macConfig.CrcStripEnableForType = true; // Why doesn't this work?
    macConfig.GiantPacketSizeLimitControlEnable = context->config.jumboFrame > JumboPacketMin;
    macConfig.ChecksumOffloadEnable = true;
    Write32(&context->regs->Mac_Configuration, macConfig);

    MacExtConfiguration_t macExtConfig = {};
    macExtConfig.GiantPacketSizeLimit = context->config.jumboFrame + 4; // Includes CRC, excludes VLAN.
    Write32(&context->regs->Mac_Ext_Configuration, macExtConfig);

    MacVlanTagCtrl_t vlanTagCtrl = {};
    vlanTagCtrl.StripOnReceive = VlanTagStripOnReceive_Always;
    vlanTagCtrl.RxStatusEnable = true;
    Write32(&context->regs->Mac_Vlan_Tag_Ctrl, vlanTagCtrl);

    MacVlanIncl_t vlanIncl = {};
    vlanIncl.VlanInput = true; // Get packet's VLAN tag from context descriptor.
    Write32(&context->regs->Mac_Vlan_Incl, vlanIncl);

    MacWatchdogTimeout_t watchdogTimeout = {};
    // 0 = 2KB, 1 = 3KB, ... 14 = 16KB, 15 = Reserved.
    // jumboFrame value doesn't include VLAN or CRC, so add 8.
    // We want to round up a 1KB boundary, so add 1023.
    // Example: If jumboFrame is 2040 then WatchdogTimeout = 0, but if jumboFrame is 2041 then WatchdogTimeout = 1.
    watchdogTimeout.WatchdogTimeout = static_cast<UINT8>((context->config.jumboFrame + 8 + 1023) / 1024 - 2);
    watchdogTimeout.ProgrammableWatchdogEnable = context->config.jumboFrame > 2000;
    Write32(&context->regs->Mac_Watchdog_Timeout, watchdogTimeout);

#if DWC_EQOS_NETCX20
    DeviceApplyReceiveFilter20(context);
#endif

    // Clear any pending interrupts, then unmask them.

    NT_ASSERT(ReadNoFence8(&context->updateLinkStateBusy) == 0);
    UpdateLinkState(context); // Clears LinkStatus interrupt.
    Write32(&context->regs->Dma_Ch[0].Status, ChannelStatus_t(~0u));

    NT_ASSERT(context->interruptsWanted == InterruptsNone);
    context->interruptsWanted = InterruptsState;
    DeviceInterruptSet_Locked(context->regs, InterruptsState); // Interrupts are disabled so interrupt lock is offline.

#if DWC_EQOS_NETCX20
    DeviceDump20(context, "D0 entry");
#endif

    TraceEntryExitWithStatus(DeviceD0Entry, LEVEL_INFO, status,
        TraceLoggingUInt32(previousState),
        TraceLoggingHexInt32(txQueueSize),
        TraceLoggingHexInt32(rxQueueSize),
        TraceLoggingHexInt32(rxFlowControlActivate),
        TraceLoggingHexInt32(rxFlowControlDeactivate));
    return status;
}

static EVT_WDF_DEVICE_D0_EXIT DeviceD0Exit;
__declspec(code_seg("PAGE"))
static NTSTATUS
DeviceD0Exit(
    _In_ WDFDEVICE device,
    _In_ WDF_POWER_DEVICE_STATE targetState)
{
    // PASSIVE_LEVEL
    PAGED_CODE();
    NTSTATUS status = STATUS_SUCCESS;
    auto const context = DeviceGetContext(device);

#if DWC_EQOS_NETCX20
    DeviceDump20(context, "D0 exit");
#endif
    DeviceInterruptSet_Locked(context->regs, InterruptsNone); // Interrupts are disabled so interrupt lock is offline.
    context->interruptsWanted = InterruptsNone;

    WdfWorkItemFlush(context->updateLinkStateWorkItem);
    NT_ASSERT(ReadNoFence8(&context->updateLinkStateBusy) == 0);

    NT_ASSERT(context->txQueue == nullptr);
    NT_ASSERT(context->rxQueue == nullptr);

    auto macConfig = Read32(&context->regs->Mac_Configuration);
    macConfig.ReceiverEnable = false;
    macConfig.TransmitterEnable = false;
    Write32(&context->regs->Mac_Configuration, macConfig);

    TraceEntryExitWithStatus(DeviceD0Exit, LEVEL_INFO, status,
        TraceLoggingUInt32(targetState));
    return status;
}

static EVT_WDF_DEVICE_PREPARE_HARDWARE DevicePrepareHardware;
__declspec(code_seg("PAGE"))
static NTSTATUS
DevicePrepareHardware(
    _In_ WDFDEVICE device,
    _In_ WDFCMRESLIST resourcesRaw,
    _In_ WDFCMRESLIST resourcesTranslated)
{
    // PASSIVE_LEVEL
    PAGED_CODE();
    UNREFERENCED_PARAMETER(resourcesRaw);

    NTSTATUS status;
    PHYSICAL_ADDRESS maxPhysicalAddress;
    auto const context = DeviceGetContext(device);
    bool configHasMacAddress = false;
    ULONG flowControlConfiguration;
    ULONG jumboPacketConfiguration;
    ULONG vlanIdConfiguration;

    // Read configuration

    {
        NETCONFIGURATION configuration;
        status = NetAdapterOpenConfiguration(context->adapter, WDF_NO_OBJECT_ATTRIBUTES, &configuration);
        if (!NT_SUCCESS(status))
        {
            TraceWrite("NetAdapterOpenConfiguration-failed", LEVEL_ERROR,
                TraceLoggingNTStatus(status));
            goto Done;
        }

        NET_ADAPTER_LINK_LAYER_ADDRESS configAddress;
        status = NetConfigurationQueryLinkLayerAddress(configuration, &configAddress);
        if (!NT_SUCCESS(status))
        {
            TraceWrite("QueryLinkLayerAddress-not-found", LEVEL_VERBOSE,
                TraceLoggingNTStatus(status));
        }
        else if (configAddress.Length != ETHERNET_LENGTH_OF_ADDRESS)
        {
            TraceWrite("QueryLinkLayerAddress-bad-length", LEVEL_WARNING,
                TraceLoggingHexInt16(configAddress.Length, "Length"));
        }
        else if (
            ETH_IS_MULTICAST(configAddress.Address) ||
            ETH_IS_BROADCAST(configAddress.Address))
        {
            TraceWrite("QueryLinkLayerAddress-bad-address", LEVEL_WARNING,
                TraceLoggingBinary(configAddress.Address, ETHERNET_LENGTH_OF_ADDRESS, "address"));
        }
        else
        {
            TraceWrite("QueryLinkLayerAddress-found", LEVEL_INFO,
                TraceLoggingBinary(configAddress.Address, ETHERNET_LENGTH_OF_ADDRESS, "address"));
            memcpy(context->currentMacAddress, configAddress.Address, sizeof(context->currentMacAddress));
            configHasMacAddress = true;
        }

        DECLARE_CONST_UNICODE_STRING(FlowControl_Name, L"*FlowControl");
        status = NetConfigurationQueryUlong(configuration, NET_CONFIGURATION_QUERY_ULONG_NO_FLAGS, &FlowControl_Name, &flowControlConfiguration);
        if (!NT_SUCCESS(status))
        {
            TraceWrite("QueryFlowControl-not-found", LEVEL_VERBOSE,
                TraceLoggingNTStatus(status));
            flowControlConfiguration = 3; // Default = TxRxEnabled
        }

        DECLARE_CONST_UNICODE_STRING(JumboPacket_Name, L"*JumboPacket");
        status = NetConfigurationQueryUlong(configuration, NET_CONFIGURATION_QUERY_ULONG_NO_FLAGS, &JumboPacket_Name, &jumboPacketConfiguration);
        if (!NT_SUCCESS(status))
        {
            TraceWrite("QueryJumboPacket-not-found", LEVEL_VERBOSE,
                TraceLoggingNTStatus(status));
            jumboPacketConfiguration = JumboPacketMin;
        }

        DECLARE_CONST_UNICODE_STRING(VlanID_Name, L"VlanID");
        status = NetConfigurationQueryUlong(configuration, NET_CONFIGURATION_QUERY_ULONG_NO_FLAGS, &VlanID_Name, &vlanIdConfiguration);
        if (!NT_SUCCESS(status))
        {
            TraceWrite("QueryVlanID-not-found", LEVEL_VERBOSE,
                TraceLoggingNTStatus(status));
            vlanIdConfiguration = 0;
        }
    }

    // Configure resources

    {
        NT_ASSERT(context->regs == nullptr);
        NT_ASSERT(context->interrupt == nullptr);

        unsigned interruptsFound = 0;
        ULONG const resourcesCount = WdfCmResourceListGetCount(resourcesTranslated);
        for (ULONG i = 0; i != resourcesCount; i += 1)
        {
            auto desc = WdfCmResourceListGetDescriptor(resourcesTranslated, i);
            auto descRaw = WdfCmResourceListGetDescriptor(resourcesRaw, i);
            switch (desc->Type)
            {
            case CmResourceTypeMemory:
                if (context->regs != nullptr)
                {
                    TraceWrite("DevicePrepareHardware-memory-unexpected", LEVEL_WARNING,
                        TraceLoggingHexInt64(desc->u.Memory.Start.QuadPart, "start"));
                }
                else if (desc->u.Memory.Length < sizeof(*context->regs))
                {
                    TraceWrite("DevicePrepareHardware-memory-small", LEVEL_WARNING,
                        TraceLoggingHexInt64(desc->u.Memory.Start.QuadPart, "start"),
                        TraceLoggingHexInt32(desc->u.Memory.Length, "length"));
                }
                else
                {
                    TraceWrite("DevicePrepareHardware-memory", LEVEL_VERBOSE,
                        TraceLoggingHexInt64(desc->u.Memory.Start.QuadPart, "start"),
                        TraceLoggingHexInt32(desc->u.Memory.Length, "length"));

                    context->regs = static_cast<MacRegisters*>(
                        MmMapIoSpaceEx(desc->u.Memory.Start, sizeof(*context->regs), PAGE_READWRITE | PAGE_NOCACHE));
                    if (context->regs == nullptr)
                    {
                        TraceWrite("MmMapIoSpaceEx-failed", LEVEL_ERROR);
                        status = STATUS_INSUFFICIENT_RESOURCES;
                        goto Done;
                    }

                    context->perfCounterDeviceId = static_cast<UINT32>(descRaw->u.Memory.Start.QuadPart >> 4);
                    context->regsPhysical = static_cast<UINT64>(desc->u.Memory.Start.QuadPart);
                }
                break;

            case CmResourceTypeInterrupt:
                switch (interruptsFound++)
                {
                case 0:
                    TraceWrite("DevicePrepareHardware-interrupt-sbd", LEVEL_VERBOSE,
                        TraceLoggingHexInt32(desc->u.Interrupt.Vector, "vector"));

                    WDF_INTERRUPT_CONFIG config;
                    WDF_INTERRUPT_CONFIG_INIT(&config, DeviceInterruptIsr, DeviceInterruptDpc);
                    config.InterruptRaw = descRaw;
                    config.InterruptTranslated = desc;

                    status = WdfInterruptCreate(device, &config, WDF_NO_OBJECT_ATTRIBUTES, &context->interrupt);
                    if (!NT_SUCCESS(status))
                    {
                        TraceWrite("WdfInterruptCreate-failed", LEVEL_ERROR,
                            TraceLoggingNTStatus(status));
                        goto Done;
                    }
                    break;
                case 1:
                    TraceWrite("DevicePrepareHardware-interrupt-pmt", LEVEL_VERBOSE,
                        TraceLoggingHexInt32(desc->u.Interrupt.Vector, "vector"));
                    break;
                default:
                    TraceWrite("DevicePrepareHardware-interrupt-unexpected", LEVEL_WARNING,
                        TraceLoggingHexInt32(desc->u.Interrupt.Vector, "vector"));
                    break;
                }
                break;

            default:
                TraceWrite("DevicePrepareHardware-resource-unexpected", LEVEL_WARNING,
                    TraceLoggingUInt8(desc->Type, "type"));
                break;
            }
        }
    }

    if (context->regs == nullptr)
    {
        TraceWrite("DevicePrepareHardware-no-memory", LEVEL_ERROR);
        status = STATUS_DEVICE_CONFIGURATION_ERROR;
        goto Done;
    }

    if (context->interrupt == nullptr)
    {
        TraceWrite("DevicePrepareHardware-no-interrupt", LEVEL_ERROR);
        status = STATUS_DEVICE_CONFIGURATION_ERROR;
        goto Done;
    }

    // Set up MAC address

    {
        auto const mac0hi = Read32(&context->regs->Mac_Address[0].High);
        auto const mac0lo = Read32(&context->regs->Mac_Address[0].Low);
        context->permanentMacAddress[0] = mac0lo.Addr0;
        context->permanentMacAddress[1] = mac0lo.Addr1;
        context->permanentMacAddress[2] = mac0lo.Addr2;
        context->permanentMacAddress[3] = mac0lo.Addr3;
        context->permanentMacAddress[4] = mac0hi.Addr4;
        context->permanentMacAddress[5] = mac0hi.Addr5;

        if (!configHasMacAddress)
        {
            memcpy(context->currentMacAddress, context->permanentMacAddress, sizeof(context->currentMacAddress));
            if ((mac0lo.Value32 == 0xFFFFFFFF && mac0hi.Value16Low == 0xFFFF) ||
                (mac0lo.Value32 == 0x00000000 && mac0hi.Value16Low == 0x0000))
            {
                TraceWrite("DevicePrepareHardware-Mac0-bad", LEVEL_WARNING,
                    TraceLoggingBinary(context->currentMacAddress, sizeof(context->currentMacAddress), "Mac0"));
#if DWC_EQOS_NETCX20
                DbgPrintEx(DPFLTR_IHVNETWORK_ID, DPFLTR_ERROR_LEVEL,
                    "dwc_eqos: MAC address 0 register empty (%08x:%08x): using a random address\n",
                    mac0hi.Value32, mac0lo.Value32);
#endif
                context->currentMacAddress[0] = 0xF2;
                context->currentMacAddress[1] = 0x00;
                BCryptGenRandom(
                    nullptr,
                    context->currentMacAddress + 2,
                    sizeof(context->currentMacAddress) - 2,
                    BCRYPT_USE_SYSTEM_PREFERRED_RNG);
            }
            else if (context->currentMacAddress[0] & 1u)
            {
                TraceWrite("DevicePrepareHardware-Mac0-fixup", LEVEL_WARNING,
                    TraceLoggingBinary(context->currentMacAddress, sizeof(context->currentMacAddress), "Mac0"));
                context->currentMacAddress[0] &= ~1u;
            }
        }
    }

    // Read features

    {
        auto const version = Read32(&context->regs->Mac_Version);
        context->feature0 = Read32(&context->regs->Mac_Hw_Feature0);
        context->feature1 = Read32(&context->regs->Mac_Hw_Feature1);
        context->feature2 = Read32(&context->regs->Mac_Hw_Feature2);
        context->feature3 = Read32(&context->regs->Mac_Hw_Feature3);
        TraceWrite("DevicePrepareHardware-config", LEVEL_INFO,
            TraceLoggingHexInt32(version.RkVer, "RkVer"),
            TraceLoggingHexInt32(version.UserVer, "UserVer"),
            TraceLoggingHexInt32(context->feature0.Value32, "HwFeature0"),
            TraceLoggingHexInt32(context->feature1.Value32, "HwFeature1"),
            TraceLoggingHexInt32(context->feature2.Value32, "HwFeature2"),
            TraceLoggingHexInt32(context->feature3.Value32, "HwFeature3"),
            TraceLoggingBinary(context->permanentMacAddress, sizeof(context->permanentMacAddress), "PermanentAddr"),
            TraceLoggingBinary(context->currentMacAddress, sizeof(context->currentMacAddress), "CurrentAddr"));

        // Which SoC (rk_eqos_soc.h): the HID and the register base. A GMAC
        // in no entry is driven as before. The test used to compare UserVer
        // with 0x52 by mistake; every GMAC this driver has met has UserVer
        // 0x30, so the fixed test takes and refuses the same controllers.
        {
            WCHAR ids[RK_SOC_HWID_CHARS];
            ULONG idChars;
            int hid = -1;

            if (NT_SUCCESS(RkSocQueryHardwareIds(WdfDeviceWdmGetPhysicalDevice(device), ids, &idChars)))
            {
                hid = RkSocMatchHid(reinterpret_cast<RK_SOC_WCHAR const*>(ids), idChars,
                    RkEqosSocHids, static_cast<unsigned>(RK_EQOS_SOC_HID_COUNT));
            }
            context->soc = hid < 0 ? nullptr : RkEqosSocFind(RkEqosSocHids[hid], context->regsPhysical);
            TraceWrite("DevicePrepareHardware-soc", LEVEL_INFO,
                TraceLoggingHexInt64(context->regsPhysical, "base"),
                TraceLoggingString(context->soc ? RkSocName(context->soc->Soc) : "no table entry", "soc"));
        }

        auto const snpsVerMin = context->soc ? context->soc->SnpsVerMin : RK_EQOS_SNPSVER_MIN;
        auto const snpsVerMax = context->soc ? context->soc->SnpsVerMax : RK_EQOS_SNPSVER_MAX;
        if (version.RkVer < snpsVerMin || version.RkVer > snpsVerMax)
        {
            TraceWrite("DevicePrepareHardware-RkVer-not-supported", LEVEL_ERROR,
                TraceLoggingHexInt32(version.RkVer, "RkVer"));
            status = STATUS_DEVICE_CONFIGURATION_ERROR;
            goto Done;
        }

        if (!context->feature0.SaVlanIns)
        {
            // The RK3566/RK3568 GMAC is built without SA/VLAN insertion
            // (MAC_HW_Feature0 0x160171E7 on a TaishanPi 1M). Run without
            // 802.1Q offload and without a configured VLAN ID instead of
            // refusing the device.
            TraceWrite("DevicePrepareHardware-SaVlanIns-absent", LEVEL_WARNING);
        }

        if (!context->feature0.TxChecksumOffload)
        {
            // Could adapt at runtime if needed, but assume it's present for now.
            TraceWrite("DevicePrepareHardware-TxChecksumOffload-required", LEVEL_ERROR);
            status = STATUS_DEVICE_CONFIGURATION_ERROR;
            goto Done;
        }

        if (!context->feature0.RxChecksumOffload)
        {
            // Could adapt at runtime if needed, but assume it's present for now.
            TraceWrite("DevicePrepareHardware-RxChecksumOffload-required", LEVEL_ERROR);
            status = STATUS_DEVICE_CONFIGURATION_ERROR;
            goto Done;
        }

        if (!context->feature1.TsoEn)
        {
            // Could adapt at runtime if needed, but assume it's present for now.
            TraceWrite("DevicePrepareHardware-TsoEn-required", LEVEL_ERROR);
            status = STATUS_DEVICE_CONFIGURATION_ERROR;
            goto Done;
        }
    }

    // Device Config

    {
        context->config.pblX8 = true;
        context->config.pbl = 8;
        context->config.txPbl = context->config.pbl;
        context->config.rxPbl = context->config.pbl;
        context->config.fixed_burst = false;
        context->config.mixed_burst = true;
        context->config.wr_osr_lmt = 4;
        context->config.rd_osr_lmt = 8;
        context->config.blen = 0x7; // 0x7 = 4, 8, 16
        context->config.jumboFrame = static_cast<UINT16>(
            jumboPacketConfiguration < JumboPacketMin ? JumboPacketMin
            : jumboPacketConfiguration > JumboPacketMax ? JumboPacketMax
            : jumboPacketConfiguration);
        context->config.vlanId = static_cast<UINT16>(
            context->feature0.SaVlanIns && vlanIdConfiguration <= 0xFFF ? vlanIdConfiguration : 0u);
        context->config.vlanInsert = context->feature0.SaVlanIns != 0;

        switch (flowControlConfiguration)
        {
        case 0: // Disabled
            context->config.txFlowControl = false;
            context->config.rxFlowControl = false;
            break;
        case 1: // TxEnabled
            context->config.txFlowControl = true;
            context->config.rxFlowControl = false;
            break;
        case 2: // RxEnabled
            context->config.txFlowControl = false;
            context->config.rxFlowControl = true;
            break;
        case 3: // TxRxEnabled
        case 4: // AutoNegotiate
            context->config.txFlowControl = true;
            context->config.rxFlowControl = true;
            break;
        default:
            TraceWrite("QueryFlowControl-bad-value", LEVEL_WARNING,
                TraceLoggingUInt32(flowControlConfiguration, "value"));
            context->config.txFlowControl = true;
            context->config.rxFlowControl = true;
            break;
        }

        auto const deviceObject = WdfDeviceWdmGetPhysicalDevice(device);
        PACPI_EVAL_OUTPUT_BUFFER outputBuffer = nullptr;
        ACPI_METHOD_ARGUMENT const UNALIGNED* properties = nullptr;
        ACPI_METHOD_ARGUMENT const UNALIGNED* blenProperties = nullptr;
        UINT32 valueI32;
        UINT32 valueLength;

        status = AcpiQueryDsd(deviceObject, &outputBuffer);
        if (!NT_SUCCESS(status))
        {
            TraceWrite("AcpiQueryDsd-failed", LEVEL_WARNING,
                TraceLoggingNTStatus(status));
            goto DeviceConfigDone;
        }

        status = AcpiParseDsdAsDeviceProperties(outputBuffer, &properties);
        if (!NT_SUCCESS(status))
        {
            TraceWrite("AcpiParseDsdAsDeviceProperties-DSD-failed", LEVEL_WARNING,
                TraceLoggingNTStatus(status));
            goto DeviceConfigDone;
        }

        // RK3566: the RGMII delays as the Linux binding names them. Read only
        // for a SoC whose table entry has the GRF registers for them.
        if (context->soc != nullptr && context->soc->GrfCon0Pa != 0)
        {
            UINT32 tx, rx;
            if (NT_SUCCESS(AcpiDevicePropertiesQueryIntegerValue(properties, "tx_delay", &tx)) &&
                NT_SUCCESS(AcpiDevicePropertiesQueryIntegerValue(properties, "rx_delay", &rx)) &&
                tx <= 0x7F && rx <= 0x7F)
            {
                context->haveRgmiiDelays = true;
                context->rgmiiTxDelay = tx;
                context->rgmiiRxDelay = rx;
            }
        }

        status = AcpiDevicePropertiesQueryIntegerValue(properties, "snps,pblx8", &valueI32);
        if (NT_SUCCESS(status) && valueI32 <= 1)
        {
            context->config.pblX8 = valueI32 != 0;
        }

        status = AcpiDevicePropertiesQueryIntegerValue(properties, "snps,pbl", &valueI32);
        if (NT_SUCCESS(status) && valueI32 <= 0x3F)
        {
            context->config.pbl = static_cast<UINT8>(valueI32);
            context->config.txPbl = context->config.pbl;
            context->config.rxPbl = context->config.pbl;
        }

        status = AcpiDevicePropertiesQueryIntegerValue(properties, "snps,txpbl", &valueI32);
        if (NT_SUCCESS(status) && valueI32 <= 0x3F)
        {
            context->config.txPbl = static_cast<UINT8>(valueI32);
        }

        status = AcpiDevicePropertiesQueryIntegerValue(properties, "snps,rxpbl", &valueI32);
        if (NT_SUCCESS(status) && valueI32 <= 0x3F)
        {
            context->config.rxPbl = static_cast<UINT8>(valueI32);
        }

        status = AcpiDevicePropertiesQueryIntegerValue(properties, "snps,fixed-burst", &valueI32);
        if (NT_SUCCESS(status) && valueI32 <= 1)
        {
            context->config.fixed_burst = valueI32 != 0;
        }

        status = AcpiDevicePropertiesQueryIntegerValue(properties, "snps,mixed-burst", &valueI32);
        if (NT_SUCCESS(status) && valueI32 <= 1)
        {
            context->config.mixed_burst = valueI32 != 0;
        }

        CHAR valueString[5];
        status = AcpiDevicePropertiesQueryStringValue(properties, "snps,axi-config", sizeof(valueString), &valueLength, valueString);
        if (!NT_SUCCESS(status) || valueLength != 5)
        {
            goto DeviceConfigDone;
        }

        ExFreePoolWithTag(outputBuffer, ACPI_TAG_EVAL_OUTPUT_BUFFER);
        outputBuffer = nullptr;

        ACPI_EVAL_INPUT_BUFFER inputBuffer;
        inputBuffer = {};
        inputBuffer.Signature = ACPI_EVAL_INPUT_BUFFER_SIGNATURE;

        memcpy(inputBuffer.MethodName, valueString, sizeof(inputBuffer.MethodName));
        status = AcpiEvaluateMethod(deviceObject, &inputBuffer, sizeof(ACPI_EVAL_INPUT_BUFFER), &outputBuffer);
        if (!NT_SUCCESS(status))
        {
            TraceWrite("AcpiEvaluateMethod-AXIC-failed", LEVEL_WARNING,
                TraceLoggingNTStatus(status));
            goto DeviceConfigDone;
        }

        status = AcpiParseDsdAsDeviceProperties(outputBuffer, &properties);
        if (!NT_SUCCESS(status))
        {
            TraceWrite("AcpiParseDsdAsDeviceProperties-AXIC-failed", LEVEL_WARNING,
                TraceLoggingNTStatus(status));
            goto DeviceConfigDone;
        }

        status = AcpiDevicePropertiesQueryIntegerValue(properties, "snps,wr_osr_lmt", &valueI32);
        if (NT_SUCCESS(status) && valueI32 <= 0x0F)
        {
            context->config.wr_osr_lmt = static_cast<UINT8>(valueI32);
        }

        status = AcpiDevicePropertiesQueryIntegerValue(properties, "snps,rd_osr_lmt", &valueI32);
        if (NT_SUCCESS(status) && valueI32 <= 0x0F)
        {
            context->config.rd_osr_lmt = static_cast<UINT8>(valueI32);
        }

        status = AcpiDevicePropertiesQueryValue(properties, "snps,blen", &blenProperties);
        if (NT_SUCCESS(status) && blenProperties->Type == ACPI_METHOD_ARGUMENT_PACKAGE)
        {
            UINT8 blen = 0;
            unsigned count = 0;

            for (ACPI_METHOD_ARGUMENT const UNALIGNED* blenVal = nullptr;;)
            {
                status = AcpiPackageGetNextArgument(blenProperties, &blenVal);
                if (!NT_SUCCESS(status) ||
                    blenVal->Type != ACPI_METHOD_ARGUMENT_INTEGER ||
                    blenVal->DataLength != sizeof(UINT32))
                {
                    break;
                }

                count += 1;
                switch (blenVal->Argument)
                {
                case 4: blen |= 0x1; break;
                case 8: blen |= 0x2; break;
                case 16: blen |= 0x4; break;
                case 32: blen |= 0x8; break;
                case 64: blen |= 0x10; break;
                case 128: blen |= 0x20; break;
                case 256: blen |= 0x40; break;
                }
            }

            if (count != 0)
            {
                context->config.blen = blen;
            }
        }

    DeviceConfigDone:

        if (outputBuffer)
        {
            ExFreePoolWithTag(outputBuffer, ACPI_TAG_EVAL_OUTPUT_BUFFER);
            outputBuffer = nullptr;
        }
    }

    // SoC registers outside the controller (rk_eqos_soc.h). None on RK3576
    // and RK3588, or for a GMAC in no entry.

    if (context->soc != nullptr)
    {
        if (context->soc->SpeedClkPa != 0 && context->cruSpeedClk == nullptr)
        {
            PHYSICAL_ADDRESS pa;
            pa.QuadPart = static_cast<LONGLONG>(context->soc->SpeedClkPa);
            context->cruSpeedClk = static_cast<ULONG volatile*>(
                MmMapIoSpaceEx(pa, sizeof(ULONG), PAGE_READWRITE | PAGE_NOCACHE));
            if (context->cruSpeedClk == nullptr)
            {
                TraceWrite("MmMapIoSpaceEx-cru-failed", LEVEL_ERROR);
                status = STATUS_INSUFFICIENT_RESOURCES;
                goto Done;
            }
        }

        if (context->haveRgmiiDelays && context->grfCon == nullptr)
        {
            PHYSICAL_ADDRESS pa;
            pa.QuadPart = static_cast<LONGLONG>(context->soc->GrfCon0Pa);
            context->grfCon = static_cast<ULONG volatile*>(
                MmMapIoSpaceEx(pa, 2 * sizeof(ULONG), PAGE_READWRITE | PAGE_NOCACHE));
            if (context->grfCon == nullptr)
            {
                TraceWrite("MmMapIoSpaceEx-grf-failed", LEVEL_ERROR);
                status = STATUS_INSUFFICIENT_RESOURCES;
                goto Done;
            }

            // mainline dwmac-rk.c rk3568_set_to_rgmii, and phy_intf_sel.
            WRITE_REGISTER_ULONG(&context->grfCon[0],
                RkEqosGrfDelayValue(context->rgmiiTxDelay, context->rgmiiRxDelay));
            WRITE_REGISTER_ULONG(&context->grfCon[1], RK_EQOS_GRF_CON1_RGMII);
        }

        TraceWrite("DevicePrepareHardware-soc-registers", LEVEL_INFO,
            TraceLoggingBoolean(context->cruSpeedClk != nullptr, "cruSpeedClk"),
            TraceLoggingBoolean(context->haveRgmiiDelays, "rgmiiDelays"),
            TraceLoggingUInt32(context->rgmiiTxDelay, "txDelay"),
            TraceLoggingUInt32(context->rgmiiRxDelay, "rxDelay"));
    }

    // Create DMA enabler

    {
        auto const profile = context->feature1.AddressWidth == AddressWidth_32
            ? WdfDmaProfileScatterGather
            : WdfDmaProfileScatterGather64;
        WDF_DMA_ENABLER_CONFIG config;
        WDF_DMA_ENABLER_CONFIG_INIT(&config, profile, 16384);
        config.WdmDmaVersionOverride = 3;

        switch (context->feature1.AddressWidth)
        {
        case AddressWidth_32:
            config.AddressWidthOverride = 32;
            maxPhysicalAddress.QuadPart = 0xFFFFFFFF;
            break;
        case AddressWidth_40:
            config.AddressWidthOverride = 40;
            maxPhysicalAddress.QuadPart = 0xFFFFFFFFFF;
            break;
        case AddressWidth_48:
            config.AddressWidthOverride = 48;
            maxPhysicalAddress.QuadPart = 0xFFFFFFFFFFFF;
            break;
        default:
            TraceWrite("DevicePrepareHardware-AddressWidth-unknown", LEVEL_ERROR,
                TraceLoggingHexInt32(context->feature1.AddressWidth, "AddressWidth"));
            status = STATUS_DEVICE_CONFIGURATION_ERROR;
            goto Done;
        }

        status = WdfDmaEnablerCreate(device, &config, WDF_NO_OBJECT_ATTRIBUTES, &context->dma);
        if (!NT_SUCCESS(status))
        {
            TraceWrite("WdfDmaEnablerCreate-failed", LEVEL_ERROR,
                TraceLoggingNTStatus(status));
            goto Done;
        }
    }

    // Update adapter configuration.

    {
        NET_ADAPTER_LINK_LAYER_ADDRESS address;
        NET_ADAPTER_LINK_LAYER_ADDRESS_INIT(&address, sizeof(context->currentMacAddress), context->currentMacAddress);
        NetAdapterSetCurrentLinkLayerAddress(context->adapter, &address);
        NET_ADAPTER_LINK_LAYER_ADDRESS_INIT(&address, sizeof(context->permanentMacAddress), context->permanentMacAddress);
        NetAdapterSetPermanentLinkLayerAddress(context->adapter, &address);

        NET_ADAPTER_LINK_STATE linkState;
        NET_ADAPTER_LINK_STATE_INIT_DISCONNECTED(&linkState);
        NetAdapterSetLinkState(context->adapter, &linkState);

        NET_ADAPTER_LINK_LAYER_CAPABILITIES linkCaps;
        auto const maxSpeed = context->feature0.Gmii ? 1'000'000'000u : 100'000'000u;
        NET_ADAPTER_LINK_LAYER_CAPABILITIES_INIT(&linkCaps, maxSpeed, maxSpeed);
        NetAdapterSetLinkLayerCapabilities(context->adapter, &linkCaps);

        NetAdapterSetLinkLayerMtuSize(context->adapter, context->config.jumboFrame - 14);

        NET_ADAPTER_DMA_CAPABILITIES dmaCaps;
        NET_ADAPTER_DMA_CAPABILITIES_INIT(&dmaCaps, context->dma);
        dmaCaps.MaximumPhysicalAddress = maxPhysicalAddress;

        NET_ADAPTER_TX_CAPABILITIES txCaps;
#if DWC_EQOS_NETCX20
        // Not DMA mapped: NetAdapterCx 2.0 maps transmit buffers through the
        // HAL's scatter/gather path, and on Windows 10 that corrupted the
        // pool under load (bugcheck 0x13A in PutScatterGatherList, called
        // from TranslateMdlChainToDmaMappedFragmentRangeUseHal). The driver
        // copies each frame into its own write-combined slot (txqueue.cpp).
        NET_ADAPTER_TX_CAPABILITIES_INIT(&txCaps, QueuesSupported);
#else
        NET_ADAPTER_TX_CAPABILITIES_INIT_FOR_DMA(&txCaps, &dmaCaps, QueuesSupported);
#endif
        txCaps.MaximumNumberOfFragments = TxMaximumNumberOfFragments;

        // TODO: Driver-managed buffering + multi-descriptor receive would
        // reduce memory overhead of Jumbo Packets.
        NET_ADAPTER_RX_CAPABILITIES rxCaps;
#if DWC_EQOS_NETCX20
        // NetAdapterCx gives system-managed receive buffers as uncached common
        // buffers, which Windows 10 maps as Device memory: tcpip's misaligned
        // reads of a frame there fault (bugcheck 0x1E, 0x80000002). The HAL
        // makes every common buffer of a non-coherent device uncached, so
        // CacheEnabled does not help. The driver brings its own buffers,
        // write-combined (Normal non-cacheable on Windows 10 too).
        context->maxPhysicalAddress20 = maxPhysicalAddress;
        NET_ADAPTER_RX_CAPABILITIES_INIT_DRIVER_MANAGED(&rxCaps, AdapterReturnRxBuffer20, context->config.RxBufferSize(), QueuesSupported);
#else
        NET_ADAPTER_RX_CAPABILITIES_INIT_SYSTEM_MANAGED_DMA(&rxCaps, &dmaCaps, context->config.RxBufferSize(), QueuesSupported);
#endif

        NetAdapterSetDataPathCapabilities(context->adapter, &txCaps, &rxCaps);

#if DWC_EQOS_NETCX20

        // NetAdapterCx 2.0: one checksum offload switch, both directions; no
        // GSO or 802.1Q offload; the packet filter only through the preview
        // table (Net20FindPreviewFunctions).
        NET_ADAPTER_OFFLOAD_CHECKSUM_CAPABILITIES checksumCaps;
        NET_ADAPTER_OFFLOAD_CHECKSUM_CAPABILITIES_INIT(&checksumCaps,
            TRUE, TRUE, TRUE, AdapterOffloadSetChecksum);
        NetAdapterOffloadSetChecksumCapabilities(context->adapter, &checksumCaps);

        Net20PreviewFunctions preview;
        if (Net20FindPreviewFunctions(&preview))
        {
            NET20_PACKET_FILTER_CAPABILITIES packetFilterCaps = {};
            packetFilterCaps.Size = sizeof(packetFilterCaps);
            packetFilterCaps.SupportedPacketFilters =
                Net20PacketFilterFlagDirected |
                Net20PacketFilterFlagMulticast |
                Net20PacketFilterFlagAllMulticast |
                Net20PacketFilterFlagBroadcast |
                Net20PacketFilterFlagPromiscuous;
            packetFilterCaps.EvtSetPacketFilter = AdapterSetPacketFilter20;
            preview.setPacketFilterCapabilities(NetDriverGlobals, context->adapter, &packetFilterCaps);

            // Required with the packet filter: the translator calls the
            // multicast callback for every OID_802_3_MULTICAST_LIST.
            NET20_MULTICAST_CAPABILITIES multicastCaps = {};
            multicastCaps.Size = sizeof(multicastCaps);
            multicastCaps.MaximumMulticastAddresses = Net20MaxMulticastAddresses;
            multicastCaps.EvtSetMulticastList = AdapterSetMulticastList20;
            preview.setMulticastCapabilities(NetDriverGlobals, context->adapter, &multicastCaps);
        }

#else // DWC_EQOS_NETCX20

        // Note: If we don't claim support for everything, tcpip does not reliably bind.
        NET_ADAPTER_RECEIVE_FILTER_CAPABILITIES rxFilterCaps;
        NET_ADAPTER_RECEIVE_FILTER_CAPABILITIES_INIT(&rxFilterCaps, AdapterSetReceiveFilter);
        // Multicast is always offered: tcpip sets Directed | Multicast |
        // Broadcast and does not bind when that is refused. A MAC with no
        // spare address registers (RK3566/RK3568 GMAC: MacAddrCount 0) or a
        // list longer than its registers passes all multicast instead
        // (AdapterSetReceiveFilter).
        rxFilterCaps.MaximumMulticastAddresses = MulticastListMaximum;
        rxFilterCaps.SupportedPacketFilters =
            NetPacketFilterFlagDirected |
            NetPacketFilterFlagMulticast |
            NetPacketFilterFlagAllMulticast |
            NetPacketFilterFlagBroadcast |
            NetPacketFilterFlagPromiscuous;
        NetAdapterSetReceiveFilterCapabilities(context->adapter, &rxFilterCaps);

        NET_ADAPTER_OFFLOAD_TX_CHECKSUM_CAPABILITIES txChecksumCaps;
        NET_ADAPTER_OFFLOAD_TX_CHECKSUM_CAPABILITIES_INIT(&txChecksumCaps,
            NetAdapterOffloadLayer3FlagIPv4NoOptions |
            NetAdapterOffloadLayer3FlagIPv4WithOptions |
            NetAdapterOffloadLayer3FlagIPv6NoExtensions |
            NetAdapterOffloadLayer3FlagIPv6WithExtensions,
            AdapterOffloadSetTxChecksum);
        txChecksumCaps.Layer4Flags =
            NetAdapterOffloadLayer4FlagTcpNoOptions |
            NetAdapterOffloadLayer4FlagTcpWithOptions |
            NetAdapterOffloadLayer4FlagUdp;
        NetAdapterOffloadSetTxChecksumCapabilities(context->adapter, &txChecksumCaps);

        NET_ADAPTER_OFFLOAD_RX_CHECKSUM_CAPABILITIES rxChecksumCaps;
        NET_ADAPTER_OFFLOAD_RX_CHECKSUM_CAPABILITIES_INIT(&rxChecksumCaps,
            AdapterOffloadSetRxChecksum);
        NetAdapterOffloadSetRxChecksumCapabilities(context->adapter, &rxChecksumCaps);

        // Registered even without SAVLANINS: an adapter without it never got
        // its receive queue created on a TaishanPi 1M (NetAdapterCx tore it
        // down after the transmit queue, code 43). The transmit path leaves
        // tags out when the MAC cannot insert them.
        NET_ADAPTER_OFFLOAD_IEEE8021Q_TAG_CAPABILITIES ieee8021qCaps;
        NET_ADAPTER_OFFLOAD_IEEE8021Q_TAG_CAPABILITIES_INIT(&ieee8021qCaps,
            NetAdapterOffloadIeee8021PriorityTaggingFlag |
            NetAdapterOffloadIeee8021VlanTaggingFlag);
        NetAdapterOffloadSetIeee8021qTagCapabilities(context->adapter, &ieee8021qCaps);

        NET_ADAPTER_OFFLOAD_GSO_CAPABILITIES gsoCaps;
        NET_ADAPTER_OFFLOAD_GSO_CAPABILITIES_INIT(&gsoCaps,
            NetAdapterOffloadLayer3FlagIPv4NoOptions |
            NetAdapterOffloadLayer3FlagIPv4WithOptions |
            NetAdapterOffloadLayer3FlagIPv6NoExtensions |
            NetAdapterOffloadLayer3FlagIPv6WithExtensions,
            NetAdapterOffloadLayer4FlagUdp |
            NetAdapterOffloadLayer4FlagTcpNoOptions |
            NetAdapterOffloadLayer4FlagTcpWithOptions,
            TxMaximumOffloadSize,
            2, // MinimumSegmentCount
            AdapterOffloadSetGso);
        gsoCaps.Layer4HeaderOffsetLimit = TxLayer4HeaderOffsetLimit;
        NetAdapterOffloadSetGsoCapabilities(context->adapter, &gsoCaps);

#endif // DWC_EQOS_NETCX20
    }

    // Initialize adapter.

    {
        auto const regs = context->regs;

#if DWC_EQOS_NETCX20
        DeviceDump20(context, "prepare, before reset");
#endif
        status = DeviceReset(regs, context->currentMacAddress);
        if (!NT_SUCCESS(status))
        {
            goto Done;
        }

        Write32(&regs->Axi_Lpi_Entry_Interval, 15); // AutoAxiLpi after (interval + 1) * 64 clocks. Max value is 15.

        auto busMode = Read32(&regs->Dma_SysBus_Mode);
        busMode.EnableLpi = true;       // true = allow LPI, honor AXI LPI request.
        busMode.UnlockOnPacket = false; // false = Wake for any received packet, true = only wake for magic packet.
        busMode.AxiMaxWriteOutstanding = context->config.wr_osr_lmt;
        busMode.AxiMaxReadOutstanding = context->config.rd_osr_lmt;
        busMode.Reserved14 = context->config.mixed_burst; // ??? This is what the NetBSD driver does.
        busMode.AddressAlignedBeats = true; // Seemed to have fewer Rx FIFO overflows with this set to true.
        busMode.AutoAxiLpi = true;      // true = enter LPI after (Axi_Lpi_Entry_Interval + 1) * 64 idle clocks.
        busMode.BurstLengths = context->config.blen;
        busMode.FixedBurst = context->config.fixed_burst;
        // The DMA enabler and the descriptors use addresses wider than 32 bits
        // whenever the hardware supports them, but the DMA only decodes the
        // high bits with EAME set (mainline stmmac: dma_cfg->eame). Without
        // it a buffer above 4 GB is truncated; on RK3576, where DRAM starts at
        // 0x40000000, that lands outside DRAM and the DMA takes a fatal bus
        // error on the first descriptor.
        busMode.EnhancedAddressMode = context->feature1.AddressWidth != AddressWidth_32;
        Write32(&regs->Dma_SysBus_Mode, busMode);

        Write32(&regs->Mac_1us_Tic_Counter, DefaultCsrRate / 1'000'000u - 1);

        static_assert(QueueDescriptorSize % BusBytes == 0,
            "QueueDescriptorSize must be a multiple of bus width.");
        ChannelDmaControl_t dmaControl = {};
        dmaControl.DescriptorSkipLength = (QueueDescriptorSize - 16) / BusBytes;
        dmaControl.PblX8 = context->config.pblX8;
        Write32(&regs->Dma_Ch[0].Control, dmaControl);

        // Disable MMC counter interrupts.
        Write32(&regs->Mmc_Rx_Interrupt_Mask, 0xFFFFFFFF);  // RXWDOGP,RXFOVP,RXPAUSP,RXLENERP,RXOSIZEGP,RXCRCERP,RXMCGP,RXGOCT,RXGBOCT,RXGBPKT
        Write32(&regs->Mmc_Tx_Interrupt_Mask, 0xFFFFFFFF);  // TXPAUSP,TXGPKT,TXGOCT,TXCARERP,TXUFLOWERP,TXGBPKT,TXGBOCT
        Write32(&regs->Mmc_Ipc_Rx_Interrupt_Mask, 0xFFFFFFFF);
        Write32(&regs->Mmc_Fpe_Tx_Interrupt_Mask, 0xFFFFFFFF);
        Write32(&regs->Mmc_Fpe_Rx_Interrupt_Mask, 0xFFFFFFFF);
    }

    // Start adapter.

    status = NetAdapterStart(context->adapter);
    if (!NT_SUCCESS(status))
    {
        TraceWrite("NetAdapterStart-failed", LEVEL_ERROR,
            TraceLoggingNTStatus(status));
        goto Done;
    }

#if DWC_EQOS_NETCX20
    DeviceDump20(context, "prepare, adapter started");
#endif

Done:

    TraceEntryExitWithStatus(DevicePrepareHardware, LEVEL_INFO, status);
    return status;
}

static EVT_WDF_DEVICE_RELEASE_HARDWARE DeviceReleaseHardware;
__declspec(code_seg("PAGE"))
static NTSTATUS
DeviceReleaseHardware(
    _In_ WDFDEVICE device,
    _In_ WDFCMRESLIST resourcesTranslated)
{
    // PASSIVE_LEVEL
    PAGED_CODE();
    UNREFERENCED_PARAMETER(resourcesTranslated);

    auto const context = DeviceGetContext(device);
    if (context->regs != nullptr)
    {
#if DWC_EQOS_NETCX20
        DeviceDump20(context, "release");
#endif
        DeviceReset(context->regs, context->permanentMacAddress);
        MmUnmapIoSpace(context->regs, sizeof(*context->regs));
        context->regs = nullptr;
    }

    if (context->cruSpeedClk != nullptr)
    {
        MmUnmapIoSpace(const_cast<ULONG*>(context->cruSpeedClk), sizeof(ULONG));
        context->cruSpeedClk = nullptr;
    }

    if (context->grfCon != nullptr)
    {
        MmUnmapIoSpace(const_cast<ULONG*>(context->grfCon), 2 * sizeof(ULONG));
        context->grfCon = nullptr;
    }
    context->soc = nullptr;
    context->haveRgmiiDelays = false;

#if DWC_EQOS_NETCX20
    RxPool20Free(&context->rxPool20);
    TxBounce20Free(&context->txBounce20);
#endif

    TraceEntryExit(DeviceReleaseHardware, LEVEL_INFO);
    return STATUS_SUCCESS;
}

_IRQL_requires_max_(PASSIVE_LEVEL)
void
DeviceSetNotificationRxQueue(
    _Inout_ DeviceContext* context,
    _In_opt_ NETPACKETQUEUE rxQueue)
{
    // PASSIVE_LEVEL, nonpaged (resume path, raises IRQL)

    WdfSpinLockAcquire(context->queueLock); // PASSIVE_LEVEL --> DISPATCH_LEVEL
    context->rxQueue = rxQueue;
    WdfSpinLockRelease(context->queueLock); // DISPATCH_LEVEL --> PASSIVE_LEVEL

    if (rxQueue)
    {
        DeviceInterruptEnable(context, InterruptsRx);
    }
    else
    {
        DeviceInterruptDisable(context, InterruptsRx);
    }
}

_IRQL_requires_max_(PASSIVE_LEVEL)
void
DeviceSetNotificationTxQueue(
    _Inout_ DeviceContext* context,
    _In_opt_ NETPACKETQUEUE txQueue)
{
    // PASSIVE_LEVEL, nonpaged (resume path, raises IRQL)

    WdfSpinLockAcquire(context->queueLock); // PASSIVE_LEVEL --> DISPATCH_LEVEL
    context->txQueue = txQueue;
    WdfSpinLockRelease(context->queueLock); // DISPATCH_LEVEL --> PASSIVE_LEVEL

    if (txQueue)
    {
        DeviceInterruptEnable(context, InterruptsTx);
    }
    else
    {
        DeviceInterruptDisable(context, InterruptsTx);
    }

}

_IRQL_requires_max_(DISPATCH_LEVEL)
void
DeviceAddStatisticsRxQueue(
    _Inout_ DeviceContext* context,
    UINT32 ownDescriptors,
    UINT32 doneFragments)
{
    // DISPATCH_LEVEL
    context->rxOwnDescriptors += ownDescriptors;
    context->rxDoneFragments += doneFragments;
}

_IRQL_requires_max_(DISPATCH_LEVEL)
void
DeviceAddStatisticsTxQueue(
    _Inout_ DeviceContext* context,
    UINT32 doneFragments)
{
    // DISPATCH_LEVEL
    context->txDoneFragments += doneFragments;
}

__declspec(code_seg("PAGE"))
static void
DeviceCleanup(WDFOBJECT Object)
{
    PAGED_CODE();
    if (g_devices)
    {
        WdfWaitLockAcquire(g_devicesLock, nullptr);
        WdfCollectionRemove(g_devices, Object);
        WdfWaitLockRelease(g_devicesLock);
    }
}

__declspec(code_seg("PAGE"))
NTSTATUS
DeviceAdd(
    _In_ WDFDRIVER driver,
    _Inout_ PWDFDEVICE_INIT deviceInit)
{
    // PASSIVE_LEVEL
    PAGED_CODE();
    UNREFERENCED_PARAMETER(driver);

    NTSTATUS status;

    // Configure deviceInit

    status = NetDeviceInitConfig(deviceInit);
    if (!NT_SUCCESS(status))
    {
        TraceWrite("NetDeviceInitConfig-failed", LEVEL_ERROR,
            TraceLoggingNTStatus(status));
        goto Done;
    }

    {
        WDF_PNPPOWER_EVENT_CALLBACKS pnpPowerCallbacks;
        WDF_PNPPOWER_EVENT_CALLBACKS_INIT(&pnpPowerCallbacks);
        pnpPowerCallbacks.EvtDevicePrepareHardware = DevicePrepareHardware;
        pnpPowerCallbacks.EvtDeviceReleaseHardware = DeviceReleaseHardware;
        pnpPowerCallbacks.EvtDeviceD0Entry = DeviceD0Entry;
        pnpPowerCallbacks.EvtDeviceD0Exit = DeviceD0Exit;
        WdfDeviceInitSetPnpPowerEventCallbacks(deviceInit, &pnpPowerCallbacks);
    }

    // Create device.

    WDFDEVICE device;
    {
        WDF_OBJECT_ATTRIBUTES attributes;
        WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&attributes, DeviceContext);
        attributes.EvtCleanupCallback = DeviceCleanup;

        status = WdfDeviceCreate(&deviceInit, &attributes, &device);
        if (!NT_SUCCESS(status))
        {
            TraceWrite("WdfDeviceCreate-failed", LEVEL_ERROR,
                TraceLoggingNTStatus(status));
            goto Done;
        }

        if (g_devices)
        {
            WdfWaitLockAcquire(g_devicesLock, nullptr);
            (void)WdfCollectionAdd(g_devices, device); // Best-effort.
            WdfWaitLockRelease(g_devicesLock);
        }

        WdfDeviceSetAlignmentRequirement(device, FILE_BYTE_ALIGNMENT);

        WDF_DEVICE_STATE deviceState;
        WDF_DEVICE_STATE_INIT(&deviceState);
        deviceState.NotDisableable = WdfFalse;
        WdfDeviceSetDeviceState(device, &deviceState);
    }

    // Create device objects.

    {
        auto const context = DeviceGetContext(device);

        WDF_OBJECT_ATTRIBUTES attributes;
        WDF_OBJECT_ATTRIBUTES_INIT(&attributes);
        attributes.ParentObject = device;

        status = WdfSpinLockCreate(&attributes, &context->queueLock);
        if (!NT_SUCCESS(status))
        {
            TraceWrite("WdfSpinLockCreate-failed", LEVEL_ERROR,
                TraceLoggingNTStatus(status));
            goto Done;
        }

        WDF_WORKITEM_CONFIG workItemConfig;
        WDF_WORKITEM_CONFIG_INIT(&workItemConfig, DeviceLinkStateWorkItem);
        status = WdfWorkItemCreate(&workItemConfig, &attributes, &context->updateLinkStateWorkItem);
        if (!NT_SUCCESS(status))
        {
            TraceWrite("WdfWorkItemCreate-failed", LEVEL_ERROR,
                TraceLoggingNTStatus(status));
            goto Done;
        }

        context->devicePdo = WdfDeviceWdmGetPhysicalDevice(device);
    }

    // Create adapter.

    {
        auto const context = DeviceGetContext(device);
        auto const adapterInit = NetAdapterInitAllocate(device);
        if (adapterInit == nullptr)
        {
            TraceWrite("NetAdapterInitAllocate-failed", LEVEL_ERROR);
            status = STATUS_INSUFFICIENT_RESOURCES;
            goto Done;
        }

        NET_ADAPTER_DATAPATH_CALLBACKS callbacks;
        NET_ADAPTER_DATAPATH_CALLBACKS_INIT(&callbacks, AdapterCreateTxQueue, AdapterCreateRxQueue);
        NetAdapterInitSetDatapathCallbacks(adapterInit, &callbacks);

        WDF_OBJECT_ATTRIBUTES attributes;
        WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&attributes, AdapterContext);
        status = NetAdapterCreate(adapterInit, &attributes, &context->adapter);
        NetAdapterInitFree(adapterInit);
        if (!NT_SUCCESS(status))
        {
            TraceWrite("NetAdapterCreate-failed", LEVEL_ERROR,
                TraceLoggingNTStatus(status));
            goto Done;
        }

        auto const adapterContext = AdapterGetContext(context->adapter);
        NT_ASSERT(adapterContext->device == nullptr);
        adapterContext->device = device;
    }

Done:

    TraceEntryExitWithStatus(DeviceAdd, LEVEL_INFO, status);
    return status;
}

// Performance counter implementation: extract PERF_MAC_DATA from DeviceContext.
_IRQL_requires_max_(APC_LEVEL)
__declspec(code_seg("PAGE"))
static void
PerfDataInit(
    _In_ DeviceContext* context,
    _Out_ PERF_MAC_DATA* data)
{
    PAGED_CODE();

    data->Mac_Configuration = READ_REGISTER_NOFENCE_ULONG(&context->regs->Mac_Configuration.Value32);
#define READ_COUNTER(name) data->name = READ_REGISTER_NOFENCE_ULONG(&context->regs->name)
    READ_COUNTER(Tx_Packet_Count_Good_Bad);
    READ_COUNTER(Tx_Underflow_Error_Packets);
    READ_COUNTER(Tx_Carrier_Error_Packets);
    READ_COUNTER(Tx_Octet_Count_Good);
    READ_COUNTER(Tx_Packet_Count_Good);
    READ_COUNTER(Tx_Pause_Packets);
    READ_COUNTER(Rx_Packets_Count_Good_Bad);
    READ_COUNTER(Rx_Octet_Count_Good_Bad);
    READ_COUNTER(Rx_Octet_Count_Good);
    READ_COUNTER(Rx_Multicast_Packets_Good);
    READ_COUNTER(Rx_Crc_Error_Packets);
    READ_COUNTER(Rx_Oversize_Packets_Good);
    READ_COUNTER(Rx_Length_Error_Packets);
    READ_COUNTER(Rx_Pause_Packets);
    READ_COUNTER(Rx_Fifo_Overflow_Packets);
    READ_COUNTER(Rx_Watchdog_Error_Packets);
    READ_COUNTER(RxIPv4_Good_Packets);
    READ_COUNTER(RxIPv4_Header_Error_Packets);
    READ_COUNTER(RxIPv6_Good_Packets);
    READ_COUNTER(RxIPv6_Header_Error_Packets);
    READ_COUNTER(RxUdp_Error_Packets);
    READ_COUNTER(RxTcp_Error_Packets);
    READ_COUNTER(RxIcmp_Error_Packets);
    READ_COUNTER(RxIPv4_Header_Error_Octets);
    READ_COUNTER(RxIPv6_Header_Error_Octets);
    READ_COUNTER(RxUdp_Error_Octets);
    READ_COUNTER(RxTcp_Error_Octets);
    READ_COUNTER(RxIcmp_Error_Octets);
    READ_COUNTER(Mmc_Tx_Fpe_Fragment_Cntr);
    READ_COUNTER(Mmc_Tx_Hold_Req_Cntr);
    READ_COUNTER(Mmc_Rx_Packet_Smd_Err_Cntr);
    READ_COUNTER(Mmc_Rx_Packet_Assembly_OK_Cntr);
    READ_COUNTER(Mmc_Rx_Fpe_Fragment_Cntr);
#undef READ_COUNTER
}

// Performance counter implementation: extract PERF_DEBUG_DATA from DeviceContext.
_IRQL_requires_max_(APC_LEVEL)
__declspec(code_seg("PAGE"))
static void
PerfDataInit(
    _In_ DeviceContext* context,
    _Out_ PERF_DEBUG_DATA* data)
{
    PAGED_CODE();

    data->IsrHandled = context->isrHandled;
    data->IsrIgnored = context->isrIgnored;
    data->DpcLinkState = context->dpcLinkState;
    data->DpcRx = context->dpcRx;
    data->DpcTx = context->dpcTx;
    data->DpcAbnormalStatus = context->dpcAbnormalStatus;
    data->DpcFatalBusError = context->dpcFatalBusError;
    data->RxOwnDescriptors = context->rxOwnDescriptors;
    data->RxDoneFragments = context->rxDoneFragments;
    data->TxDoneFragments = context->txDoneFragments;
#if DWC_EQOS_NETCX20
    data->RxStarvedKicks = context->rxStarvedKicks;
#else
    data->RxStarvedKicks = 0;
#endif
}

// Implements the performance counter callback for a given DataType.
// Expects a PerfDataInit(DeviceContext*, DataType*) function to exist.
template<class DataType>
_IRQL_requires_max_(APC_LEVEL)
__declspec(code_seg("PAGE"))
static NTSTATUS NTAPI
PerfCallback(
    _In_ PCW_CALLBACK_TYPE type,
    _In_ PCW_CALLBACK_INFORMATION* info,
    _In_opt_ void* callbackContext)
{
    PAGED_CODE();
    UNREFERENCED_PARAMETER(callbackContext);

    if ((type == PcwCallbackEnumerateInstances || type == PcwCallbackCollectData) &&
        g_devices != nullptr)
    {
        auto const buffer = type == PcwCallbackCollectData
            ? info->CollectData.Buffer
            : info->EnumerateInstances.Buffer;

        DataType data = {};
        wchar_t nameBuffer[8];
        UNICODE_STRING nameString = {};
        nameString.Buffer = nameBuffer;
        nameString.Length = 0;
        nameString.MaximumLength = sizeof(nameBuffer);

        WdfWaitLockAcquire(g_devicesLock, nullptr);

        auto const count = WdfCollectionGetCount(g_devices);
        for (ULONG i = 0; i != count; i += 1)
        {
            auto const device = static_cast<WDFDEVICE>(WdfCollectionGetItem(g_devices, i));
            auto const context = DeviceGetContext(device);

            if (type == PcwCallbackCollectData)
            {
                PerfDataInit(context, &data);
            }

            RtlIntegerToUnicodeString(context->perfCounterDeviceId, 16, &nameString);

            // Inline the ctrpp-generated AddXXX function:
            PCW_DATA pcwData = { &data, sizeof(data) };
            (void)PcwAddInstance(buffer, &nameString, context->perfCounterDeviceId, 1, &pcwData); // Best-effort.
        }

        WdfWaitLockRelease(g_devicesLock);
    }

    return STATUS_SUCCESS;
}

_IRQL_requires_max_(PASSIVE_LEVEL)
__declspec(code_seg("INIT"))
void
DevicePerfRegister(_In_ WDFDRIVER driver)
{
    PAGED_CODE();
    NT_ASSERT(g_devicesLock == nullptr);
    NT_ASSERT(g_devices == nullptr);

    // This is all best-effort.
    // Driver should still run even if performance counters can't be registered.
    NTSTATUS status;

    WDF_OBJECT_ATTRIBUTES attributes;
    WDF_OBJECT_ATTRIBUTES_INIT(&attributes);
    attributes.ParentObject = driver;

    status = WdfWaitLockCreate(&attributes, &g_devicesLock);
    if (!NT_SUCCESS(status))
    {
        goto Done;
    }

    status = WdfCollectionCreate(&attributes, &g_devices);
    if (!NT_SUCCESS(status))
    {
        goto Done;
    }

    status = RegisterPERF_MAC_COUNTERSET(PerfCallback<PERF_MAC_DATA>, nullptr);
    g_perfMacRegistered = NT_SUCCESS(status);
    if (!NT_SUCCESS(status))
    {
        TraceWrite("RegisterPERF_MAC_COUNTERSET", LEVEL_WARNING,
            TraceLoggingNTStatus(status));
    }

    status = RegisterPERF_DEBUG_COUNTERSET(PerfCallback<PERF_DEBUG_DATA>, nullptr);
    g_perfDebugRegistered = NT_SUCCESS(status);
    if (!NT_SUCCESS(status))
    {
        TraceWrite("RegisterPERF_DEBUG_COUNTERSET", LEVEL_WARNING,
            TraceLoggingNTStatus(status));
    }

    status = STATUS_SUCCESS;

Done:

    TraceEntryExitWithStatus(DevicePerfRegister, LEVEL_INFO, status);
}

_IRQL_requires_max_(PASSIVE_LEVEL)
__declspec(code_seg("PAGE"))
void
DevicePerfUnregister()
{
    PAGED_CODE();

    if (g_perfDebugRegistered)
    {
        UnregisterPERF_DEBUG_COUNTERSET();
        g_perfDebugRegistered = false;
    }

    if (g_perfMacRegistered)
    {
        UnregisterPERF_MAC_COUNTERSET();
        g_perfMacRegistered = false;
    }

    if (g_devices)
    {
        WdfObjectDelete(g_devices);
        g_devices = nullptr;
    }

    if (g_devicesLock)
    {
        WdfObjectDelete(g_devicesLock);
        g_devicesLock = nullptr;
    }
}
