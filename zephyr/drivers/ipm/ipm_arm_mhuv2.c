/* Copyright (c) 2024 Alif Semiconductor
 *
 * SPDX-License-Identifier: Apache-2.0
 */

/*
 * ARM MHUv2 mailbox, exposed through Zephyr's IPM API (compatible
 * "alif,mhuv2-ipm").  Vendored from the Apache-2.0 zephyr_alif fork
 * (drivers/ipm/ipm_arm_mhuv2.c) -- same SoC IP, register access unchanged.
 *
 * Why alp-sdk carries it: the Secure-Enclave service client lives in the
 * Apache-2.0 hal_alif module (se_services/zephyr/src/se_service.c) and talks to
 * the SE over MHUv2 via the Zephyr IPM API.  Upstream Zephyr v4.4 ships no
 * MHUv2 IPM driver (only ipm_mhu.c for MHUv1) and the fork SoC Kconfig that
 * would select it (SOC_SUPPORT_ARM_MHUV2 -> select IPM + select ARM_MHUV2) is
 * not in upstream -- the classic over-vendor-SDK gap.  This in-tree copy +
 * Kconfig + DT nodes close it so se_service.c links and the SE LCS/device-data
 * queries work on the upstream-Zephyr + hal_alif stack.
 *
 * PORT NOTE -- the IPM poll API:
 *   The fork extends Zephyr's ipm_driver_api with .poll_out/.poll_in and adds
 *   the matching ipm_poll_out()/ipm_poll_in() syscalls (fork
 *   include/zephyr/drivers/ipm.h).  hal_alif se_service.c calls those on its
 *   pre-scheduler (polling) path.  Upstream Zephyr v4.4 lacks them, so the
 *   alp-sdk carries a small, upstreamable Zephyr patch that adds exactly those
 *   two struct fields + syscalls (zephyr/patches.yml ->
 *   0002-ipm-add-poll-out-poll-in.patch).  With that patch applied the .poll_*
 *   assignments below compile; the interrupt-mode path (.send + callbacks),
 *   which is what runs once the scheduler is up -- e.g. the LCS read from
 *   main() -- needs no patch.
 *
 * ADR 0017 Tier-2 (INTERIM).  BENCH-UNVERIFIED.
 */
#include <errno.h>
#include "ipm_arm_mhuv2.h"

#define DT_DRV_COMPAT	alif_mhuv2_ipm

#define TIMEOUT_TICKS		0xFFFF00
#define CPU_LOOPS_PER_USEC	(Z_HZ_cyc / Z_HZ_us)

#define DRV_MHUV2_CFG(d)	((const struct mhuv2_device_config *)(d)->config)
#define DRV_MHUV2_DATA(d)	((struct mhuv2_device_data *)(d)->data)

/**
 * @fn      static int mhuv2_send_access_request(struct MHUV2_SND *sender)
 * @brief   Send access request to MHUV2 receiver
 * @param[in] sender : pointer to MHUV2 sender interface
 * @return  0 on success, negative error code on failure
 */
static int mhuv2_send_access_request(struct MHUV2_SND *sender)
{
	uint32_t snd_timeout = TIMEOUT_TICKS;

	/* Send Access Request */
	sender->ACCESS_REQUEST = MHU_ACC_REQ;

	if (!(sender->ACCESS_READY & MHU_ACC_RDY)) {
		while (snd_timeout) {
			if ((sender->ACCESS_READY & MHU_ACC_RDY)) {
				/* Receiver is ready */
				break;
			}
			--snd_timeout;
		}
		if (!snd_timeout) {
			/* Receiver is busy */
			sender->ACCESS_REQUEST = !MHU_ACC_REQ;
			return -EBUSY;
		}
	}

	return 0;
}

/**
 * @fn      static int mhuv2_send(const struct device *dev, int wait, uint32_t ch_id,
 *				const void *pdata, int size)
 * @brief   Send data on MHUV2
 * @param[in] dev   : pointer to Runtime device structure
 * @param[in] wait  : time to wait for the data to be sent
 * @param[in] ch_id : channel identifier
 * @param[in] pdata : pointer to data
 * @param[in] size  : data size in bytes
 * @return  0 on success, negative error code on failure
 */
