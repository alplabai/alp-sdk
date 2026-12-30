/*
 * Copyright (c) 2015 Intel Corporation.
 * Copyright (c) 2023 Synopsys, Inc. All rights reserved.
 * Copyright (c) 2023 Meta Platforms
 * Copyright (c) 2024 Alif Semiconductor
 * Copyright (c) 2026 Alp Lab AB
 *
 * SPDX-License-Identifier: Apache-2.0
 *
 * ====== ADR 0017 Tier-2 (vendored fork-driver copy, INTERIM) ======
 * hal_alif ships no SSI library, so this is the one genuine vendored driver copy.
 * Retire onto the sdk-alif fork compatible once spi0 is repointed + bench-verified
 * . See docs/adr/0017-alp-sdk-over-the-vendor-sdk.md.
 * ==================================================================
 *
 * Alif Ensemble DWC_ssi SPI driver -- vendored verbatim from the Apache-2.0
 * zephyr_alif fork (drivers/spi/spi_dw.c) so it survives a `west update`, then
 * carried on upstream Zephyr v4.4 + hal_alif (no fork). Only mechanical edits
 * vs the fork source:
 *   - DT_DRV_COMPAT snps_designware_spi -> alif_dwc_ssi_spi  (distinct compatible
 *     so this does NOT collide with upstream's DW-apb-SSI spi_dw, which owns
 *     "snps,designware-spi" and would double-instantiate);
 *   - #include "spi_dw.h"/"spi_dw_regs.h" -> the renamed vendored headers;
 *   - LOG module spi_dw -> spi_dw_alif;
 *   - CONFIG_SPI_DW_USE_DMA -> CONFIG_SPI_DW_ALIF_USE_DMA.
 * spi_context.h is the UNMODIFIED upstream header, reached via the CMake
 * include-path (zephyr/drivers/spi); every spi_context_* call it uses is
 * signature-stable in v4.4. vendor-ext, BENCH-UNVERIFIED (compiles + links on
 * the E8 he target; runtime CS scheme / DMA / clock-rate are bench follow-ups).
 */

#define DT_DRV_COMPAT alif_dwc_ssi_spi

/* spi_dw_alif.c - Designware DWC_ssi SPI driver implementation */

#define LOG_LEVEL CONFIG_SPI_LOG_LEVEL
#include <zephyr/logging/log.h>
LOG_MODULE_REGISTER(spi_dw_alif);

/* Max push/pull iterations in the polled master loop before declaring a stall. */
#define SPI_DW_POLL_GUARD 4000000u

#include <errno.h>

#include <zephyr/kernel.h>
#include <zephyr/arch/cpu.h>

#include <zephyr/device.h>
#include <zephyr/init.h>
#include <zephyr/pm/device.h>

#include <zephyr/sys/sys_io.h>
#include <zephyr/cache.h>
#include <zephyr/sys/util.h>

#include <zephyr/pm/device.h>
#include <zephyr/pm/policy.h>


#ifdef CONFIG_IOAPIC
#include <zephyr/drivers/interrupt_controller/ioapic.h>
#endif

#include <zephyr/drivers/spi.h>
#include "spi_rtio.h"
#include <zephyr/irq.h>

#include "spi_dw_alif.h"
#include "spi_context.h"

#ifdef CONFIG_PINCTRL
#include <zephyr/drivers/pinctrl.h>
#endif

#ifdef CONFIG_SPI_DW_ALIF_USE_DMA
#include <zephyr/drivers/dma.h>
#include "spi_dw_alif_dma_burst.h"
#define SPI_DW_DMA_FULL_DUPLEX 2
#define SPI_DW_DMA_SEMAPHORE_COUNT SPI_DW_DMA_FULL_DUPLEX
#endif

/*
 * Alif Ensemble SoC-integration register that selects master vs slave mode for
 * the four DWC_ssi instances.  The DWC_ssi macrocell's own CTRLR0.SSI_IS_MST bit
 * is gated by this SoC wrapper: until the per-instance master-mode bit here is
 * set, the controller stays in slave mode and never drives SCLK as a master
 * (TX FIFO fills but nothing shifts).  Per-instance layout (from the Apache-2.0
 * zephyr_alif fork soc_common.{c,h} -- CLKCTRL_PER_SLV base 0x4902F000 + 0x28):
 *   bit n      (0..3) : SSI<n> master-mode enable
 *   bit 8+n    (8..11): SSI<n> SS (slave-select) value
 * Confirm the value against the Alif Ensemble TRM clock chapter.
 */
#define ALIF_CLKCTRL_PER_SLV_SSI_CTRL 0x4902F028U
#define ALIF_SSI_CTRL_MST_BIT(idx) BIT(idx)
#define ALIF_SSI_CTRL_SS_VAL_BIT(idx) BIT((idx) + 8U)

/*
 * CLKCTL_PER_SLV EXPMST0_CTRL (offset 0x0 of the same block, AE822 HWRM
 * §8.3.5.3.1).  Bit 31 IPCLK_FORCE forces the expansion-master peripheral
 * FUNCTIONAL clocks on, bypassing clock gating.  The dtsi models ALIF_SPI_CLK
 * as a frequency-only dummy (no gate reg), so nothing else enables the SSI
 * functional clock -- on a COLD power-on the SSI clock stays gated off and the
 * controller generates NO SCLK even though spi_transceive() returns success
 * (it only appeared to work after a J-Link reset, which left the clock on from
 * prior state).  Forcing IPCLK on at init makes SCLK generate on a cold boot.
 */
#define ALIF_CLKCTRL_PER_SLV_EXPMST0_CTRL 0x4902F000U
#define ALIF_EXPMST0_IPCLK_FORCE BIT(31)

static inline bool spi_dw_is_slave(struct spi_dw_data *spi)
{
	return (IS_ENABLED(CONFIG_SPI_PERIPHERAL) &&
		spi_context_is_peripheral(&spi->ctx));
}

static void completed(const struct device *dev, int error)
{
	struct spi_dw_data *spi = dev->data;
	struct spi_context *ctx = &spi->ctx;
#ifdef CONFIG_SPI_DW_ALIF_USE_DMA
	const struct spi_dw_config *info = dev->config;
#endif

	if (error) {
		goto out;
	}

	if (spi_context_tx_on(&spi->ctx) ||
	    spi_context_rx_on(&spi->ctx)) {
		return;
	}

out:
	/* need to give time for FIFOs to drain before issuing more commands.
	 *
	 * Bounded: this runs on EVERY transfer, PIO and DMA, in thread context, so
	 * a wedged macrocell used to hang the calling thread outright.  The other
	 * polled loops in this file already carry SPI_DW_POLL_GUARD; this one was
	 * missed (#1819).  There is nothing useful to return from here -- the
	 * transfer is already being completed -- so log and carry on tearing down
	 * rather than spin. */
	{
		uint32_t guard = 0;

		while (test_bit_sr_busy(dev)) {
			if (++guard > SPI_DW_POLL_GUARD) {
				LOG_ERR("SR[BUSY] never cleared; tearing down anyway");
				break;
			}
		}
	}

	/* Disabling interrupts */
	write_imr(dev, DW_SPI_IMR_MASK);
	/* Disabling the controller */
	clear_bit_ssienr(dev);

#ifdef CONFIG_SPI_DW_ALIF_USE_DMA
	if (info->dma_rx.enabled || info->dma_tx.enabled) {
		/* Disable DMA */
		write_dmacr(dev, 0);
	}
#endif
	if (!spi_dw_is_slave(spi)) {
		if (spi_cs_is_gpio(ctx->config)) {
			spi_context_cs_control(ctx, false);
		} else {
			write_ser(dev, 0);
		}
	} else {
		uint32_t reg_data = read_ctrlr0(dev);

		reg_data &= (spi->dwc_ssi) ? ~DWC_SSI_SPI_CTRLR0_SLV_OE : ~DW_SPI_CTRLR0_SLV_OE;
		write_ctrlr0(dev, reg_data);
	}

	LOG_DBG("SPI transaction completed %s error",
		    error ? "with" : "without");

	spi_context_complete(&spi->ctx, dev, error);
}

static void push_data(const struct device *dev)
{
	const struct spi_dw_config *info = dev->config;
	struct spi_dw_data *spi = dev->data;
	uint32_t data = 0U;
	uint32_t f_tx;

	if (spi_context_rx_on(&spi->ctx)) {
		f_tx = info->fifo_depth - read_txflr(dev) -
			read_rxflr(dev);
		if ((int)f_tx < 0) {
			f_tx = 0U; /* if rx-fifo is full, hold off tx */
		}
	} else {
		f_tx = info->fifo_depth - read_txflr(dev);
	}

	while (f_tx) {
		if (spi_context_tx_buf_on(&spi->ctx)) {
			switch (spi->dfs) {
			case 1:
				data = UNALIGNED_GET((uint8_t *)
						     (spi->ctx.tx_buf));
				break;
			case 2:
				data = UNALIGNED_GET((uint16_t *)
						     (spi->ctx.tx_buf));
				break;
			case 4:
				data = UNALIGNED_GET((uint32_t *)
						     (spi->ctx.tx_buf));
				break;
			}
		} else if (spi_context_rx_on(&spi->ctx)) {
			/* No need to push more than necessary */
			if ((int)(spi->ctx.rx_len - spi->fifo_diff) <= 0) {
				break;
			}

			data = 0U;
		} else if (spi_context_tx_on(&spi->ctx)) {
			data = 0U;
		} else {
			/* Nothing to push anymore */
			break;
		}

		write_dr(dev, data);

		spi_context_update_tx(&spi->ctx, spi->dfs, 1);
		spi->fifo_diff++;

		f_tx--;
	}

	if (!spi_context_tx_on(&spi->ctx)) {
		/* prevents any further interrupts demanding TX fifo fill */
		write_txftlr(dev, 0);
	}
}

