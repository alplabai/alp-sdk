// SPDX-License-Identifier: Apache-2.0
/*
 * Platform glue for the Synopsys DesignWare MAC (DWC-ETHERNET QoS, v4.x/5.x)
 * as integrated on the Alif Ensemble family (RMII MAC @ 0x4810_0000). Backs
 * the upstream Zephyr DWC Ethernet QoS *core*
 * (drivers/ethernet/dwc_mac/eth_dwc_ether_qos_core.c) on the Ensemble RTSS-HE /
 * RTSS-HP cores; upstream Zephyr v4.5 ships the core but NOT this Alif
 * platform glue, so we carry it here.
 *
 * Inspiration / structure from the upstream STM32H7X glue
 * (eth_dwmac_stm32h7x.c) and the Alif fork's eth_dwmac_alif_ensemble.c, which
 * are:
 *   Copyright (c) 2021 BayLibre SAS
 *   Copyright (C) 2025 Alif Semiconductor
 *
 * Copyright 2026 Alp Lab AB
 *
 * ============================== STATUS ==============================
 * ADR 0017 Tier-1.5 (in-tree thin glue over an UPSTREAM core) -- BENCH-VERIFIED
 * PASS on E8 (2026-06-17).
 *
 * Proven end-to-end on the E1M-AEN801 (Alif Ensemble E8, Cortex-M55-HE): the
 * aen-ethernet-link app pulled a real DHCP lease (192.168.10.137) off the bench
 * switch and was server-side REACHABLE (dnsmasq lease + ARP). The decisive fix
 * was a BUFFER-PLACEMENT one: the GMAC descriptor rings AND the net_buf packet
 * pool must live OFF the M55 DTCM (CPU-local alias 0x20000000, NOT on the GMAC
 * DMA's AXI path) and in the global on-chip SRAM0 @0x02000000 (CPU addr == DMA
 * addr) instead, with CONFIG_DCACHE=n so the CPU and the DMA master share a
 * coherent view -- see the descriptor-ring placement note + BUILD_ASSERT below.
 * That bench run used the whole-RAM-move mechanism, `chosen { zephyr,sram =
 * &sram0; }` -- moving ALL of main RAM to SRAM0, which is slower than DTCM for
 * everything that is not Ethernet-DMA traffic and intermittently broke the ISP.
 *
 * `memory-region` (below) is a narrower alternative -- only the
 * Ethernet-owned buffers move. Silicon-verified on E1M-AEN803 (bench run 202:
 * DHCP lease + ping, rings/pools in SRAM0, main RAM on DTCM, aen-ethernet-link
 * built from this exact mechanism). E1M-AEN801 is build-verified only (same E8
 * memory map, not itself benched); aen-evk-demo's use of this same mechanism
 * (sharing its 64 KiB SRAM0 window with separate JPEG buffers) is
 * build-verified only, not benched. An earlier, different prototype of this
 * same idea ran on silicon in scratch bench run 200 (a different app-level
 * relocation of net_pkt.c + this glue file, CONFIG_NOCACHE_MEMORY=y, and
 * different ring addresses than this mechanism uses).
 * The descriptor rings move via this node's `memory-region` DT property (see
 * alif,ethernet.yaml) and the net_buf pools via
 * CONFIG_ETH_DWMAC_ALIF_NET_BUF_IN_DMA_REGION (zephyr/CMakeLists.txt relocates
 * subsys/net/ip/net_pkt.c's DATA/BSS/NOINIT into the same region), while main
 * RAM stays on DTCM. A node without `memory-region` falls back to the original
 * whole-RAM-move behaviour: the rings inherit whatever `zephyr,sram` resolves
 * to.
 *
 * On the bench the RMII ref-clock came from the EXTERNAL 50 MHz oscillator
 * (ETH_CTRL refclk-select = external pin); the AUTO internal-PLL fallback path
 * is real code but was NOT the verified path.
 *
 * KEPT in-tree, NOT retired onto the sdk-alif fork: the fork forked the DWMAC
 * *core* (its local_to_global() is patched into the core's address path), so
 * consuming the fork's ETH_DWMAC_ALIF would drag a divergent core onto the
 * tree and violate alp-sdk's one-upstream-base invariant. And upstream
 * Kconfig.dwmac ships no Ensemble path (STM32-gated platform; the other path
 * is MMU-gated and the Cortex-M55 has an MPU, not an MMU; hal_alif ships no
 * GMAC library) -- so retiring this glue would be an UNCONDITIONAL silent
 * Ethernet loss on the upstream-only AEN build. This is the legitimate
 * Tier-1.5 case, not a fork-driver copy. See docs/adr/0017.
 *
 * Ported from alifsemi/zephyr_alif's drivers/ethernet/eth_dwmac_alif_ensemble.c
 * (Apache-2.0) and adapted to the glue interface of the DWMAC core shipped in
 * OUR pinned upstream Zephyr v4.4. The MAC/DMA register writes are transcribed
 * verbatim from that source and from eth_dwmac_priv.h; no register value has
 * been invented. It RUNS ON REAL SILICON (E8 bench, 2026-06-17: DHCP lease +
 * server-side REACHABLE). It cannot build under native_sim (Cortex-M55 target),
 * so CI cannot exercise it; the build-only twister regression in
 * examples/aen/aen-ethernet-link/testcase.yaml compile-checks the wire-up on
 * the real board target instead (filtered out of the native_sim PR gate).
 *
 * Compatible: `alif,ethernet` (+ `snps,dwmac`).
 * Driver:  zephyr/drivers/ethernet/eth_dwmac_alif_ensemble.c
 * Binding: zephyr/dts/bindings/ethernet/alif,ethernet.yaml
 *
 * ------------------------ core vs fork-glue notes ------------------------
 * The upstream core differs from the fork core the original glue was written
 * against, so this port deviates from the fork glue in these ways, which MUST
 * stay in sync with whatever core is on the tree:
 *
 *   1. PORTED to Zephyr 4.5's DWC Ethernet QoS core (alp-sdk#2995), which
 *      replaced the old eth_dwmac.c core: the platform hooks take the
 *      `struct device *` (dwmac_bus_init(dev), dwmac_platform_init(dev)), the
 *      MMIO base, PHY device and clock live in a `struct dwmac_config`, and the
 *      station MAC comes from net_eth_mac_load(). The register writes are
 *      unchanged. NOT yet re-run on silicon after the 4.5 port.
 *
 *   2. The core does PHY management through Zephyr's generic PHY API
 *      (phy_link_callback_set(); MAC speed/duplex from the PHY's
 *      phy_link_state). This glue populates dwmac_config.phy_dev from the DT
 *      `phy-handle`, like the upstream platform glues. With a fixed-link child
 *      PHY node (ethernet-phy-fixed-link, no MDIO) this is enough to bring the
 *      link up; a managed PHY sits on the child `mdio` node (upstream
 *      snps,dwmac-mdio driver).
 *
 *   3. ADDRESS TRANSLATION. The fork core wrapped every descriptor/buffer
 *      pointer in hal_alif's local_to_global() (soc_memory_map.h) to convert an
 *      M55 ITCM/DTCM-local address into the global bus address the Ethernet DMA
 *      master sees. The upstream core does NOT call local_to_global() on the
 *      non-MMU path -- it hands the raw CPU virtual address to the DMA.
 *      Therefore the descriptor rings AND the net_buf packet pool MUST live in
 *      memory whose CPU-virtual address EQUALS its DMA-global address -- i.e.
 *      in shared SRAM accessed through its global alias, NOT in TCM. We place
 *      the descriptor rings below, in the DT node's `memory-region` when one is
 *      given -- uncached only because CONFIG_DCACHE=n is required
 *      unconditionally on this silicon (BUILD_ASSERT below), not because the
 *      section itself is tagged nocache. CONFIG_ETH_DWMAC_ALIF_NET_BUF_IN_DMA_REGION
 *      (zephyr/CMakeLists.txt) relocates the net_buf pool (subsys/net/ip/net_pkt.c)
 *      into the same region -- the DT/Kconfig layer owns that placement, not
 *      this driver. This is the one behavioural gap vs. the fork and is
 *      called out in the report.
 */