static int mhuv2_send(const struct device *dev, int wait, uint32_t ch_id,
		      const void *pdata, int size)
{
	struct mhuv2_device_data *data = DRV_MHUV2_DATA(dev);
	int ret = 0;

	ARG_UNUSED(wait);
	ARG_UNUSED(size);

	if ((dev == NULL) || (pdata == NULL) || ch_id >= data->max_ch) {
		return -EINVAL;
	}

	struct MHUV2_SND *SND = (struct MHUV2_SND *)DEVICE_MMIO_GET(dev);

	/* CH_ST holds the whole 32-bit word, not just bit 0.
	 * ipm_send() contract: -EBUSY while the previous word is unconsumed
	 * (CH_SET would overwrite it).  Checked before touching ACCESS_REQUEST:
	 * the shared register may be held high for the in-flight word, and
	 * mhuv2_send_isr() clears it once CH_ST reads 0. */
	if (SND->CHANNEL[ch_id].CH_ST != 0) {
		return -EBUSY;
	}

	ret = mhuv2_send_access_request(SND);
	if (ret < 0) {
		return ret;
	}

	/* Clear Interrupt Status */
	SND->INT_CLR = (NR2R_INTR | R2NR_INTR | CHCOMB_INTR);
	/* Clear Interrupt generation (NR2R Int, R2NR Int, Combined Int) */
	SND->INT_EN = SND->INT_EN & ~(NR2R_INTR | R2NR_INTR | CHCOMB_INTR);
	/* Enable Interrupt generation (NR2R Int, R2NR Int, Combined Int) */
	SND->INT_EN = (NR2R_INTR | R2NR_INTR | CHCOMB_INTR);

	/* Clear any pending channel interrupts */
	SND->CHANNEL[ch_id].CH_INT_CLR = MHU_CH_INT_CLR;

	SND->CHANNEL[ch_id].CH_INT_EN = MHU_CH_INT_EN;
	SND->CHANNEL[ch_id].CH_SET = *((uint32_t *)pdata);

	return 0;
}

/**
 * @fn      static void mhuv2_register_cb(const struct device *dev,
 *				ipm_callback_t cb, void *user_data)
 * @brief   Register for MHUV2 data callback
 * @param[in] dev	: pointer to Runtime device structure
 * @param[in] cb	: pointer to callback function
 * @param[in] user_data : pointer to user private data
 * @return  None
 */
static void mhuv2_register_cb(const struct device *dev,
		ipm_callback_t cb, void *user_data)
{
	struct mhuv2_device_data *mhuv2_cb_data = DRV_MHUV2_DATA(dev);

	mhuv2_cb_data->callback = cb;
	mhuv2_cb_data->user_data = user_data;
}

/**
 * @fn      static uint32_t mhuv2_max_ch_val_get(const struct device *dev)
 * @brief   Fetch the max channels supported
 * @param[in] dev : pointer to Runtime device structure
 * @return  Supported maximum MHU v2 channels
 */
static uint32_t mhuv2_max_ch_val_get(const struct device *dev)
{
	struct mhuv2_device_data *drv_data = DRV_MHUV2_DATA(dev);

	return drv_data->max_ch;
}

/**
 * @fn      static int mhuv2_set_enabled(const struct device *dev, int enable)
 * @brief   Enable receiver MHU v2 interrupt.
 *	    Shall be used only for receiver side MHU
 * @param[in] dev    : pointer to Runtime device structure
 * @param[in] enable : Flag for enabling mhu
 * @return  0 on success, negative error code on failure
 */