static void pull_data(const struct device *dev)
{
	const struct spi_dw_config *info = dev->config;
	struct spi_dw_data *spi = dev->data;

	while (read_rxflr(dev)) {
		uint32_t data = read_dr(dev);

		if (spi_context_rx_buf_on(&spi->ctx)) {
			switch (spi->dfs) {
			case 1:
				UNALIGNED_PUT(data, (uint8_t *)spi->ctx.rx_buf);
				break;
			case 2:
				UNALIGNED_PUT(data, (uint16_t *)spi->ctx.rx_buf);
				break;
			case 4:
				UNALIGNED_PUT(data, (uint32_t *)spi->ctx.rx_buf);
				break;
			}
		}

		spi_context_update_rx(&spi->ctx, spi->dfs, 1);
		spi->fifo_diff--;
	}

	if (!spi->ctx.rx_len && spi->ctx.tx_len < info->fifo_depth) {
		write_rxftlr(dev, spi->ctx.tx_len - 1);
	} else if (read_rxftlr(dev) >= spi->ctx.rx_len) {
		write_rxftlr(dev, spi->ctx.rx_len - 1);
	}
}

#ifdef CONFIG_SPI_DW_ALIF_USE_DMA
static void spi_dw_dma_callback(const struct device *dma_dev, void *user_data,
	uint32_t channel, int status)
{
	const struct device *dev = (const struct device *)user_data;
	struct spi_dw_data *spi = dev->data;

	/*
	 * Always preserve the first error in dma_cb_status.
	 * Always signal the waiting thread for both RX and TX completions.
	 */
	if (status < 0) {
		LOG_ERR("SPI:%p dma:%p ch:%d callback error: %d", dev, dma_dev, channel, status);
	}

	if (spi->dma_cb_status == 0) {
		spi->dma_cb_status = status;
	}
	k_sem_give(&spi->dma_sem);
}

/**
 * Enable DMA channels based on transfer requirements
 */
static void spi_dw_dma_enable_channels(const struct device *dev,
				      const struct spi_buf_set *tx_bufs,
				      const struct spi_buf_set *rx_bufs)
{
	const struct spi_dw_config *info = dev->config;
	uint32_t reg_data = read_dmacr(dev);

	/* Determine buffer counts safely */
	size_t tx_count = tx_bufs ? tx_bufs->count : 0;
	size_t rx_count = rx_bufs ? rx_bufs->count : 0;

	if (info->dma_tx.enabled && tx_count) {
		reg_data |= DW_SPI_DMACR_TDMAE;
	}
	if (info->dma_rx.enabled && rx_count) {
		reg_data |= DW_SPI_DMACR_RDMAE;
	}

	clear_bit_ssienr(dev);
	write_dmacr(dev, reg_data);
	set_bit_ssienr(dev);
}

/**
 * Check if there's more data to transfer
 */
static bool spi_dw_dma_has_more_data(const struct spi_dw_dma_state *state)
{
	return (state->tx_idx < state->tx_count) || (state->rx_idx < state->rx_count);
}

/**
 * Setup RX DMA channel for current chunk
 */
/* Reuse an already-built PL330 descriptor when only addresses/length differ.
 *
 * dma_config() on this PL330 constructs a microcode program; dma_reload() only
 * rewrites source_address / dest_address / block_size on the descriptor already
 * there (dma_pl330_alif.c: three field stores).  Every steady-state CC3501E
 * bridge frame reprograms the SAME channel, direction, burst, width and buffers,
 * so that rebuild was pure per-transfer overhead -- and it is why DMA measured
 * SLOWER than PIO here despite moving identical bytes (113 kB/s vs 678 kB/s at
 * ~1.7 KB payloads). */
static bool spi_dw_dma_try_reload(const struct device           *dev,
                                  uint32_t                       ch,
                                  struct spi_dw_dma_shape       *shape,
                                  const struct dma_config       *cfg,
                                  const struct dma_block_config *blk)
{
	const struct spi_dw_config *info = dev->config;

	if (!shape->valid || shape->burst != cfg->dest_burst_length ||
	    shape->dfs != cfg->source_data_size || shape->dir != cfg->channel_direction ||
	    shape->slot != cfg->dma_slot || shape->src_adj != blk->source_addr_adj ||
	    shape->dst_adj != blk->dest_addr_adj) {
		return false;
	}

	return dma_reload(info->dma_dev,
	                  ch,
	                  (uint32_t)blk->source_address,
	                  (uint32_t)blk->dest_address,
	                  blk->block_size) == 0;
}

static void spi_dw_dma_cache_shape(struct spi_dw_dma_shape       *shape,
                                   const struct dma_config       *cfg,
                                   const struct dma_block_config *blk)
{
	shape->valid   = true;
	shape->burst   = cfg->dest_burst_length;
	shape->dfs     = cfg->source_data_size;
	shape->dir     = cfg->channel_direction;
	shape->slot    = cfg->dma_slot;
	shape->src_adj = blk->source_addr_adj;
	shape->dst_adj = blk->dest_addr_adj;
}

/*
 * ONE shared dummy object per direction, file scope.
 *
 * transceive() hands these addresses to the setup_{rx,tx}_channel() helpers
 * when a transfer has no buffer for that direction (RX-only / TX-only, or a
 * NULL spi_buf.buf skip entry).  The helpers recognise them by ADDRESS, so
 * both sides must compare against the very same object.  Function-local
 * statics of the same name are distinct objects, so the comparison never
 * matched: the dummy was treated as a real buffer, the DMA incremented
 * through the neighbouring .bss at burst > 1, and the RX path flushed and
 * invalidated cache lines over that unrelated memory.
 *
 * A dummy hit means: fixed-address (non-incrementing) DMA, burst 1, and no
 * cache maintenance.
 */
static uint32_t spi_dw_dma_dummy_tx = 0xFF;
static uint32_t spi_dw_dma_dummy_rx;

static int spi_dw_dma_setup_rx_channel(const struct device *dev,
				       struct dma_config *dma_cfg,
				       struct dma_block_config *dma_block_cfg,
				       void *rx_ptr, size_t chunk)
{
	const struct spi_dw_config *info = dev->config;
	uint32_t dw_spi_rxftlr_dflt = (info->fifo_depth * 1) / 2;
	uint32_t burstlen = spi_dw_dma_burst_for_chunk(dw_spi_rxftlr_dflt, chunk, rx_ptr == &spi_dw_dma_dummy_rx);
	int ret;

	write_dmardlr(dev, burstlen - 1);
	dma_cfg->dest_burst_length = burstlen;
	dma_cfg->source_burst_length = burstlen;
	dma_cfg->channel_direction = PERIPHERAL_TO_MEMORY;
	dma_cfg->dma_slot = info->dma_rx.periph;
	dma_block_cfg->source_address = (mm_reg_t)DEVICE_MMIO_GET(dev) + DW_SPI_REG_DR;
	dma_block_cfg->dest_address = (uintptr_t)rx_ptr;
	dma_block_cfg->dest_addr_adj = (rx_ptr == &spi_dw_dma_dummy_rx) ?
		DMA_ADDR_ADJ_NO_CHANGE : DMA_ADDR_ADJ_INCREMENT;
	dma_block_cfg->source_addr_adj = DMA_ADDR_ADJ_NO_CHANGE;

	struct spi_dw_data *spi_d = dev->data;

	if (!spi_dw_dma_try_reload(
	        dev, info->dma_rx.ch, &spi_d->dma_state.rx_shape, dma_cfg, dma_block_cfg)) {
		ret = dma_config(info->dma_dev, info->dma_rx.ch, dma_cfg);
		if (ret < 0) {
			LOG_ERR("SPI:%p dma_config %p failed %d\n", dev, info->dma_dev, ret);
			spi_d->dma_state.rx_shape.valid = false;
			return ret;
		}
		spi_dw_dma_cache_shape(&spi_d->dma_state.rx_shape, dma_cfg, dma_block_cfg);
	}

	/*
	 * The PL330 is programmed non-cacheable and non-snooping:
	 * dma_pl330_config_channel() writes CC_CCTRL_MODIFIABLE_VALUE = 0x2 into
	 * both cache-control fields of DMA_CCRn, i.e. AxCACHE = 0b0010, Normal
	 * non-cacheable non-bufferable (HWRM 12.2.4.3.15).  So it neither snoops
	 * nor allocates and software maintenance is mandatory for any buffer in
	 * cacheable memory -- and this driver did none at all (#1830).
	 *
	 * RX: clean+invalidate the destination BEFORE the transfer.  Cleaning
	 * first matters because a dirty line evicted mid-DMA would overwrite bytes
	 * the controller had already delivered; invalidating means the post-DMA
	 * read misses to memory.  The transfer loop invalidates this buffer again
	 * once the transfer completes, to drop anything speculative prefetch
	 * pulled in during the transfer window -- see the post-completion
	 * invalidate after spi_dw_dma_wait_completion().
	 */
	if (rx_ptr != &spi_dw_dma_dummy_rx) {
		sys_cache_data_flush_and_invd_range(rx_ptr, chunk * spi_d->dfs);
	}

	ret = dma_start(info->dma_dev, info->dma_rx.ch);
	if (ret < 0) {
		LOG_ERR("SPI:%p dma_start %p failed %d\n", dev, info->dma_dev, ret);
		return ret;
	}

	return 0;
}

/**
 * Setup TX DMA channel for current chunk
 */