#define DT_DRV_COMPAT alif_ethernet

#define LOG_MODULE_NAME dwmac_plat_alif
#define LOG_LEVEL       CONFIG_ETHERNET_LOG_LEVEL
#include <zephyr/logging/log.h>
LOG_MODULE_REGISTER(LOG_MODULE_NAME);

#include <zephyr/kernel.h>
#include <zephyr/net/ethernet.h>
#include <zephyr/drivers/pinctrl.h>
#include <zephyr/drivers/clock_control.h>
#include <zephyr/sys/sys_io.h>
#include <zephyr/sys/util.h>
#include <zephyr/irq.h>
#include <zephyr/linker/devicetree_regions.h>
#include <zephyr/sys/device_mmio.h>

#include "eth_dwmac_priv.h" /* upstream drivers/ethernet/dwc_mac private header */

/*
 * RMII 50 MHz reference-clock source select.  The GMAC DMA software-reset
 * (DMA_MODE.SWR) will not complete unless a 50 MHz RMII reference clock is
 * running, so the source MUST be selected before the core resets the MAC.  The
 * upstream alif clock controller programs ALIF_ETHERNET_CLK (peripheral-clock
 * enable) but has NO path to this ref-clk source mux, so the glue programs it
 * directly.  ETH_CTRL = CLKCTL_PER_MST base 0x4903F000 + 0x80; bit 4 selects
 * 0 = external REFCLK pin (P11_0 input) / 1 = internal 50 MHz PLL.  Register +
 * bit transcribed from the Apache-2.0 zephyr_alif fork
 * (ALIF_ETH_RMII_{REFCLK_PIN,PLL_CLK_50M}, alif_ensemble_clocks.h); no value is
 * invented.
 *
 * Default (CONFIG_..._AUTO): try the external pin (production wiring), then
 * fall back to the internal PLL if no external clock is present -- detected by
 * whether a GMAC DMA soft-reset can complete.  Bench-verified on the E8
 * (2026-06-17): the E1M-AEN801 bench board feeds the PHY a real EXTERNAL 50 MHz
 * RMII oscillator, so the AUTO probe's first try (external REFCLK pin) succeeds
 * and the MAC reset completes -- the verified path is the EXTERNAL source.  The
 * internal-PLL fallback branch is real code but was NOT exercised on this bench;
 * it remains bench-unverified.  The two FORCE_* Kconfig options skip the probe
 * and pin a single source (FORCE_EXTERNAL matches the verified bench wiring).
 */