static int mhuv2_set_enabled(const struct device *dev, int enable)
{
	const struct mhuv2_device_config *config = DRV_MHUV2_CFG(dev);

	/* Return error if Tx MHU is referenced */
	if (config->irq_type) {
		return -ENOTSUP;
	}

	struct MHUV2_REC *REC = (struct MHUV2_REC *)DEVICE_MMIO_GET(dev);

	/* Clear Interrupt Status */
	REC->INT_CLR = (NR2R_INTR | R2NR_INTR | CHCOMB_INTR);
	/* Clear Interrupt generation (NR2R Int, R2NR Int, Combined Int) */
	REC->INT_EN = REC->INT_EN & ~(NR2R_INTR | R2NR_INTR | CHCOMB_INTR);

	if (enable) {
		/* Enable Interrupt generation (Combined CH Int) */
		REC->INT_EN = CHCOMB_INTR;
		/* Enable interrupt */
		irq_enable(config->irq_num);
	} else {
		/* Disable interrupt */
		irq_disable(config->irq_num);
	}
	return 0;
}

/**
 * @fn      static int mhuv2_init(const struct device *dev)
 * @brief   Initialise  MHU v2
 * @param[in] dev : pointer to Runtime device structure
 * @return  0 on success, negative error code on failure
 */
static int mhuv2_init(const struct device *dev)
{
	const struct mhuv2_device_config *config	= DRV_MHUV2_CFG(dev);
	struct mhuv2_device_data *data			= DRV_MHUV2_DATA(dev);

	DEVICE_MMIO_MAP(dev, K_MEM_CACHE_NONE);

	config->irq_init_func(dev);
	data->callback	= NULL;
	data->user_data	= NULL;

	if (config->irq_type) {
		struct MHUV2_SND *SND = (struct MHUV2_SND *)DEVICE_MMIO_GET(dev);
		uint8_t ch = 0;

		data->max_ch =
		(((struct MHUV2_SND *)DEVICE_MMIO_GET(dev))->MHU_CFG & MHU_CFG_DEF_Msk);
		/* Clear Interrupt generation (NR2R Int, R2NR Int, Combined Int) */
		SND->INT_EN = SND->INT_EN & ~(NR2R_INTR | R2NR_INTR | CHCOMB_INTR);
		/* Clear Interrupt Status */
		SND->INT_CLR = (NR2R_INTR | R2NR_INTR | CHCOMB_INTR);

		for (ch = 0; ch < data->max_ch; ch++) {
			/* Clear any pending channel interrupts */
			SND->CHANNEL[ch].CH_INT_EN &= ~MHU_CH_INT_EN;
			SND->CHANNEL[ch].CH_INT_CLR = MHU_CH_INT_CLR;
		}

		/* Enable interrupt */
		irq_enable(config->irq_num);
	} else {
		data->max_ch =
		(((struct MHUV2_REC *)DEVICE_MMIO_GET(dev))->MHU_CFG & MHU_CFG_DEF_Msk);
	}

	return 0;
}

/**
 * @fn      static void mhuv2_send_isr(const struct device *dev)
 * @brief   Sender MHU v2's interrupt service routine
 * @param[in] dev : pointer to Runtime device structure
 * @return  None
 */
static void mhuv2_send_isr(const struct device *dev)
{
	struct MHUV2_SND *SND			= (struct MHUV2_SND *)DEVICE_MMIO_GET(dev);
	uint32_t snd_int_st			= SND->INT_ST;
	struct mhuv2_device_data *drv_data	= DRV_MHUV2_DATA(dev);
	uint8_t ch_id;

	/* Check NR2R interrupt Status */
	if ((snd_int_st & NR2R_INTR) == NR2R_INTR) {
		SND->INT_CLR = NR2R_INTR;
	}
	/* Check R2NR interrupt status */
	if ((snd_int_st & R2NR_INTR) == R2NR_INTR) {
		SND->INT_CLR = R2NR_INTR;
	}
	/* Check Combined interrupt status */
	if (((snd_int_st & CHCOMB_INTR) == CHCOMB_INTR) && (SND->CH_INT_ST0 != 0x0)) {
		for (ch_id = 0 ; ch_id < drv_data->max_ch; ++ch_id) {
			if ((SND->CHANNEL[ch_id].CH_INT_ST & MHU_CH_INT_ST_SET)
				== MHU_CH_INT_ST_SET) {
				/* Ack the CHCOMB interrupt */
				SND->CHANNEL[ch_id].CH_INT_CLR = MHU_CH_INT_CLR;
				/* Channel's CH_INT_EN makes sure */
				/* the interrupt is generated on */
				/* setting CH_SET. */
				/* CH_ST is checked to make sure */
				/* receiver got the data and */
				/* set ACC_REQ to 0. */
				if ((SND->CHANNEL[ch_id].CH_ST == 0x0) &&
				    (SND->CHANNEL[ch_id].CH_INT_EN & MHU_CH_INT_EN)) {
					SND->CHANNEL[ch_id].CH_INT_EN
							&= ~(MHU_CH_INT_EN);
					SND->ACCESS_REQUEST = !MHU_ACC_REQ;
					if (drv_data->callback) {
						drv_data->callback(dev, drv_data->user_data,
								ch_id, NULL);
					}
				}
			}
		}
	}
}