static int spi_dw_dma_setup_tx_channel(const struct device *dev,
				       struct dma_config *dma_cfg,
				       struct dma_block_config *dma_block_cfg,
				       const void *tx_ptr, size_t chunk)
{
	const struct spi_dw_config *info = dev->config;
	uint32_t dw_spi_txftlr_dflt = (info->fifo_depth * 1) / 2;
	uint32_t burst_length;
	int ret;

	/*
	 * DMATDLR gets the raw, unreduced half-FIFO default, deliberately NOT
	 * burst_length below.  DMATDLR is a low watermark (dma_tx_req asserts
	 * once the TX FIFO holds <= DMATDLR entries), not a burst count -- the
	 * only hardware constraint is DMATDLR + burst <= fifo_depth, which the
	 * unreduced default already satisfies for every burst this function can
	 * compute.  A #1818 follow-up briefly programmed burst_length into
	 * DMATDLR instead, on the assumption the two had to match; that was
	 * reverted on review for lack of bench evidence.  See
	 * spi_dw_alif_dma_burst.h for the full rationale and the
	 * CONFIG_SPI_DW_ALIF_DMA_MIN_LEN comment in
	 * examples/aen/aen-cc3501e-bringup/prj.conf for the open question this
	 * left behind.
	 */
	write_dmatdlr(dev, dw_spi_txftlr_dflt);

	burst_length = spi_dw_dma_burst_for_chunk(dw_spi_txftlr_dflt, chunk, tx_ptr == &spi_dw_dma_dummy_tx);
	dma_cfg->source_burst_length = burst_length;
	dma_cfg->dest_burst_length = burst_length;

	dma_cfg->channel_direction = MEMORY_TO_PERIPHERAL;
	dma_cfg->dma_slot = info->dma_tx.periph;

	dma_block_cfg->source_address = (uintptr_t)tx_ptr;
	dma_block_cfg->dest_address = (mm_reg_t)DEVICE_MMIO_GET(dev) + DW_SPI_REG_DR;
	dma_block_cfg->dest_addr_adj = DMA_ADDR_ADJ_NO_CHANGE;
	dma_block_cfg->source_addr_adj = (tx_ptr == &spi_dw_dma_dummy_tx) ?
		DMA_ADDR_ADJ_NO_CHANGE : DMA_ADDR_ADJ_INCREMENT;

	struct spi_dw_data *spi_d = dev->data;

	if (!spi_dw_dma_try_reload(
	        dev, info->dma_tx.ch, &spi_d->dma_state.tx_shape, dma_cfg, dma_block_cfg)) {
		ret = dma_config(info->dma_dev, info->dma_tx.ch, dma_cfg);
		if (ret < 0) {
			LOG_ERR("SPI:%p dma_config %p failed %d\n", dev, info->dma_dev, ret);
			spi_d->dma_state.tx_shape.valid = false;
			return ret;
		}
		spi_dw_dma_cache_shape(&spi_d->dma_state.tx_shape, dma_cfg, dma_block_cfg);
	}

	/* TX: clean the source so the non-snooping DMAC reads what the CPU wrote,
	 * rather than whatever was in SRAM before the dirty lines were evicted
	 * (#1830).  See the RX path above for the AxCACHE citation. */
	if (tx_ptr != &spi_dw_dma_dummy_tx) {
		sys_cache_data_flush_range((void *)tx_ptr, chunk * spi_d->dfs);
	}

	ret = dma_start(info->dma_dev, info->dma_tx.ch);
	if (ret < 0) {
		LOG_ERR("SPI:%p dma_start %p failed %d\n", dev, info->dma_dev, ret);
		return ret;
	}

	return 0;
}

/**
 * Wait for DMA completion and check for errors
 */
static int spi_dw_dma_wait_completion(const struct device *dev,
				      const struct spi_dw_dma_state *state)
{
	struct spi_dw_data *spi = dev->data;
	uint8_t expected_completions = (state->is_tx_req && state->is_rx_req) ?
		SPI_DW_DMA_FULL_DUPLEX : 1;

	for (uint8_t i = 0; i < expected_completions; i++) {
		/*
		 * Bounded, not K_FOREVER: this is where every stall on the DMA path
		 * used to terminate -- a dropped completion callback (see
		 * spi_dw_dma_cleanup()) left the caller's thread blocked for the life
		 * of the image with no way to report it (#1819).  A timeout turns
		 * that into an -ETIMEDOUT the caller can act on.
		 */
		if (k_sem_take(&spi->dma_sem, K_MSEC(CONFIG_SPI_DW_ALIF_DMA_TIMEOUT_MS)) != 0) {
			LOG_ERR("DMA completion %u/%u timed out after %d ms",
			        i + 1U,
			        expected_completions,
			        CONFIG_SPI_DW_ALIF_DMA_TIMEOUT_MS);
			return -ETIMEDOUT;
		}

		/* Check for IRQ error first, then DMA error */
		if (spi->ctx.sync_status < 0) {
			return spi->ctx.sync_status;
		} else if (spi->dma_cb_status < 0) {
			return spi->dma_cb_status;
		}
	}

	return 0;
}

/**
 * Clean up DMA resources on error
 */
static void spi_dw_dma_cleanup(const struct device *dev, int error)
{
	const struct spi_dw_config *info = dev->config;
	struct spi_dw_data *spi = dev->data;

	if (error < 0) {
		if (info->dma_rx.enabled) {
			dma_stop(info->dma_dev, info->dma_rx.ch);
		}
		if (info->dma_tx.enabled) {
			dma_stop(info->dma_dev, info->dma_tx.ch);
		}

		/*
		 * dma_stop() tears down the event-router callback mapping --
		 * dma_alif_evtrtr_stop() clears channel_map[ch].in_use and
		 * orig_callback on success, and dma_pl330_transfer_stop() returns 0
		 * whether it killed a running channel or found it already idle, so
		 * this always happens.  dma_config() is the ONLY place that mapping
		 * is re-registered.
		 *
		 * The descriptor-reuse cache used to survive that: the next transfer
		 * with a matching shape took the dma_reload() fast path, skipped
		 * dma_config(), and its completion hit the "Callback for unmapped
		 * physical channel" branch in evtrtr_callback_wrapper() -- which
		 * returns WITHOUT k_sem_give().  The caller then blocked in
		 * spi_dw_dma_wait_completion() forever.  One DMA error wedged the
		 * driver for good (#1819).
		 */
		spi->dma_state.rx_shape.valid = false;
		spi->dma_state.tx_shape.valid = false;
	}

	completed(dev, error);
	spi->dma_cb_status = 0;
}

static int spi_dw_dma_transceive(const struct device *dev,
		      const struct spi_buf_set *tx_bufs,
		      const struct spi_buf_set *rx_bufs)
{
	const struct spi_dw_config *info = dev->config;
	struct spi_dw_data *spi = dev->data;
	struct spi_dw_dma_state *state = &spi->dma_state;
	int ret = 0;

	/* Initialize transfer state in device data */
	state->tx_idx = 0;
	state->rx_idx = 0;
	state->tx_off = 0;
	state->rx_off = 0;
	state->tx_count = tx_bufs ? tx_bufs->count : 0;
	state->rx_count = rx_bufs ? rx_bufs->count : 0;

	state->is_fullduplex = state->tx_count && state->rx_count;
	state->is_tx_req = state->is_fullduplex || state->tx_count;
	state->is_rx_req = state->is_fullduplex || state->rx_count;

	/* Enable DMA channels */
	spi_dw_dma_enable_channels(dev, tx_bufs, rx_bufs);

	/* Do a dummy write in case of rx only */
	if (!spi_dw_is_slave(spi) && (!tx_bufs || !tx_bufs->buffers)) {
		write_dr(dev, 0x0);
	}

	/* ctx.sync_status latches the last error from spi_dw_isr() and from
	 * completed() in cleanup, and spi_dw_dma_wait_completion() returns it --
	 * but nothing cleared it, so a transfer that got past a previous failure
	 * reported that failure's status instead of its own (#1819). */
	spi->ctx.sync_status = 0;

	/* Main transfer loop */
	while (spi_dw_dma_has_more_data(state)) {
		/* Reset semaphore before each chunk transfer */
		k_sem_reset(&spi->dma_sem);
		const struct spi_buf *txb = (tx_bufs && state->tx_idx < state->tx_count) ?
						&tx_bufs->buffers[state->tx_idx] : NULL;
		const struct spi_buf *rxb = (rx_bufs && state->rx_idx < state->rx_count) ?
						&rx_bufs->buffers[state->rx_idx] : NULL;
		size_t tx_len = txb ? txb->len - state->tx_off : 0;
		size_t rx_len = rxb ? rxb->len - state->rx_off : 0;
		size_t tx_words = tx_len / spi->dfs;
		size_t rx_words = rx_len / spi->dfs;
		size_t chunk = (tx_words && rx_words) ?
					MIN(tx_words, rx_words) : (tx_words ? tx_words : rx_words);

		/* Keep each chunk a MULTIPLE of the default burst.
		 *
		 * spi_dw_dma_calculate_burst_length() shrinks the burst until it divides
		 * the chunk exactly -- it has to, because the DW SSI raises its DMA
		 * request on a FIFO watermark, so a final partial burst would never
		 * request and the transfer would hang.  The consequence is brutal for an
		 * ODD chunk: the burst collapses all the way to 1, i.e. ONE DMA
		 * transaction per byte.  That is the measured 15723 us for a 512-byte
		 * bridge payload (~55x its 286 us of wire time) that made the whole DMA
		 * path look broken and got it disabled behind
		 * CONFIG_SPI_DW_ALIF_DMA_MIN_LEN.
		 *
		 * Real bridge sizes hit it constantly -- reply payload is data_len + 1,
		 * so about half of all frames are odd: 1723 -> burst 1, 487 -> burst 1.
		 *
		 * Splitting the aligned bulk from the short tail keeps the bulk at the
		 * full burst and leaves at most (burst - 1) items for a final chunk,
		 * which the loop handles on its next pass.  No hang, no per-byte DMA. */
		{
			const size_t dflt_burst = (info->fifo_depth * 1) / 2;

			if (dflt_burst > 1u && chunk > dflt_burst && (chunk % dflt_burst) != 0u) {
				chunk -= (chunk % dflt_burst);
			}
		}

		if (chunk == 0) {
			if (tx_len == 0 && txb) {
				state->tx_idx++;
				state->tx_off = 0;
			}
			if (rx_len == 0 && rxb) {
				state->rx_idx++;
				state->rx_off = 0;
			}
			continue;
		}

		const void *tx_ptr = (txb && txb->buf) ?
					(uint8_t *)txb->buf + state->tx_off : (uint8_t *)&spi_dw_dma_dummy_tx;
		void *rx_ptr = (rxb && rxb->buf) ?
					(uint8_t *)rxb->buf + state->rx_off : (uint8_t *)&spi_dw_dma_dummy_rx;

		/* Setup DMA for this chunk */
		struct dma_config dma_cfg = { 0 };
		struct dma_block_config dma_block_cfg = { 0 };

		dma_cfg.block_count = 1U;
		dma_cfg.dma_callback = spi_dw_dma_callback;
		dma_cfg.error_callback_dis = 1U;
		dma_cfg.user_data = (void *)dev;
		dma_cfg.head_block = &dma_block_cfg;
		dma_cfg.source_data_size = dma_cfg.dest_data_size = spi->dfs;
		dma_block_cfg.block_size = chunk * spi->dfs;

		if (info->dma_rx.enabled && state->is_rx_req) {
			ret = spi_dw_dma_setup_rx_channel(dev, &dma_cfg,
							 &dma_block_cfg, rx_ptr, chunk);
			if (ret < 0) {
				goto dma_out;
			}
		}

		if (info->dma_tx.enabled && state->is_tx_req) {
			ret = spi_dw_dma_setup_tx_channel(dev, &dma_cfg,
							 &dma_block_cfg, tx_ptr, chunk);
			if (ret < 0) {
				goto dma_out;
			}
		}

		/* Wait for DMA completion and check for errors */
		ret = spi_dw_dma_wait_completion(dev, state);
		if (ret < 0) {
			goto dma_out;
		}

		/* RX: invalidate the destination AFTER the controller has written it.
		 * The pre-transfer clean+invalidate in spi_dw_dma_setup_rx_channel()
		 * is not sufficient on its own: the CPU may speculatively prefetch
		 * this buffer during the transfer window, and any line pulled in then
		 * holds pre-DMA bytes.  Without this the caller can read stale data
		 * back from a completed transfer, which is a silent wrong-data bug
		 * rather than a visible failure (#1830).
		 */
		if (state->is_rx_req && rx_ptr != (void *)&spi_dw_dma_dummy_rx) {
			sys_cache_data_invd_range(rx_ptr, chunk * spi->dfs);
		}

		state->tx_off += chunk * spi->dfs;
		state->rx_off += chunk * spi->dfs;

		/* Update spi->ctx for TX and RX after each chunk (chunk is in words) */
		if (state->is_tx_req) {
			spi_context_update_tx(&spi->ctx, spi->dfs, chunk);
		}
		if (state->is_rx_req) {
			spi_context_update_rx(&spi->ctx, spi->dfs, chunk);
		}

		if (state->tx_off >= (txb ? txb->len : 0)) {
			state->tx_idx++;
			state->tx_off = 0;
		}
		if (state->rx_off >= (rxb ? rxb->len : 0)) {
			state->rx_idx++;
			state->rx_off = 0;
		}
	}

dma_out:
	spi_dw_dma_cleanup(dev, ret);
	return ret;
}
#endif /* CONFIG_SPI_DW_ALIF_USE_DMA */