#define ALIF_ETH_CTRL_REG 0x4903F080U
#define ALIF_ETH_CTRL_RMII_REFCLK_SEL BIT(4)

/* Bounded DMA-soft-reset probe: ~2 ms budget (a clocked GMAC clears SWR within
 * a few cycles; an unclocked one never does). */
#define DWMAC_RMII_PROBE_TRIES 200
#define DWMAC_RMII_PROBE_STEP_US 10

static bool dwmac_dma_reset_completes(const struct device *dev)
{
	DWMAC_REG_WRITE(DMA_MODE, DMA_MODE_SWR);
	for (int i = 0; i < DWMAC_RMII_PROBE_TRIES; i++) {
		if (!(DWMAC_REG_READ(DMA_MODE) & DMA_MODE_SWR)) {
			return true;
		}
		k_busy_wait(DWMAC_RMII_PROBE_STEP_US);
	}
	return false;
}

/*
 * Select the RMII ref-clock source.  Runs in dwmac_bus_init (before the core's
 * own MAC reset).  Requires pinctrl already applied so the external REFCLK pin
 * is routed for the probe.
 */
static void dwmac_select_rmii_refclk(const struct device *dev)
{
	if (IS_ENABLED(CONFIG_ETH_DWMAC_ALIF_RMII_REFCLK_INTERNAL_PLL)) {
		sys_set_bits(ALIF_ETH_CTRL_REG, ALIF_ETH_CTRL_RMII_REFCLK_SEL);
		LOG_INF("RMII ref-clk: internal 50 MHz PLL (forced)");
		return;
	}
	if (IS_ENABLED(CONFIG_ETH_DWMAC_ALIF_RMII_REFCLK_EXTERNAL)) {
		sys_clear_bits(ALIF_ETH_CTRL_REG, ALIF_ETH_CTRL_RMII_REFCLK_SEL);
		LOG_INF("RMII ref-clk: external pin P11_0 (forced)");
		return;
	}

	/* AUTO: external first, fall back to the internal PLL if no clock. */
	sys_clear_bits(ALIF_ETH_CTRL_REG, ALIF_ETH_CTRL_RMII_REFCLK_SEL);
	if (dwmac_dma_reset_completes(dev)) {
		LOG_INF("RMII ref-clk: external pin P11_0 (auto)");
		return;
	}
	sys_set_bits(ALIF_ETH_CTRL_REG, ALIF_ETH_CTRL_RMII_REFCLK_SEL);
	LOG_INF("RMII ref-clk: external absent -> internal 50 MHz PLL (auto)");
}