/**
 * @fn      static void mhuv2_recv_isr(const struct device *dev)
 * @brief   Recriver MHU v2's interrupt service routine
 * @param[in] dev : pointer to Runtime device structure
 * @return  None
 */
static void mhuv2_recv_isr(const struct device *dev)
{
	struct mhuv2_device_data *drv_data	= DRV_MHUV2_DATA(dev);
	uint8_t offset				= 0;
	volatile uint32_t recv_ch_status_reg;
	uint8_t ch_id;
	uint32_t ch_sts;

	struct MHUV2_REC *RECV = (struct MHUV2_REC *)DEVICE_MMIO_GET(dev);

	for (ch_id = 0; ch_id < drv_data->max_ch; ch_id++) {
		if (ch_id >= CHCOMB_INT_ST0_BEGIN &&
		    ch_id <= CHCOMB_INT_ST0_END) {
			offset = CHCOMB_INT_ST0_BEGIN;
			recv_ch_status_reg = RECV->CH_INT_ST0;
		} else if (ch_id >= CHCOMB_INT_ST1_BEGIN &&
			ch_id <= CHCOMB_INT_ST1_END) {
			offset = CHCOMB_INT_ST1_BEGIN;
			recv_ch_status_reg = RECV->CH_INT_ST1;
		} else if (ch_id >= CHCOMB_INT_ST2_BEGIN &&
			ch_id <= CHCOMB_INT_ST2_END) {
			offset = CHCOMB_INT_ST2_BEGIN;
			recv_ch_status_reg = RECV->CH_INT_ST2;
		} else if (ch_id >= CHCOMB_INT_ST3_BEGIN &&
			ch_id <= CHCOMB_INT_ST3_END) {
			offset = CHCOMB_INT_ST3_BEGIN;
			recv_ch_status_reg = RECV->CH_INT_ST3;
		}
		if ((recv_ch_status_reg) & (0x1 << (ch_id - offset))) {
			ch_sts = RECV->CHANNEL[ch_id].CH_ST;
			if (drv_data->callback) {
				drv_data->callback(dev, drv_data->user_data, ch_id, &ch_sts);
			}
			RECV->CHANNEL[ch_id].CH_CLR = MHU_CLR_COMPLETE_CH;
		}
	}
}

/**
 * @fn      static void mhuv2_isr(const struct device *dev)
 * @brief   MHU v2's interrupt service routine
 * @param[in] dev : pointer to Runtime device structure
 * @return  None
 */
static void mhuv2_isr(const struct device *dev)
{
	const struct mhuv2_device_config *config = DRV_MHUV2_CFG(dev);

	if (config->irq_type) {
		mhuv2_send_isr(dev);
	} else {
		mhuv2_recv_isr(dev);
	}
}

/**
 * @fn      static int mhuv2_poll_out(const struct device *dev, uint32_t ch_id
 *				const void *pdata, int size, k_timeout_t timeout)
 * @brief   MHU v2 sends data in polling mode
 * @param[in] dev     : pointer to Runtime device structure
 * @param[in] ch_id   : channel identifier
 * @param[in] pdata   : pointer to data
 * @param[in] size    : data size in bytes
 * @param[in] timeout : wait timeout in ms
 * @return    0 the receiver has read the word
 *	    -EAGAIN posted, not read in time; it can still be read later, and
 *		    ACCESS_REQUEST stays raised for that
 *	    -EBUSY  not posted: an earlier word is unread, or no access
 *	    other negative error code on failure
 */