static int spi_dw_configure(const struct device *dev,
			    struct spi_dw_data *spi,
			    const struct spi_config *config)
{
	const struct spi_dw_config *info = dev->config;
	uint32_t ctrlr0 = 0U, clk_freq;
	int32_t ret;

	LOG_DBG("%p (prev %p)", config, spi->ctx.config);

	if (spi_context_configured(&spi->ctx, config)) {
		/* Nothing to do */
		return 0;
	}

	/*
	 * set clock frequency from clock_frequency property if valid,
	 * otherwise, get clock frequency from clock manager
	 */
	clk_freq = info->clock_frequency;

	if (!clk_freq) {
		if (!device_is_ready(info->clock_dev)) {
			LOG_ERR("Clock dev not ready");
			return -EINVAL;
		}
		ret = clock_control_configure(info->clock_dev, info->clock_subsys, NULL);
		if (ret != 0) {
			return -EINVAL;
		}
		ret = clock_control_on(info->clock_dev, info->clock_subsys);
		if (ret != 0 && ret != -EALREADY) {
			return -EINVAL;
		}
		ret = clock_control_get_rate(info->clock_dev,
					   info->clock_subsys,
					   &clk_freq);
		if (ret != 0) {
			LOG_ERR("Failed to get clock rate (err %d)", ret);
			return -EINVAL;
		}
		LOG_INF("clk control config clk freq :%u", clk_freq);
	}

	if (config->operation & SPI_HALF_DUPLEX) {
		LOG_ERR("Half-duplex not supported");
		return -ENOTSUP;
	}

	/* Verify if requested op mode is relevant to this controller */
	if (config->operation & SPI_OP_MODE_PERIPHERAL) {
		if (!(info->serial_target)) {
			LOG_ERR("Slave mode not supported");
			return -ENOTSUP;
		}
	} else {
		if (info->serial_target) {
			LOG_ERR("Master mode not supported");
			return -ENOTSUP;
		}
	}

	if ((config->operation & SPI_TRANSFER_LSB) ||
	    (IS_ENABLED(CONFIG_SPI_EXTENDED_MODES) &&
	     (config->operation & (SPI_LINES_DUAL |
				   SPI_LINES_QUAD | SPI_LINES_OCTAL)))) {
		LOG_ERR("Unsupported configuration");
		return -EINVAL;
	}

	if (info->max_xfer_size < SPI_WORD_SIZE_GET(config->operation)) {
		LOG_ERR("Max xfer size is %u, word size of %u not allowed",
			info->max_xfer_size, SPI_WORD_SIZE_GET(config->operation));
		return -ENOTSUP;
	}

	/* Word size */
	if (info->max_xfer_size == 32) {
		if (spi->dwc_ssi) {
			ctrlr0 |= DW_SPI_CTRLR0_DFS_16(SPI_WORD_SIZE_GET(config->operation));
		} else {
			ctrlr0 |= DW_SPI_CTRLR0_DFS_32(SPI_WORD_SIZE_GET(config->operation));
		}
	} else {
		ctrlr0 |= DW_SPI_CTRLR0_DFS_16(SPI_WORD_SIZE_GET(config->operation));
	}

	/* Setting SSI_IS_MST in CTRLR0 if it is dwc_ssi on AHB */
	if (!(config->operation & SPI_OP_MODE_PERIPHERAL) && spi->dwc_ssi) {
		ctrlr0 |= DWC_SSI_SPI_IS_MST_BIT;
	}

	/* Determine how many bytes are required per-frame */
	spi->dfs = SPI_WS_TO_DFS(SPI_WORD_SIZE_GET(config->operation));

	/* SPI mode */
	if (SPI_MODE_GET(config->operation) & SPI_MODE_CPOL) {
		ctrlr0 |= (spi->dwc_ssi) ? DWC_SSI_SPI_CTRLR0_SCPOL : DW_SPI_CTRLR0_SCPOL;
	}

	if (SPI_MODE_GET(config->operation) & SPI_MODE_CPHA) {
		ctrlr0 |= (spi->dwc_ssi) ? DWC_SSI_SPI_CTRLR0_SCPH : DW_SPI_CTRLR0_SCPH;
	}

	if (SPI_MODE_GET(config->operation) & SPI_MODE_LOOP) {
		ctrlr0 |= (spi->dwc_ssi) ? DWC_SSI_SPI_CTRLR0_SRL : DW_SPI_CTRLR0_SRL;
	}

	/* Installing the configuration */
	write_ctrlr0(dev, ctrlr0);

	/* At this point, it's mandatory to set this on the context! */
	spi->ctx.config = config;

	LOG_DBG("clk freq :%u", clk_freq);

	if (!spi_dw_is_slave(spi)) {
		/* Baud rate and Slave select, for master only */
		write_baudr(dev, SPI_DW_CLK_DIVIDER(clk_freq,
						    config->frequency));
		write_ser(dev, 1 << config->peripheral);
	}

	if (spi_dw_is_slave(spi)) {
		LOG_DBG("Installed slave config %p:"
			    " ws/dfs %u/%u, mode %u/%u/%u",
			    config,
			    SPI_WORD_SIZE_GET(config->operation), spi->dfs,
			    (SPI_MODE_GET(config->operation) &
			     SPI_MODE_CPOL) ? 1 : 0,
			    (SPI_MODE_GET(config->operation) &
			     SPI_MODE_CPHA) ? 1 : 0,
			    (SPI_MODE_GET(config->operation) &
			     SPI_MODE_LOOP) ? 1 : 0);
	} else {
		LOG_DBG("Installed master config %p: freq %uHz (div = %u),"
			    " ws/dfs %u/%u, mode %u/%u/%u, slave %u",
			    config, config->frequency,
			    SPI_DW_CLK_DIVIDER(info->clock_frequency,
					       config->frequency),
			    SPI_WORD_SIZE_GET(config->operation), spi->dfs,
			    (SPI_MODE_GET(config->operation) &
			     SPI_MODE_CPOL) ? 1 : 0,
			    (SPI_MODE_GET(config->operation) &
			     SPI_MODE_CPHA) ? 1 : 0,
			    (SPI_MODE_GET(config->operation) &
			     SPI_MODE_LOOP) ? 1 : 0,
			    config->peripheral);
	}

	return 0;
}

static uint32_t spi_dw_compute_ndf(const struct spi_buf *rx_bufs,
				   size_t rx_count, uint8_t dfs)
{
	uint32_t len = 0U;

	for (; rx_count; rx_bufs++, rx_count--) {
		if (len > (UINT16_MAX - rx_bufs->len)) {
			goto error;
		}

		len += rx_bufs->len;
	}

	if (len) {
		return (len / dfs) - 1;
	}
error:
	return UINT32_MAX;
}

static void spi_dw_update_txftlr(const struct device *dev,
				 struct spi_dw_data *spi)
{
	const struct spi_dw_config *info = dev->config;
	uint32_t dw_spi_txftlr_dflt = (info->fifo_depth * 1) / 2;
	uint32_t reg_data = dw_spi_txftlr_dflt;

	if (spi_dw_is_slave(spi)) {
		if (!spi->ctx.tx_len) {
			reg_data = 0U;
		} else if (spi->ctx.tx_len < dw_spi_txftlr_dflt) {
			reg_data = spi->ctx.tx_len - 1;
		}
	}

	LOG_DBG("TxFTLR: %u", reg_data);

	write_txftlr(dev, reg_data);
}

#ifdef CONFIG_SPI_DW_ALIF_USE_DMA
/* Total byte length of a buffer set (0 for a NULL/empty set). */
static size_t spi_dw_bufset_len(const struct spi_buf_set *bufs)
{
	size_t total = 0;

	if (bufs != NULL) {
		for (size_t i = 0; i < bufs->count; i++) {
			total += bufs->buffers[i].len;
		}
	}
	return total;
}

/* Route a transfer through DMA only when it is large enough to be worth the
 * channel setup + FIFO-watermark handshake.  Tiny control frames -- e.g. the
 * CC3501E bridge's 4-8 byte fixed-count lockstep transfers -- stay on the PIO/
 * interrupt path: a sub-threshold transfer never reaches the DMA burst watermark
 * and would stall.  Large streams take the DMA path (the point of this driver). */