PINCTRL_DT_INST_DEFINE(0);
static const struct pinctrl_dev_config *eth_pcfg = PINCTRL_DT_INST_DEV_CONFIG_GET(0);

/*
 * The Alif clock controller (`alif,clockctrl`, upstream
 * drivers/clock_control/clock_control_alif.c) uses `#clock-cells = <1>` with a
 * single `clkid` cell. The node's `clocks = <&clockctrl ALIF_ETHERNET_CLK>`
 * encodes the module/register/bit in that cell; it is handed to the core as
 * dwmac_config.mac_clk (the MDIO driver also reads the CSR rate through it).
 */
int dwmac_bus_init(const struct device *dev)
{
	const struct dwmac_config *cfg = dev->config;
	int ret;

	/* check clock-controller availability */
	if (!device_is_ready(cfg->clock)) {
		LOG_ERR("clock controller not ready");
		return -ENODEV;
	}

	/* Enable the Ethernet clock from the Alif clock manager */
	ret = clock_control_on(cfg->clock, cfg->mac_clk);
	if (ret != 0) {
		LOG_ERR("failed to enable ethernet clock (%d)", ret);
		return ret;
	}

	/* Route the RMII pins (REFCLK/MDIO/MDC/RXD/TXD/RST) to the MAC first, so
	 * the external REFCLK pin is connected for the ref-clk source probe.
	 */
	ret = pinctrl_apply_state(eth_pcfg, PINCTRL_STATE_DEFAULT);
	if (ret != 0) {
		LOG_ERR("could not configure ethernet pins (%d)", ret);
		return ret;
	}

	/*
	 * Select the RMII 50 MHz reference-clock source BEFORE the core resets
	 * the MAC -- the DMA soft-reset stalls without a running ref-clock (the
	 * "unable to reset hardware" failure). AUTO probes external then falls
	 * back to the internal PLL; see dwmac_select_rmii_refclk above.
	 */
	dwmac_select_rmii_refclk(dev);

	return 0;
}

/*
 * Descriptor rings in SRAM the GMAC DMA can actually reach, uncached because
 * CONFIG_DCACHE=n is required unconditionally on this silicon (BUILD_ASSERT
 * below) -- NOT because the section below is itself tagged nocache. The
 * Ensemble M55 cores have a data cache; the DWMAC DMA is not cache-coherent,
 * so the descriptor rings (and the packet buffers, owned by the net_buf pool
 * placement) must be uncached. We follow the upstream STM32 glue convention
 * rather than the fork's `__alif_ns_section` (a fork-/linker-specific section
 * that does not exist on the upstream + hal_alif base). See the
 * address-translation note in the file header: with the upstream core these
 * rings MUST resolve to the same address for the CPU and the DMA, i.e. they
 * must land in shared SRAM via its global alias, NEVER the M55 DTCM
 * (CPU-local alias 0x20000000, not on the GMAC DMA's AXI path).
 *
 * PLACEMENT (silicon-verified on E1M-AEN803, bench run 202: DHCP lease +
 * ping, rings/pools in SRAM0, main RAM on DTCM; E1M-AEN801 is build-verified
 * only -- the same E8 memory map, not itself benched. A different, earlier
 * prototype of this same idea ran on silicon in scratch bench run 200, with a
 * different app-level relocation of net_pkt.c + this glue file,
 * CONFIG_NOCACHE_MEMORY=y, and different ring addresses than this mechanism):
 * when the DT node carries a `memory-region` (see alif,ethernet.yaml), the
 * rings are placed directly in that region's linker section -- e.g.
 * SRAM0_NOINIT -- via
 * Z_GENERIC_SECTION(LINKER_DT_NODE_REGION_NAME(...)), independent of wherever
 * `zephyr,sram` points main RAM. Pair this with
 * CONFIG_ETH_DWMAC_ALIF_NET_BUF_IN_DMA_REGION so the net_buf pools
 * (subsys/net/ip/net_pkt.c, __noinit) land in the same region: only the
 * Ethernet-owned buffers move off DTCM, the rest of main RAM stays there
 * (faster, and would no longer trip the intermittent ISP breakage the
 * whole-RAM move caused). Without `memory-region` the rings fall back to
 * inheriting whatever `zephyr,sram` resolves to -- the original whole-RAM-move
 * behaviour (`chosen { zephyr,sram = &sram0; }` in the board overlay).
 *
 * These rings AND the net_buf packet pool MUST live in the global on-chip
 * SRAM0 (sram@2000000, @0x02000000), NEVER in the M55 DTCM -- buffers left
 * there are invisible to the DMA and no frame moves in either direction (the
 * original no-link, root-caused on the bench, E8 2026-06-17). This is the
 * upstream-core placement gap (the core hands the raw CPU pointer to the DMA,
 * no local_to_global translation), so correct placement is enforced at the
 * DT/board layer, not computed in this glue.
 *
 * No `__nocache` arm: the driver's BUILD_ASSERT below requires CONFIG_DCACHE=n
 * unconditionally (the E8 D-cache maintenance loop hangs -- there is no
 * nocache-region escape hatch on this silicon), so a nocache attribute here
 * would be redundant at best -- and, combined with a `memory-region`'s
 * explicit linker section, `__nocache`'s own section placement conflicts with
 * it and fails to build when CONFIG_NOCACHE_MEMORY=y. `memory-region` gives
 * the SRAM0 section; otherwise the rings get plain default placement.
 */
