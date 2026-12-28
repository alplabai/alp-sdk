/*
 * Copyright (c) 2026 Alp Lab AB
 *
 * SPDX-License-Identifier: Apache-2.0
 *
 * ================ ADR 0017 Tier-1.5 (thin glue over hal_alif) ================
 *
 * Tested on both M55 cores of an E1M-AEN803: a request from a thread, from the
 * watchdog NMI over a busy loop, over irq_lock() and over a running SE call, and
 * from sys_reboot(), also in a fault handler (se_sys_reboot.c), restarted the chip
 * every time. Not tested: a Secure Enclave that has really stopped, a program in
 * MRAM and other modules. docs/aen-se-services.md has the results.
 *
 * Alif Ensemble: whole-chip restart through the Secure Enclave (SE), usable
 * from an NMI (alp-sdk#3273). API and return values: se_soc_reset.h.
 *
 * The message layout and the service number come from hal_alif's protocol
 * headers; the mailbox access is the in-tree MHUv2 IPM driver
 * (zephyr/drivers/ipm/ipm_arm_mhuv2.c). There is no register access here.
 *
 * Why not hal_alif's se_service_boot_reset_soc(): it takes a mutex, waits on
 * semaphores and, if the SE does not answer, can retry for about 17 minutes.
 * In an NMI that has interrupted another SE call it could never get the mutex,
 * and it would overwrite the message buffer that call shares with the SE.
 *
 * What makes this one safe there:
 *
 *  - Only ipm_poll_out() / ipm_poll_in(), which count register reads. Nothing
 *    needs the scheduler, an interrupt or the system timer (sys_reboot() has
 *    already stopped SysTick when it calls sys_arch_reboot()).
 *  - A message buffer of its own. It always holds the same request, and the
 *    fields are written directly, never cleared first. So it does not matter
 *    if an NMI interrupts a thread in here, or if the SE reads the buffer
 *    while a later attempt writes it again.
 *  - Interrupts are locked around the post. The MHU ORs a new word into the
 *    channel, so a second sender between the driver's "channel free" check and
 *    its write would give the SE a mixed address. The lock covers one direction
 *    only: nobody gets between OUR check and OUR write. If this call has itself
 *    interrupted another sender between its check and its write, that sender
 *    still writes when it goes on. So the caller must not let it go on: an NMI
 *    repeats until the chip restarts, a thread does not return to normal work.
 *  - A channel that is still busy is left alone, for the same reason. The word
 *    in it can be our own from the attempt before. The driver keeps the access
 *    request raised as long as a word is unread, so the SE can still read it,
 *    and the buffer behind it still holds the request.
 *  - The answer wait at the end of every attempt also empties the receive
 *    mailbox. The answer to an interrupted SE call would otherwise stay there,
 *    since its interrupt cannot run, and could keep the SE from going on.
 */
#include <errno.h>
#include <stdbool.h>
#include <stdint.h>

#include <zephyr/cache.h>
#include <zephyr/device.h>
#include <zephyr/devicetree.h>
#include <zephyr/drivers/ipm.h>
#include <zephyr/irq.h>
#include <zephyr/kernel.h>
#include <zephyr/sys/barrier.h>
#include <zephyr/sys/util.h>

#include <services_lib_ids.h>
#include <services_lib_protocol.h>
#include <soc_memory_map.h>

#include "se_soc_reset.h"

/* The SE service channel, CH_ID in hal_alif's se_service.c. */
#define SE_CH_ID 0U

#if defined(CONFIG_DCACHE_LINE_SIZE) && (CONFIG_DCACHE_LINE_SIZE > 0)
#define MSG_ALIGN CONFIG_DCACHE_LINE_SIZE
#else
#define MSG_ALIGN 32
#endif

/*
 * The buffer lives in .bss. SRAM0 is not an option: Linux on the A32 owns it
 * on these modules and could overwrite the request.
 */
BUILD_ASSERT(DT_SAME_NODE(DT_CHOSEN(zephyr_sram), DT_NODELABEL(dtcm)),
	     "CONFIG_ALP_SDK_ALIF_SE_SOC_RESET and CONFIG_ALP_SDK_ALIF_SE_SYS_REBOOT: the main "
	     "RAM (chosen zephyr,sram) must be the core's own DTCM, because the SE reads the "
	     "reset request from there");

/* The SE reads this layout from memory. */
BUILD_ASSERT(sizeof(service_header_t) == 8, "unexpected SE request header size");

/* Whole cache lines of its own, so that the flush touches nothing else. */
static union {
	service_header_t hdr;
	uint8_t pad[ROUND_UP(sizeof(service_header_t), MSG_ALIGN)];
} reset_msg __aligned(MSG_ALIGN);

int alp_se_soc_reset_try_on(const struct device *send_dev, const struct device *recv_dev)
{
	uint32_t address;
	uint32_t answer;
	unsigned int key;
	int ret;

	if (!device_is_ready(send_dev) || !device_is_ready(recv_dev)) {
		return -ENODEV;
	}

	reset_msg.hdr.hdr_service_id = SERVICE_BOOT_RESET_SOC;
	reset_msg.hdr.hdr_flags = 0U;
	reset_msg.hdr.hdr_error_code = 0U;
	reset_msg.hdr.hdr_padding = 0U;
	barrier_dsync_fence_full();
	(void)sys_cache_data_flush_range(&reset_msg, sizeof(reset_msg));

	address = local_to_global(&reset_msg);

	key = irq_lock();
	ret = ipm_poll_out(send_dev, SE_CH_ID, &address, (int)sizeof(address),
			   K_USEC(ALP_SE_SOC_RESET_ACK_WAIT_US));
	irq_unlock(key);

	/* The value does not matter: this is the wait, and it empties the mailbox. */
	(void)ipm_poll_in(recv_dev, SE_CH_ID, &answer, (int)sizeof(answer),
			  K_USEC(ALP_SE_SOC_RESET_ANSWER_WAIT_US));

	return ret;
}

#define SEND_DEV DEVICE_DT_GET(DT_PHANDLE(DT_NODELABEL(se_service), mhuv2_send_node))
#define RECV_DEV DEVICE_DT_GET(DT_PHANDLE(DT_NODELABEL(se_service), mhuv2_recv_node))

int alp_se_soc_reset_try(void)
{
	return alp_se_soc_reset_try_on(SEND_DEV, RECV_DEV);
}

bool alp_se_soc_reset_ready(void)
{
	return device_is_ready(SEND_DEV) && device_is_ready(RECV_DEV);
}