static bool spi_dw_should_dma(const struct spi_dw_config *info,
			      const struct spi_buf_set *tx_bufs,
			      const struct spi_buf_set *rx_bufs)
{
	size_t len;

	if (!info->dma_tx.enabled && !info->dma_rx.enabled) {
		return false;
	}
	len = MAX(spi_dw_bufset_len(tx_bufs), spi_dw_bufset_len(rx_bufs));
	if (len < (size_t)CONFIG_SPI_DW_ALIF_DMA_MIN_LEN) {
		return false;
	}
#if defined(CONFIG_DCACHE)
	/* The RX path invalidates each destination after the DMA lands (#1830).
	 * An invalidate works on whole cache lines, so a buffer that starts or
	 * ends mid-line also discards any not-yet-written-back CPU store to the
	 * bytes sharing that line -- on the CC3501E bridge those were fields of
	 * the cc3501e_t around rx_scratch[], and the result was a dead link and
	 * an MPU fault through a clobbered pointer (#2397).  Only take DMA when
	 * every RX buffer owns its lines outright; otherwise use the PIO path.
	 */
	if (rx_bufs != NULL) {
		for (size_t i = 0; i < rx_bufs->count; i++) {
			const struct spi_buf *b = &rx_bufs->buffers[i];

			if (b->buf != NULL &&
			    (((uintptr_t)b->buf | b->len) & (CONFIG_DCACHE_LINE_SIZE - 1U)) != 0U) {
				return false;
			}
		}
	}
#endif
	return true;
}
#endif /* CONFIG_SPI_DW_ALIF_USE_DMA */

/* Batched polled transfer for the common 8-bit master case.
 *
 * The generic push_data()/pull_data() pair costs about FOUR peripheral MMIO
 * accesses per byte: pull_data() re-reads RXFLR for every single word, and
 * push_data() re-reads TXFLR+RXFLR on every call.  On this SoC a peripheral
 * register access is ~45 cycles at 160 MHz, so that is ~180 cycles/byte = 1.12 us
 * -- against 560 ns/byte of wire at 14.29 MHz.  Silicon-measured 1221 ns/byte,
 * i.e. 46% duty, which is exactly the half-idle SCLK seen on a scope.
 *
 * A byte fundamentally costs ONE write_dr + ONE read_dr.  Hoisting the level
 * reads out of the inner loops takes a level snapshot once per burst instead of
 * once per byte, which is the difference between ~4 and ~2.2 accesses/byte.
 *
 * Returns false if this transfer is not eligible (caller falls back). */
static bool spi_dw_poll_xfer_u8(const struct device *dev)
{
	const struct spi_dw_config *info = dev->config;
	struct spi_dw_data         *spi  = dev->data;
	struct spi_context         *ctx  = &spi->ctx;
	uint32_t                    guard = 0u;

	if (spi->dfs != 1) {
		return false;
	}

	while (spi_context_tx_on(ctx) || spi_context_rx_on(ctx)) {
		/* Drain a SNAPSHOT of the RX level -- the FIFO cannot grow while we
		 * read it, and the outer loop picks up anything that lands meanwhile. */
		uint32_t avail = read_rxflr(dev);

		while (avail--) {
			uint32_t data = read_dr(dev);

			if (spi_context_rx_buf_on(ctx)) {
				UNALIGNED_PUT(data, (uint8_t *)ctx->rx_buf);
			}
			spi_context_update_rx(ctx, 1, 1);
			spi->fifo_diff--;
		}

		/* Refill against a single free-space snapshot. */
		uint32_t txlvl = read_txflr(dev);
		uint32_t room  = (info->fifo_depth > txlvl) ? (info->fifo_depth - txlvl) : 0u;

		if (spi_context_rx_on(ctx)) {
			const uint32_t rxlvl = read_rxflr(dev);

			/* +1: the frame in the shift register is in flight but in
			 * neither FIFO level.  Without it a loop fast enough to keep
			 * the TX FIFO full overflows the RX FIFO by one frame and the
			 * transfer never completes (#2052, seen at -O2). */
			room = (room > rxlvl + 1u) ? (room - rxlvl - 1u) : 0u;
		}

		while (room--) {
			uint32_t data;

			if (spi_context_tx_buf_on(ctx)) {
				data = UNALIGNED_GET((uint8_t *)ctx->tx_buf);
			} else if (spi_context_rx_on(ctx)) {
				if ((int)(ctx->rx_len - spi->fifo_diff) <= 0) {
					break;
				}
				data = 0U;
			} else if (spi_context_tx_on(ctx)) {
				data = 0U;
			} else {
				break;
			}
			write_dr(dev, data);
			spi_context_update_tx(ctx, 1, 1);
			spi->fifo_diff++;
		}

		if (++guard > SPI_DW_POLL_GUARD) {
			LOG_ERR("SPI %p polled transfer stalled", dev);
			return false;
		}
	}
	return true;
}

#ifdef CONFIG_SPI_DW_ALIF_PACK32
/* How many bytes this transfer can pack into one FIFO slot: 0 (not eligible),
 * 2, or 4.
 *
 * The width is whatever frame size the node declares -- `max-xfer-size`, the
 * macrocell's SSI_MAX_XFER_SIZE.  The binding defaults it to 16 and calls that
 * "a conservative overridable default", so 2 is what we get until someone
 * transcribes the real value from the TRM; a node that declares 32 doubles the
 * saving with no code change.
 *
 * Every condition here keeps the change invisible to the caller and the peer.
 * TX_RX with both buffers present is required so CTRLR1/NDF -- which counts
 * FRAMES and would need rescaling -- is not part of the picture. */
static uint8_t spi_dw_pack_width(const struct device *dev,
				 const struct spi_buf_set *tx_bufs,
				 const struct spi_buf_set *rx_bufs)
{
	const struct spi_dw_config *info = dev->config;
	struct spi_dw_data         *spi  = dev->data;
	size_t                      total = 0u;
	uint8_t                     w;

	if (spi_dw_is_slave(spi) || spi->dfs != 1) {
		return 0u;
	}
	if (info->max_xfer_size == 32) {
		w = 4u;
	} else if (info->max_xfer_size == 16) {
		w = 2u;
	} else {
		return 0u;
	}

	if (tx_bufs == NULL || tx_bufs->buffers == NULL ||
	    rx_bufs == NULL || rx_bufs->buffers == NULL) {
		return 0u;
	}

	for (size_t i = 0; i < tx_bufs->count; i++) {
		if ((tx_bufs->buffers[i].len % w) != 0u) {
			return 0u;
		}
		total += tx_bufs->buffers[i].len;
	}
	for (size_t i = 0; i < rx_bufs->count; i++) {
		if ((rx_bufs->buffers[i].len % w) != 0u) {
			return 0u;
		}
	}

	return (total >= (size_t)CONFIG_SPI_DW_ALIF_PACK32_MIN_LEN) ? w : 0u;
}

/* Batched polled transfer moving `spi->pack` bytes per FIFO slot.
 *
 * Structurally identical to spi_dw_poll_xfer_u8() -- snapshot the level once
 * per burst rather than once per word -- but each write_dr/read_dr now carries
 * a 2- or 4-byte frame.  MMIO accesses are what the polled loop actually costs
 * (~45 cycles each on this SoC), so this takes ~2.2 accesses/byte down to ~1.1
 * at 16-bit frames and ~0.55 at 32-bit.  At 25 MHz the wire needs 320 ns/byte
 * and the 8-bit loop spends roughly 620 ns of CPU on it -- the host, not the
 * link, is the bottleneck.
 *
 * The byte order is the whole trick: the DR shifts out MSB-first, so writing
 * the stream's next bytes big-endian into the frame emits exactly the byte
 * order an 8-bit transfer would.  The wire is bit-identical and the peer cannot
 * tell the difference.
 *
 * spi->dfs stays 1 and the context is advanced in BYTES (dfs 1, w frames), so
 * all length bookkeeping outside this function is unchanged.  fifo_diff counts
 * FIFO ENTRIES, and one entry is now w bytes. */
static bool spi_dw_poll_xfer_packed(const struct device *dev)
{
	const struct spi_dw_config *info  = dev->config;
	struct spi_dw_data         *spi   = dev->data;
	struct spi_context         *ctx   = &spi->ctx;
	const uint8_t               w     = spi->pack;
	uint32_t                    guard = 0u;

	while (spi_context_tx_on(ctx) || spi_context_rx_on(ctx)) {
		uint32_t avail = read_rxflr(dev);

		while (avail--) {
			uint32_t data = read_dr(dev);

			if (spi_context_rx_buf_on(ctx)) {
				uint8_t *dst = (uint8_t *)ctx->rx_buf;

				/* Big-endian unpack: first byte of the stream is the
				 * frame's most significant byte. */
				for (uint8_t b = 0; b < w; b++) {
					dst[b] = (uint8_t)(data >> (8u * (w - 1u - b)));
				}
			}
			spi_context_update_rx(ctx, 1, w);
			spi->fifo_diff--;
		}

		uint32_t txlvl = read_txflr(dev);
		uint32_t room  = (info->fifo_depth > txlvl) ? (info->fifo_depth - txlvl) : 0u;

		if (spi_context_rx_on(ctx)) {
			const uint32_t rxlvl = read_rxflr(dev);

			/* +1: the frame in the shift register is in flight but in
			 * neither FIFO level.  Without it a loop fast enough to keep
			 * the TX FIFO full overflows the RX FIFO by one frame and the
			 * transfer never completes (#2052, seen at -O2). */
			room = (room > rxlvl + 1u) ? (room - rxlvl - 1u) : 0u;
		}

		while (room--) {
			uint32_t data;

			if (spi_context_tx_buf_on(ctx)) {
				const uint8_t *src = (const uint8_t *)ctx->tx_buf;

				data = 0u;
				for (uint8_t b = 0; b < w; b++) {
					data |= (uint32_t)src[b] << (8u * (w - 1u - b));
				}
			} else if (spi_context_rx_on(ctx)) {
				if ((int)(ctx->rx_len - ((size_t)spi->fifo_diff * w)) <= 0) {
					break;
				}
				data = 0U;
			} else if (spi_context_tx_on(ctx)) {
				data = 0U;
			} else {
				break;
			}
			write_dr(dev, data);
			spi_context_update_tx(ctx, 1, w);
			spi->fifo_diff++;
		}

		if (++guard > SPI_DW_POLL_GUARD) {
			LOG_ERR("SPI %p packed transfer stalled", dev);
			return false;
		}
	}
	return true;
}
#endif /* CONFIG_SPI_DW_ALIF_PACK32 */