#if DT_INST_NODE_HAS_PROP(0, memory_region)
#define __desc_mem \
	Z_GENERIC_SECTION(LINKER_DT_NODE_REGION_NAME(DT_INST_PHANDLE(0, memory_region))) \
	__aligned(4)
#else
#define __desc_mem __aligned(4)
#endif

/*
 * Coherency guard for the descriptor rings / DMA buffers. Unlike a platform
 * where a nocache *region* is a viable escape hatch, the E8 D-cache
 * maintenance loop HANGS on this silicon (see
 * scripts/bench/aen/aen-bench-shared.conf), so the only coherent option is a
 * fully-disabled data cache. Reject the silent-corruption build (cache on,
 * cache-incoherent DMA) at build time -- it would compile but move garbage.
 * The memory-region-vs-DTCM placement itself is a devicetree /
 * `chosen zephyr,sram` fact the linker resolves to a runtime address, so it
 * cannot be asserted here.
 */
BUILD_ASSERT(!IS_ENABLED(CONFIG_DCACHE),
             "eth_dwmac_alif: the E8 D-cache maintenance loop hangs on this "
             "silicon (scripts/bench/aen/aen-bench-shared.conf) -- set "
             "CONFIG_DCACHE=n, and either keep the ethernet node's memory-region "
             "(default: &sram0) or, if you've deleted it, pin zephyr,sram=&sram0 "
             "instead -- NEVER both (zephyr/CMakeLists.txt FATAL_ERRORs on that "
             "combination) -- so the GMAC DMA can reach its buffers");

static struct dwmac_dma_desc dwmac_tx_descs[NB_TX_DESCS] __desc_mem;
static struct dwmac_dma_desc dwmac_rx_descs[NB_RX_DESCS] __desc_mem;

/*
 * Station MAC address source -- standard Zephyr ethernet-controller
 * semantics (upstream dts/bindings/ethernet/ethernet-controller.yaml):
 *
 *   - `zephyr,random-mac-address` set (the SoC-dtsi default): generate a
 *     per-boot random locally-administered address via the upstream
 *     net_eth_mac_load() helper, so two AEN801 units never come up with the
 *     same MAC (#246).  Per the upstream binding, any `local-mac-address`
 *     is IGNORED while this flag is set.
 *   - flag absent: use `local-mac-address` verbatim (per-unit provisioning:
 *     a board/provisioning overlay deletes the flag and supplies the real
 *     address -- see the ethernet node comment in
 *     zephyr/dts/alif/ensemble_e8_peripherals.dtsi).
 *
 * The 02:01:56 prefix keeps the OUI-style locally-administered convention
 * of this repo's existing bench MAC 02:01:56:78:43:21 (first three octets,
 * e.g. tests/hil/aen801-evk/eth_mac_init/app.overlay); net_eth_mac_load()
 * sets the locally-administered bit regardless.  No real vendor OUI is
 * invented here.
 */