static int mhuv2_poll_out(const struct device *dev, uint32_t ch_id,
			const void *pdata, int size, k_timeout_t timeout)
{
	const struct mhuv2_device_config *config	= DRV_MHUV2_CFG(dev);
	struct mhuv2_device_data *data			= DRV_MHUV2_DATA(dev);
	uint64_t usec_timeout;
	bool ack = false;
	bool prev_irq_en_sts = false;
	int ret;

	ARG_UNUSED(size);

	if (!config->irq_type) {
		return -ENOTSUP;
	}

	if ((dev == NULL) || (pdata == NULL) || ch_id >= data->max_ch) {
		return -EINVAL;
	}

	prev_irq_en_sts = irq_is_enabled(config->irq_num);
	if (prev_irq_en_sts) {
		/* Disable interrupt if enabled previously */
		irq_disable(config->irq_num);
	}

	struct MHUV2_SND *SND = (struct MHUV2_SND *)DEVICE_MMIO_GET(dev);

	/* Busy while the previous word is unconsumed. Checked before touching
	 * ACCESS_REQUEST: it may be held high for the in-flight word. */
	if (SND->CHANNEL[ch_id].CH_ST != 0) {
		ret = -EBUSY;
		goto out;
	}

	ret = mhuv2_send_access_request(SND);
	if (ret < 0) {
		/* Access not granted: restore the NVIC line before returning */
		goto out;
	}

	/* Clear Interrupt Status */
	SND->INT_CLR = (NR2R_INTR | R2NR_INTR | CHCOMB_INTR);
	/* Clear Interrupt generation (NR2R Int, R2NR Int, Combined Int) */
	SND->INT_EN = SND->INT_EN & ~(NR2R_INTR | R2NR_INTR | CHCOMB_INTR);

	/* Clear any pending channel interrupts */
	SND->CHANNEL[ch_id].CH_INT_CLR = MHU_CH_INT_CLR;

	/* Disable channel interrupt and set ch data */
	SND->CHANNEL[ch_id].CH_INT_EN &= ~MHU_CH_INT_EN;
	SND->CHANNEL[ch_id].CH_SET     = *((uint32_t *)pdata);

	usec_timeout = (k_ticks_to_us_near64(timeout.ticks) * CPU_LOOPS_PER_USEC);

	/* wait for the current ch xfer to complete */
	while (usec_timeout--) {
		if (SND->CHANNEL[ch_id].CH_ST == 0) {
			ack = true;
			break;
		}
	}

	/* The word can have been read since the last look, or never looked at. */
	ack = ack || (SND->CHANNEL[ch_id].CH_ST == 0);

	/* Drop the access request only when the word has been read (alp-sdk
	 * change, #3273). An unread word is still in flight: the receiver may
	 * need the request to come and read it, and a retry returns -EBUSY
	 * above without raising it again. mhuv2_send() holds it as long.
	 *
	 * The next call that finds the channel empty posts its own word under
	 * the same request and drops it here, or in mhuv2_send_isr().
	 * If nobody calls again, the request stays raised, also while this core
	 * is suspended: this driver has no suspend hook that clears it. The
	 * receiver side is then asked to stay accessible, which can cost power.
	 * Not measured.
	 *
	 * Limits: ACCESS_REQUEST is shared by all channels, but only this one is
	 * checked (only channel 0 is used); and a sender that preempts between
	 * the check and the clear loses the request for its own word. */
	if (ack) {
		SND->ACCESS_REQUEST = !MHU_ACC_REQ;
	}

	ret = ack ? 0 : -EAGAIN;

out:
	if (prev_irq_en_sts) {
		/* Enable interrupt if enabled previously */
		irq_enable(config->irq_num);
	}

	return ret;
}

