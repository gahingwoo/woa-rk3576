#ifndef _ROCKCHIP_TPLG
#define _ROCKCHIP_TPLG

#define RKTPLG_MAGIC '$RKC'

typedef struct _RK_TPLG {
	UINT32 magic;
	UINT32 length;
	char dma_name[32];
	UINT32 tx;
	UINT32 rx;
	char audio_tplg[32];
	UINT32 i2s_tx_route;
	UINT32 i2s_rx_route;
	UINT32 sai;		// "rockchip,sai": nonzero for the RK3576 SAI block
	UINT32 mclk_fs;		// "rockchip,mclk-fs": mclk / fs set by the firmware
	UINT32 trcm;		// I2S/TDM only: 0 separate TX and RX clocks, 1 RX
				// on the TX clocks ("rockchip,trcm-sync-tx-only"),
				// 2 TX on the RX clocks ("rockchip,trcm-sync-rx-only")
} RK_TPLG, *PRK_TPLG;

NTSTATUS GetRKTplg(WDFDEVICE FxDevice, RK_TPLG *rkTplg);
#endif