static int transceive(const struct device *dev,
		      const struct spi_config *config,
		      const struct spi_buf_set *tx_bufs,
		      const struct spi_buf_set *rx_bufs,
		      bool asynchronous,
		      spi_callback_t cb,
		      void *userdata)
{
	const struct spi_dw_config *info = dev->config;
	struct spi_dw_data *spi = dev->data;
#ifdef CONFIG_SPI_DW_ALIF_USE_DMA
	const bool use_dma = spi_dw_should_dma(info, tx_bufs, rx_bufs);
#else
	/* Every use is itself #ifdef CONFIG_SPI_DW_ALIF_USE_DMA below, so this
	 * constant is otherwise unread when the option is off. */
	const bool use_dma __maybe_unused = false;
#endif
	uint32_t tmod = DW_SPI_CTRLR0_TMOD_TX_RX;
	uint32_t dw_spi_rxftlr_dflt = (info->fifo_depth * 1) / 2;
	uint32_t reg_data;
	int ret;

	spi_context_lock(&spi->ctx, asynchronous, cb, userdata, config);

	/* Disabling the controller: the registers written below need SSIENR = 0.
	 * Only with the lock held: this empties the FIFOs, and another thread's
	 * transfer may still be using them.  On an E1M-AEN803, clearing SSIENR
	 * first ended in a bus fault in that other thread (#3247). */
	clear_bit_ssienr(dev);

#ifdef CONFIG_PM_DEVICE
	if (!pm_device_is_busy(dev)) {
		pm_device_busy_set(dev);
	}
#endif /* CONFIG_PM_DEVICE */

	/* Configure */
	ret = spi_dw_configure(dev, spi, config);
	if (ret) {
		goto out;
	}

	if (!rx_bufs || !rx_bufs->buffers) {
		tmod = (spi->dwc_ssi) ? DWC_SSI_SPI_CTRLR0_TMOD_TX : DW_SPI_CTRLR0_TMOD_TX;
	} else if (!tx_bufs || !tx_bufs->buffers) {
		tmod = (spi->dwc_ssi) ? DWC_SSI_SPI_CTRLR0_TMOD_RX : DW_SPI_CTRLR0_TMOD_RX;
	}

	/* ToDo: add a way to determine EEPROM mode */

	if (tmod >= ((spi->dwc_ssi) ? DWC_SSI_SPI_CTRLR0_TMOD_RX : DW_SPI_CTRLR0_TMOD_RX) &&
	    !spi_dw_is_slave(spi)) {
		reg_data = spi_dw_compute_ndf(rx_bufs->buffers,
					      rx_bufs->count,
					      spi->dfs);
		if (reg_data == UINT32_MAX) {
			ret = -EINVAL;
			goto out;
		}

		write_ctrlr1(dev, reg_data);
	} else {
		write_ctrlr1(dev, 0);
	}

	if (spi_dw_is_slave(spi)) {
		/* Enabling MISO line relevantly */
		if ((tmod == DW_SPI_CTRLR0_TMOD_RX) || (tmod == DWC_SSI_SPI_CTRLR0_TMOD_RX)) {
			tmod |= (spi->dwc_ssi) ? DWC_SSI_SPI_CTRLR0_SLV_OE : DW_SPI_CTRLR0_SLV_OE;
		} else {
			tmod &= (spi->dwc_ssi) ? ~DWC_SSI_SPI_CTRLR0_SLV_OE : ~DW_SPI_CTRLR0_SLV_OE;
		}
	}

	/* Updating TMOD in CTRLR0 register */
	reg_data = read_ctrlr0(dev);
	reg_data &= (spi->dwc_ssi) ? ~DWC_SSI_SPI_CTRLR0_TMOD_RESET : ~DW_SPI_CTRLR0_TMOD_RESET;
	reg_data |= tmod;

	/* Updating SSTE */
	if (spi->dwc_ssi) {
		if (info->slv_slct_toggle) {
			reg_data |= DWC_SSI_CTRLR0_SSTE;
		} else {
			reg_data &= ~DWC_SSI_CTRLR0_SSTE;
		}
	} else {
		if (info->slv_slct_toggle) {
			reg_data |= DW_SPI_CTRLR0_SSTE;
		} else {
			reg_data &= ~DW_SPI_CTRLR0_SSTE;
		}
	}

#ifdef CONFIG_SPI_DW_ALIF_PACK32
	/* Decided here because this is the one window where SSIENR is already
	 * clear -- the frame size cannot be changed with the controller enabled. */
	spi->pack = spi_dw_pack_width(dev, tx_bufs, rx_bufs);
	{
		/* ALWAYS program the frame size, both directions.
		 *
		 * reg_data is a read-modify-write of the LIVE CTRLR0, and
		 * spi_dw_configure() returns early when the spi_config is unchanged --
		 * which it is for every transfer on a bridge that reuses one config.
		 * So a DFS written for a packed transfer PERSISTS: the next small
		 * transfer takes the 8-bit polled loop while the macrocell is still
		 * clocking 16-bit frames, and the peer sees garbage.
		 *
		 * That is not a subtle degradation -- it is why enabling PACK32 gave
		 * zero successful PINGs from boot (#1677).  Restoring dfs*8 on the
		 * not-packed path is what makes the option usable at all. */
		const uint8_t bits = (spi->pack != 0u) ? (uint8_t)(spi->pack * 8u)
		                                       : (uint8_t)(spi->dfs * 8u);

		if (info->max_xfer_size == 32) {
			reg_data &= ~SPI_DW_CTRLR0_DFS_32_MASK;
			reg_data |= DW_SPI_CTRLR0_DFS_32(bits);
		} else {
			reg_data &= ~SPI_DW_CTRLR0_DFS_16_MASK;
			reg_data |= DW_SPI_CTRLR0_DFS_16(bits);
		}
	}
#endif

	write_ctrlr0(dev, reg_data);

	/* Set buffers info */
	spi_context_buffers_setup(&spi->ctx, tx_bufs, rx_bufs, spi->dfs);

	spi->fifo_diff = 0U;

	/* Tx Threshold */
	spi_dw_update_txftlr(dev, spi);

	/* Does Rx thresholds needs to be lower? */
	reg_data = dw_spi_rxftlr_dflt;

	if (spi_dw_is_slave(spi)) {
		if (spi->ctx.rx_len &&
		    spi->ctx.rx_len < dw_spi_rxftlr_dflt) {
			reg_data = spi->ctx.rx_len - 1;
		}
	} else {
		if (spi->ctx.rx_len && spi->ctx.rx_len < info->fifo_depth) {
			reg_data = spi->ctx.rx_len - 1;
		}
	}

	/* Rx Threshold */
	write_rxftlr(dev, reg_data);

	/* Enable interrupts */
	reg_data = DW_SPI_IMR_UNMASK;
	if ((!tx_bufs || !tx_bufs->buffers)) {
		reg_data &= DW_SPI_IMR_MASK_TX;
	}
	if ((!rx_bufs || !rx_bufs->buffers)) {
		reg_data &= DW_SPI_IMR_MASK_RX;
	}

#ifdef CONFIG_SPI_DW_ALIF_USE_DMA
	if (use_dma && info->dma_tx.enabled && tx_bufs && tx_bufs->buffers) {
		reg_data &= ~(DW_SPI_IMR_TXEIM);
	}
	if (use_dma && info->dma_rx.enabled && rx_bufs && rx_bufs->buffers) {
		reg_data &= ~(DW_SPI_IMR_RXFIM);
	}
#endif

	/* POLLED master path.  The ISR path takes an interrupt at every TXFTLR /
	 * RXFTLR crossing -- with a 16-entry FIFO that is one ISR round trip per
	 * ~8 bytes, and the FIFO drains in 16 x 560 ns = 9 us at 14.29 MHz, so the
	 * shift clock STALLS waiting to be refilled.  Silicon-measured on the
	 * CC3501E bridge: 1221 ns/byte against 560 ns/byte of wire = 46% duty, which
	 * matches the ~50% idle SCLK seen on a scope.  Driving push/pull inline from
	 * the calling thread removes the round trip entirely.
	 *
	 * Master + synchronous + non-DMA only: a slave cannot spin (it must wait for
	 * a master that may never clock), async owes the caller a callback, and the
	 * DMA path has its own completion. */
	const bool polled = !spi_dw_is_slave(spi) && !asynchronous
#ifdef CONFIG_SPI_DW_ALIF_USE_DMA
	                    && !use_dma
#endif
	    ;
	if (polled) {
		reg_data = DW_SPI_IMR_MASK; /* no interrupts -- we drive it ourselves */
	}

#ifdef CONFIG_SPI_DW_ALIF_USE_DMA
	spi->xfer_uses_dma = use_dma; /* read by spi_dw_isr() */
#endif
	write_imr(dev, reg_data);

	if (!spi_dw_is_slave(spi)) {
		/* if cs is not defined as gpio, use hw cs */
		if (spi_cs_is_gpio(config)) {
			spi_context_cs_control(&spi->ctx, true);
		} else {
			write_ser(dev, BIT(config->peripheral));
		}
	}

	LOG_DBG("Enabling controller");
	set_bit_ssienr(dev);

	/* Do a dummy write in case of rx only */
	if (!spi_dw_is_slave(spi) && (!tx_bufs || !tx_bufs->buffers)) {
		write_dr(dev, 0x0);
	}

#ifdef CONFIG_SPI_DW_ALIF_USE_DMA
	if (use_dma) {
		ret = spi_dw_dma_transceive(dev, tx_bufs, rx_bufs);
	}
#endif

	if (polled) {
#ifdef CONFIG_SPI_DW_ALIF_PACK32
		if (spi->pack != 0u) {
			static bool pack_announced;

			if (!pack_announced) {
				pack_announced = true;
				printk("PACK ENGAGED w=%u rx_len=%u\n",
				       (unsigned)spi->pack, (unsigned)spi->ctx.rx_len);
			}
			/* No fallback to the 8-bit loop from here: the macrocell is
			 * programmed DFS=32 for this transfer, so re-running it a byte
			 * at a time would clock the wrong frame size. */
			if (!spi_dw_poll_xfer_packed(dev)) {
				ret = -ETIMEDOUT;
			}
			completed(dev, ret);
			goto packed_done;
		}
#endif
		if (!spi_dw_poll_xfer_u8(dev)) {
			/* Not 8-bit, or stalled -- fall back to the generic pair, bounded
			 * so a wedged macrocell cannot hang the calling thread. */
			uint32_t guard = 0u;

			while (spi_context_tx_on(&spi->ctx) || spi_context_rx_on(&spi->ctx)) {
				pull_data(dev);
				push_data(dev);
				if (++guard > SPI_DW_POLL_GUARD) {
					LOG_ERR("SPI %p polled transfer stalled", dev);
					ret = -ETIMEDOUT;
					break;
				}
			}
		}
		completed(dev, ret);
	}
#ifdef CONFIG_SPI_DW_ALIF_PACK32
packed_done:
#endif

	if (!ret) {
		ret = spi_context_wait_for_completion(&spi->ctx);
	}

out:
	spi_context_release(&spi->ctx, ret);

	pm_device_busy_clear(dev);

	return ret;
}