/**
 * @fn      static int mhuv2_poll_in(const struct device *dev, uint32_t ch_id
 *				const void *pdata, int size, k_timeout_t timeout)
 * @brief   MHU v2 receives data in polling mode
 * @param[in] dev     : pointer to Runtime device structure
 * @param[in] ch_id   : channel identifier
 * @param[in] pdata   : pointer to data
 * @param[in] size    : data size in bytes
 * @param[in] timeout : wait timeout in ms
 * @return    0 on success, negative error code on failure
 */
static int mhuv2_poll_in(const struct device *dev, uint32_t ch_id,
			const void *pdata, int size, k_timeout_t timeout)
{
	const struct mhuv2_device_config *config = DRV_MHUV2_CFG(dev);
	struct mhuv2_device_data *data = DRV_MHUV2_DATA(dev);
	uint64_t usec_timeout;

	ARG_UNUSED(size);

	if (config->irq_type) {
		return -ENOTSUP;
	}

	if ((dev == NULL) || (pdata == NULL) || ch_id >= data->max_ch) {
		return -EINVAL;
	}

	struct MHUV2_REC *RECV = (struct MHUV2_REC *)DEVICE_MMIO_GET(dev);

	usec_timeout = (k_ticks_to_us_near64(timeout.ticks) * CPU_LOOPS_PER_USEC);

	/* wait for channel data to arrive */
	while (usec_timeout--) {
		if (RECV->CHANNEL[ch_id].CH_ST) {
			(*(uint32_t *)pdata) = RECV->CHANNEL[ch_id].CH_ST;
			RECV->CHANNEL[ch_id].CH_CLR = MHU_CLR_COMPLETE_CH;
			return 0;
		}
	}
	return -EAGAIN;
}

/**
 * @fn      static int mhuv2_max_data_size_get(const struct device *dev)
 * @brief   Report the maximum payload size of a single MHUV2 transfer.
 * @param[in] dev : pointer to Runtime device structure
 * @return  sizeof(uint32_t) -- CH_SET/CH_ST is a single 32-bit register.
 *
 * Mandatory in struct ipm_driver_api: ipm_max_data_size_get() dereferences it
 * unconditionally, so leaving it NULL faults any caller that asks.
 */
static int mhuv2_max_data_size_get(const struct device *dev)
{
	ARG_UNUSED(dev);

	return (int)sizeof(uint32_t);
}

static DEVICE_API(ipm, mhuv2_driver_api) = {
	.send			= mhuv2_send,
	.register_callback	= mhuv2_register_cb,
	.max_data_size_get	= mhuv2_max_data_size_get,
	.max_id_val_get		= mhuv2_max_ch_val_get,
	.set_enabled		= mhuv2_set_enabled,
#ifdef CONFIG_IPM_CALLBACK_ASYNC
	.complete		= NULL,
#endif
	.poll_out		= mhuv2_poll_out,
	.poll_in		= mhuv2_poll_in
};

#if defined(CONFIG_ARM_MHUV2)
#define ARM_MHUV2_DATA_INST(n)						\
	static void mhuv2_##n##_irq_init(const struct device *dev)	\
	{								\
		IRQ_CONNECT(DT_INST_IRQN(n),				\
			    0,						\
			    mhuv2_isr,					\
			    DEVICE_DT_INST_GET(n), 0);			\
	}								\
	static const struct mhuv2_device_config mhuv2_cfg_##n = {	\
		DEVICE_MMIO_ROM_INIT(DT_DRV_INST(n)),			\
		.irq_num = DT_INST_IRQN(n),				\
		.irq_init_func = mhuv2_##n##_irq_init,			\
		.irq_type = DT_INST_IRQ_HAS_NAME(n, tx),		\
	};								\
	static struct mhuv2_device_data mhuv2_data_##n;			\
									\
	DEVICE_DT_INST_DEFINE(n,					\
			      mhuv2_init,				\
			      NULL,					\
			      &mhuv2_data_##n,				\
			      &mhuv2_cfg_##n, PRE_KERNEL_1,		\
			      CONFIG_KERNEL_INIT_PRIORITY_DEFAULT,	\
			      &mhuv2_driver_api);
#endif

DT_INST_FOREACH_STATUS_OKAY(ARM_MHUV2_DATA_INST)