#define DWMAC_ALIF_LAA_B0 0x02
#define DWMAC_ALIF_LAA_B1 0x01
#define DWMAC_ALIF_LAA_B2 0x56

BUILD_ASSERT(DT_INST_PROP(0, zephyr_random_mac_address) ||
                 DT_INST_NODE_HAS_PROP(0, local_mac_address),
             "eth_dwmac_alif: the ethernet node needs zephyr,random-mac-address "
             "or a local-mac-address");

int dwmac_platform_init(const struct device *dev)
{
	struct dwmac_priv *p = dev->data;
	struct net_eth_mac_config mac_cfg = NET_ETH_MAC_DT_INST_CONFIG_INIT(0);

	p->tx_descs = dwmac_tx_descs;
	p->rx_descs = dwmac_rx_descs;

	/*
	 * Basic per-platform MAC + DMA configuration (transcribed verbatim from
	 * the Alif fork glue):
	 *   MAC_CONF: PS (port-select = MII/RMII 10/100), FES (100 Mbps),
	 *             DM (full duplex) -- the RMII default; the core overrides
	 *             these from the PHY link callback once a PHY is present.
	 *   DMA_SYSBUS_MODE: AAL (address-aligned beats) | FB (fixed burst).
	 */
	DWMAC_REG_WRITE(MAC_CONF,
			MAC_CONF_PS |
			MAC_CONF_FES |
			MAC_CONF_DM);
	DWMAC_REG_WRITE(DMA_SYSBUS_MODE,
			DMA_SYSBUS_MODE_AAL |
			DMA_SYSBUS_MODE_FB);

	/* set up IRQ (the core unmasks the DMA channel IRQs in iface_init) */
	IRQ_CONNECT(DT_INST_IRQN(0), DT_INST_IRQ(0, priority), dwmac_isr,
		    DEVICE_DT_INST_GET(0), 0);
	irq_enable(DT_INST_IRQN(0));

	/* Station MAC: per-boot random locally-administered address by
	 * default (keeping this repo's 02:01:56 prefix), DT local-mac-address
	 * when a provisioning overlay pins one (see the source-selection
	 * comment above).
	 */
	if (mac_cfg.type == NET_ETH_MAC_RANDOM && mac_cfg.addr_len == 0U) {
		mac_cfg.addr[0] = DWMAC_ALIF_LAA_B0;
		mac_cfg.addr[1] = DWMAC_ALIF_LAA_B1;
		mac_cfg.addr[2] = DWMAC_ALIF_LAA_B2;
		mac_cfg.addr_len = 3U;
	}

	return net_eth_mac_load(&mac_cfg, p->mac_addr);
}

/* Our private device instance */
static const struct dwmac_config dwmac_config = {
	DEVICE_MMIO_ROM_INIT(DT_DRV_INST(0)),
	/*
	 * Generic PHY device from the DT `phy-handle`. May be a managed PHY
	 * sitting on an MDIO bus, or a fixed-link PHY (no MDIO). DEVICE_DT_GET_OR_NULL
	 * yields NULL when no phy-handle is present, in which case the core skips
	 * PHY link management entirely and leaves the MAC at its static
	 * MAC_CONF speed/duplex (set above).
	 */
	.phy_dev = DEVICE_DT_GET_OR_NULL(DT_INST_PHANDLE(0, phy_handle)),
	.clock = DEVICE_DT_GET(DT_INST_CLOCKS_CTLR(0)),
	.mac_clk = (clock_control_subsys_t)DT_INST_CLOCKS_CELL(0, clkid),
};

static struct dwmac_priv dwmac_instance;

ETH_NET_DEVICE_DT_INST_DEFINE(0,
			      dwmac_probe,
			      NULL,
			      &dwmac_instance,
			      &dwmac_config,
			      CONFIG_ETH_INIT_PRIORITY,
			      &dwmac_api,
			      NET_ETH_MTU);