static int spi_dw_transceive(const struct device *dev,
			     const struct spi_config *config,
			     const struct spi_buf_set *tx_bufs,
			     const struct spi_buf_set *rx_bufs)
{
	LOG_DBG("%p, %p, %p", dev, tx_bufs, rx_bufs);

	return transceive(dev, config, tx_bufs, rx_bufs, false, NULL, NULL);
}

#ifdef CONFIG_SPI_ASYNC
static int spi_dw_transceive_async(const struct device *dev,
				   const struct spi_config *config,
				   const struct spi_buf_set *tx_bufs,
				   const struct spi_buf_set *rx_bufs,
				   spi_callback_t cb,
				   void *userdata)
{
	LOG_DBG("%p, %p, %p, %p, %p", dev, tx_bufs, rx_bufs, cb, userdata);

	return transceive(dev, config, tx_bufs, rx_bufs, true, cb, userdata);
}
#endif /* CONFIG_SPI_ASYNC */

static int spi_dw_release(const struct device *dev,
			  const struct spi_config *config)
{
	struct spi_dw_data *spi = dev->data;

	if (!spi_context_configured(&spi->ctx, config)) {
		return -EINVAL;
	}

	spi_context_unlock_unconditionally(&spi->ctx);

	return 0;
}

void spi_dw_isr(const struct device *dev)
{
	uint32_t int_status;
	int error = 0;

	int_status = read_isr(dev);

	LOG_DBG("SPI %p int_status 0x%x - (tx: %d, rx: %d)", dev, int_status,
		read_txflr(dev), read_rxflr(dev));

	if (int_status & DW_SPI_ISR_ERRORS_MASK) {
		error = -EIO;
#ifdef CONFIG_SPI_DW_ALIF_USE_DMA
		struct spi_dw_data *spi = dev->data;

		if (spi->xfer_uses_dma) {
			/* Only set sync_status and signal thread context,
			 * do not call dma_stop here
			 */
			spi->ctx.sync_status = error;
			clear_interrupts(dev);
			/* Disabling interrupts */
			write_imr(dev, DW_SPI_IMR_MASK);
			k_sem_give(&spi->dma_sem);
			LOG_ERR("SPI %p int_status 0x%x - (tx: %d, rx: %d)", dev, int_status,
				read_dmatdlr(dev), read_dmardlr(dev));
			return;
		}
#endif
		goto out;
	}

	if (int_status & DW_SPI_ISR_RXFIS) {
		pull_data(dev);
	}

	if (int_status & DW_SPI_ISR_TXEIS) {
		push_data(dev);
	}

out:
	clear_interrupts(dev);
	completed(dev, error);
}

static DEVICE_API(spi, dw_spi_api) = {
	.transceive = spi_dw_transceive,
#ifdef CONFIG_SPI_ASYNC
	.transceive_async = spi_dw_transceive_async,
#endif /* CONFIG_SPI_ASYNC */
#ifdef CONFIG_SPI_RTIO
	.iodev_submit = spi_rtio_iodev_default_submit,
#endif
	.release = spi_dw_release,
};

int spi_dw_init(const struct device *dev)
{
	int err;
	const struct spi_dw_config *info = dev->config;
	struct spi_dw_data *spi = dev->data;

#ifdef CONFIG_PINCTRL
	pinctrl_apply_state(info->pcfg, PINCTRL_STATE_DEFAULT);
#endif

	DEVICE_MMIO_MAP(dev, K_MEM_CACHE_NONE);

	/*
	 * Put the SoC SSI wrapper into master mode for this instance.  Without
	 * this the macrocell ignores CTRLR0.SSI_IS_MST and never shifts as a
	 * master (no SCLK; TX FIFO stuck).  Slave (serial-target) instances are
	 * left alone so the wrapper keeps them in slave mode.
	 */
	if (!info->serial_target) {
		sys_set_bits(ALIF_CLKCTRL_PER_SLV_SSI_CTRL,
			     ALIF_SSI_CTRL_MST_BIT(info->spi_idx) |
			     ALIF_SSI_CTRL_SS_VAL_BIT(info->spi_idx));
	}

	/*
	 * Force the expansion-master functional clocks on (bypass gating).  The
	 * dummy ALIF_SPI_CLK never enables the SSI functional clock, so without
	 * this the SSI generates no SCLK on a cold power-on (works only after a
	 * J-Link reset that left the clock on).  Idempotent; affects all SSIs.
	 */
	sys_set_bits(ALIF_CLKCTRL_PER_SLV_EXPMST0_CTRL, ALIF_EXPMST0_IPCLK_FORCE);

	info->config_func();

	/* Masking interrupt and making sure controller is disabled */
	write_imr(dev, DW_SPI_IMR_MASK);
	clear_bit_ssienr(dev);

	/* update rx sample delay */
	write_rxdly(dev, info->rx_delay);

	LOG_DBG("Designware SPI driver initialized on device: %p", dev);

#ifdef CONFIG_SPI_DW_ALIF_USE_DMA
	if (info->dma_rx.enabled || info->dma_tx.enabled) {
		if (!device_is_ready(info->dma_dev)) {
			LOG_ERR("SPI DMA %s not ready", info->dma_dev->name);
			return -ENODEV;
		}
	}

	k_sem_init(&spi->dma_sem, 0, SPI_DW_DMA_SEMAPHORE_COUNT);
#endif

	err = spi_context_cs_configure_all(&spi->ctx);
	if (err < 0) {
		return err;
	}

	spi_context_unlock_unconditionally(&spi->ctx);

	return 0;
}

#if defined CONFIG_PM_DEVICE

/** SPI DW: Suspend */
static int spi_dw_suspend(const struct device *dev)
{
	int ret;
	const struct spi_dw_config *info = dev->config;
	struct spi_dw_data *spi = dev->data;

	/* Masking interrupt */
	write_imr(dev, DW_SPI_IMR_MASK);

	/* Disable the controller */
	clear_bit_ssienr(dev);

#if defined(CONFIG_PINCTRL)
	/* Apply sleep pin configuration if available */
	if (info->pcfg != NULL) {
		ret = pinctrl_apply_state(info->pcfg, PINCTRL_STATE_SLEEP);
		if (ret < 0 && ret != -ENOENT) {
			/* Ignore -ENOENT (sleep state not defined) */
			LOG_ERR("pin apply pin for: %s ", dev->name);
			return ret;
		}
	}
#endif

	if (info->clock_dev != NULL) {
		ret = clock_control_off(info->clock_dev, info->clock_subsys);
		if (ret != 0 && ret != -EALREADY) {
			LOG_ERR("clk disable failed [%d]", ret);
			return -EINVAL;
		}
	}

	/* clear config */
	spi->ctx.config = NULL;

	LOG_DBG("PM: Suspended %s", dev->name);

	return 0;
}

/** SPI DW: Resume */
static int spi_dw_resume(const struct device *dev)
{
	int ret;
	const struct spi_dw_config *info = dev->config;
	struct spi_dw_data *spi = dev->data;

#if defined(CONFIG_PINCTRL)
	/* Apply sleep pin configuration if available */
	if (info->pcfg != NULL) {
		ret = pinctrl_apply_state(info->pcfg, PINCTRL_STATE_DEFAULT);
		if (ret < 0 && ret != -ENOENT) {
			/* Ignore -ENOENT (sleep state not defined) */
			LOG_ERR("pin apply failed [%d]", ret);
			return ret;
		}
	}
#endif
	if (info->clock_dev != NULL) {
		ret = clock_control_on(info->clock_dev, info->clock_subsys);
		if (ret != 0 && ret != -EALREADY) {
			LOG_ERR("clk enable failed [%d]", ret);
			return -EINVAL;
		}
	}

	clear_bit_ssienr(dev);

	/* update rx sample delay */
	write_rxdly(dev, info->rx_delay);

	ret = spi_context_cs_configure_all(&spi->ctx);
	if (ret < 0) {
		return ret;
	}

	spi_context_cs_control(&spi->ctx, false);

	LOG_DBG("PM: Resumed %s", dev->name);

	return 0;
}

/**
 * @brief SPI DW PM device action handler
 *
 * Handles power management state transitions for the SPI device.
 * Coordinates with power domain via PM framework.
 *
 * @param dev SPI device struct
 * @param action PM device action
 *
 * @return 0 if successful, negative errno otherwise
 */
static int spi_dw_pm_action(const struct device *dev, enum pm_device_action action)
{
	int ret = 0;

	switch (action) {
	case PM_DEVICE_ACTION_RESUME:
		/* Device is powered - restore SPI state */
		ret = spi_dw_resume(dev);
		break;

	case PM_DEVICE_ACTION_SUSPEND:
		/* Save SPI state and prepare for power down */
		ret = spi_dw_suspend(dev);
		break;

	case PM_DEVICE_ACTION_TURN_OFF:
	case PM_DEVICE_ACTION_TURN_ON:
		/* Power domain handling is automatic via PM framework */
		break;

	default:
		ret = -ENOTSUP;
		break;
	}

	return ret;
}
#endif /* CONFIG_PM_DEVICE */


#define SPI_DW_INST_DMA_IS_ENABLED(inst)                                       \
			UTIL_OR(DT_INST_DMAS_HAS_NAME(inst, txdma),            \
				DT_INST_DMAS_HAS_NAME(inst, rxdma))

#define SPI_DW_DMA_INIT(inst)                                                          \
	IF_ENABLED(DT_INST_DMAS_HAS_NAME(inst, txdma),                                 \
		(.dma_tx.enabled = 1,                                                  \
		 .dma_tx.ch = DT_INST_DMAS_CELL_BY_NAME(inst, txdma, channel),         \
		 .dma_tx.periph = DT_INST_DMAS_CELL_BY_NAME(inst, txdma, periph),))    \
	IF_ENABLED(DT_INST_DMAS_HAS_NAME(inst, rxdma),                                 \
		(.dma_rx.enabled = 1,                                                  \
		 .dma_rx.ch = DT_INST_DMAS_CELL_BY_NAME(inst, rxdma, channel),         \
		 .dma_rx.periph = DT_INST_DMAS_CELL_BY_NAME(inst, rxdma, periph),))    \
	COND_CODE_1(DT_INST_DMAS_HAS_NAME(inst, txdma),                                \
		(.dma_dev = DEVICE_DT_GET(DT_INST_DMAS_CTLR_BY_NAME(inst, txdma)),),   \
		(.dma_dev = DEVICE_DT_GET(DT_INST_DMAS_CTLR_BY_NAME(inst, rxdma)),))


#define SPI_CFG_IRQS_SINGLE_ERR_LINE(inst)					\
		IRQ_CONNECT(DT_INST_IRQ_BY_NAME(inst, rx_avail, irq),		\
			    DT_INST_IRQ_BY_NAME(inst, rx_avail, priority),	\
			    spi_dw_isr, DEVICE_DT_INST_GET(inst),		\
			    0);							\
		IRQ_CONNECT(DT_INST_IRQ_BY_NAME(inst, tx_req, irq),		\
			    DT_INST_IRQ_BY_NAME(inst, tx_req, priority),	\
			    spi_dw_isr, DEVICE_DT_INST_GET(inst),		\
			    0);							\
		IRQ_CONNECT(DT_INST_IRQ_BY_NAME(inst, err_int, irq),		\
			    DT_INST_IRQ_BY_NAME(inst, err_int, priority),	\
			    spi_dw_isr, DEVICE_DT_INST_GET(inst),		\
			    0);							\
		irq_enable(DT_INST_IRQ_BY_NAME(inst, rx_avail, irq));		\
		irq_enable(DT_INST_IRQ_BY_NAME(inst, tx_req, irq));		\
		irq_enable(DT_INST_IRQ_BY_NAME(inst, err_int, irq));

#define SPI_CFG_IRQS_MULTIPLE_ERR_LINES(inst)					\
		IRQ_CONNECT(DT_INST_IRQ_BY_NAME(inst, rx_avail, irq),		\
			    DT_INST_IRQ_BY_NAME(inst, rx_avail, priority),	\
			    spi_dw_isr, DEVICE_DT_INST_GET(inst),		\
			    0);							\
		IRQ_CONNECT(DT_INST_IRQ_BY_NAME(inst, tx_req, irq),		\
			    DT_INST_IRQ_BY_NAME(inst, tx_req, priority),	\
			    spi_dw_isr, DEVICE_DT_INST_GET(inst),		\
			    0);							\
		IRQ_CONNECT(DT_INST_IRQ_BY_NAME(inst, txo_err, irq),		\
			    DT_INST_IRQ_BY_NAME(inst, txo_err, priority),	\
			    spi_dw_isr, DEVICE_DT_INST_GET(inst),		\
			    0);							\
		IRQ_CONNECT(DT_INST_IRQ_BY_NAME(inst, rxo_err, irq),		\
			    DT_INST_IRQ_BY_NAME(inst, rxo_err, priority),	\
			    spi_dw_isr, DEVICE_DT_INST_GET(inst),		\
			    0);							\
		IRQ_CONNECT(DT_INST_IRQ_BY_NAME(inst, rxu_err, irq),		\
			    DT_INST_IRQ_BY_NAME(inst, rxu_err, priority),	\
			    spi_dw_isr, DEVICE_DT_INST_GET(inst),		\
			    0);							\
		IRQ_CONNECT(DT_INST_IRQ_BY_NAME(inst, mst_err, irq),		\
			    DT_INST_IRQ_BY_NAME(inst, mst_err, priority),	\
			    spi_dw_isr, DEVICE_DT_INST_GET(inst),		\
			    0);							\
		irq_enable(DT_INST_IRQ_BY_NAME(inst, rx_avail, irq));		\
		irq_enable(DT_INST_IRQ_BY_NAME(inst, tx_req, irq));		\
		irq_enable(DT_INST_IRQ_BY_NAME(inst, txo_err, irq));		\
		irq_enable(DT_INST_IRQ_BY_NAME(inst, rxo_err, irq));		\
		irq_enable(DT_INST_IRQ_BY_NAME(inst, rxu_err, irq));		\
		irq_enable(DT_INST_IRQ_BY_NAME(inst, mst_err, irq));

#define SPI_DW_IRQ_HANDLER(inst)                                   \
void spi_dw_irq_config_##inst(void)                                \
{                                                                  \
COND_CODE_1(IS_EQ(DT_NUM_IRQS(DT_DRV_INST(inst)), 1),              \
	(IRQ_CONNECT(DT_INST_IRQN(inst),                           \
		DT_INST_IRQ(inst, priority),                       \
		spi_dw_isr, DEVICE_DT_INST_GET(inst),              \
		0);                                                \
	irq_enable(DT_INST_IRQN(inst));),                          \
	(COND_CODE_1(IS_EQ(DT_NUM_IRQS(DT_DRV_INST(inst)), 3),     \
		(SPI_CFG_IRQS_SINGLE_ERR_LINE(inst)),		   \
		(SPI_CFG_IRQS_MULTIPLE_ERR_LINES(inst)))))	   \
}

#define SPI_DW_INIT(inst)                                                                   \
	IF_ENABLED(CONFIG_PINCTRL, (PINCTRL_DT_INST_DEFINE(inst);))                         \
	SPI_DW_IRQ_HANDLER(inst);                                                           \
	static struct spi_dw_data spi_dw_data_##inst = {                                    \
		SPI_CONTEXT_INIT_LOCK(spi_dw_data_##inst, ctx),                             \
		SPI_CONTEXT_INIT_SYNC(spi_dw_data_##inst, ctx),                             \
		SPI_CONTEXT_CS_GPIOS_INITIALIZE(DT_DRV_INST(inst), ctx)                     \
		SPI_UPDATE_DWC_SSI_FLAG(DT_DRV_INST(inst), dwc_ssi)			    \
	};                                                                                  \
	static const struct spi_dw_config spi_dw_config_##inst = {                             \
		DEVICE_MMIO_ROM_INIT(DT_DRV_INST(inst)),                                       \
		COND_CODE_1(                                                                   \
			DT_INST_NODE_HAS_PROP(inst, clock_frequency),                          \
			(                                                                      \
				/* Prefer the SPI node's own clock-frequency (works    \
				 * without the clock controller reporting a rate). */  \
				.clock_frequency = DT_INST_PROP(inst, clock_frequency),\
				.clock_dev = NULL,                                             \
				.clock_subsys = NULL,                                          \
			),                                                                     \
		(COND_CODE_1(                                                                  \
			DT_NODE_HAS_PROP(DT_INST_PHANDLE(inst, clocks), clock_frequency),      \
			(                                                                      \
				.clock_frequency =                                             \
					DT_INST_PROP_BY_PHANDLE(inst, clocks, clock_frequency),\
				.clock_dev = NULL,                                             \
				.clock_subsys = NULL,                                          \
			),                                                                     \
			(                                                                      \
				.clock_frequency = 0,                                          \
				.clock_dev = DEVICE_DT_GET(DT_INST_CLOCKS_CTLR(inst)),         \
				.clock_subsys =                                                \
					(clock_control_subsys_t)DT_INST_PHA(inst, clocks, clkid),\
			)                                                                        \
		))                                                                               \
		)                                                                                \
		.config_func = spi_dw_irq_config_##inst,                                    \
		.serial_target = DT_INST_PROP(inst, serial_target),                         \
		.spi_idx = (uint8_t)((DT_INST_REG_ADDR(inst) - 0x48103000U) / 0x1000U),     \
		.fifo_depth = DT_INST_PROP(inst, fifo_depth),                               \
		.max_xfer_size = DT_INST_PROP(inst, max_xfer_size),                         \
		.rx_delay = DT_INST_PROP(inst, rx_delay),                                   \
		.slv_slct_toggle = DT_INST_PROP(inst, slv_slct_toggle),                     \
		IF_ENABLED(CONFIG_PINCTRL, (.pcfg = PINCTRL_DT_INST_DEV_CONFIG_GET(inst),)) \
		COND_CODE_1(DT_INST_PROP(inst, aux_reg),                                    \
			(.read_func = aux_reg_read,                                         \
			.write_func = aux_reg_write,                                        \
			.set_bit_func = aux_reg_set_bit,                                    \
			.clear_bit_func = aux_reg_clear_bit,                                \
			.test_bit_func = aux_reg_test_bit,),                                \
			(.read_func = reg_read,                                             \
			.write_func = reg_write,                                            \
			.set_bit_func = reg_set_bit,                                        \
			.clear_bit_func = reg_clear_bit,                                    \
			.test_bit_func = reg_test_bit,))                                    \
		IF_ENABLED(CONFIG_SPI_DW_ALIF_USE_DMA,					    \
		    (COND_CODE_1(SPI_DW_INST_DMA_IS_ENABLED(inst),			    \
		    (SPI_DW_DMA_INIT(inst)), ())))					    \
	};                                                                                  \
	PM_DEVICE_DT_INST_DEFINE(inst, spi_dw_pm_action);				    \
	SPI_DEVICE_DT_INST_DEFINE(inst,                                                     \
		spi_dw_init,                                                                \
		PM_DEVICE_DT_INST_GET(inst),                                                \
		&spi_dw_data_##inst,                                                        \
		&spi_dw_config_##inst,                                                      \
		POST_KERNEL,                                                                \
		CONFIG_SPI_INIT_PRIORITY,                                                   \
		&dw_spi_api);

DT_INST_FOREACH_STATUS_OKAY(SPI_DW_INIT)
