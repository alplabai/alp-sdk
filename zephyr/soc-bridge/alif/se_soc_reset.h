/*
 * Copyright (c) 2026 Alp Lab AB
 *
 * SPDX-License-Identifier: Apache-2.0
 *
 * Alif Ensemble: ask the Secure Enclave (SE) to restart the whole chip, from
 * any context: a thread, a fault handler, the watchdog NMI, sys_arch_reboot().
 * See se_soc_reset.c for the design.
 */
#ifndef ALP_SE_SOC_RESET_H
#define ALP_SE_SOC_RESET_H

#include <zephyr/device.h>

/*
 * The two waits of one attempt, handed to the MHUv2 IPM driver as timeouts.
 *
 * The driver does NOT measure time. It turns a timeout into a number of
 * mailbox register reads: whole kernel ticks x microseconds per tick x core
 * clock in MHz. With the default 10 kHz tick:
 *
 *                             M55-HE (160 MHz)   M55-HP (400 MHz)
 *   ACK_WAIT_US    100        16000 reads        40000 reads
 *   ANSWER_WAIT_US 1000       160000 reads       400000 reads
 *
 * A read takes many core cycles, so the real time is that many times longer
 * than the name says. A slower kernel tick rounds both up to one tick.
 *
 * On top of these, the driver's access-request loop has its own fixed limit
 * of 0xFFFF00 (16776960) reads, used up only when the SE side never grants
 * access. That loop dominates the worst case of one attempt: seconds, not
 * milliseconds.
 *
 * PROVISIONAL: the values are not tuned. tests/zephyr/aen_se_soc_reset
 * (mode SILENT) measures the real time of each part on a board.
 */
#define ALP_SE_SOC_RESET_ACK_WAIT_US    100
#define ALP_SE_SOC_RESET_ANSWER_WAIT_US 1000

/*
 * Make ONE attempt to hand the "reset the SoC" request to the SE.
 *
 * It restarts everything: this core, the other M55 and Linux on the A32.
 *
 * No return value means that the chip was reset. A reset ends the program, so
 * a return only says how far the request got.
 *
 * Try again after these:
 *
 *   0        the SE has read the request; the chip was still running after the
 *            answer wait. The restart can follow at any moment.
 *   -EAGAIN  the request is posted, the SE has not read it in time. It may
 *            still act on it later.
 *   -EBUSY   not posted: an earlier word is still unread, or the SE side did
 *            not grant access.
 *
 * Set-up errors. Trying again does not help, so do not loop on them:
 *
 *   -ENODEV   a mailbox device is not ready; no attempt was made
 *   -EINVAL   the send mailbox has no channel 0
 *   -ENOTSUP  the send device is a receive mailbox
 *   -ENOSYS   the IPM driver has no polling functions
 *
 * Each attempt ends with a bounded wait, so a caller needs no delay of its own.
 * A watchdog handler repeats for ever. A caller that gives up does so after a
 * minimum TIME, counted in core cycles or register reads, not after a number of
 * tries: a try can take anything from microseconds (an old answer was waiting)
 * to seconds.
 *
 * It uses no kernel object, no kernel time and no logging.
 *
 * From a THREAD, call it only when the chip is meant to go down, and do not go
 * back to normal work afterwards, even if it seems to have failed:
 *
 *  - It takes the SE's answers. An SE service call in another thread can time
 *    out, or can take the answer to this request for its own and return
 *    success with wrong data: se_service_get_rnd_num() then returns 0 and a
 *    buffer of zeros.
 *  - Interrupts are locked while it posts. That is short when the SE grants
 *    access, and can be seconds when it does not.
 *  - The restart may still come, at any time.
 */
int alp_se_soc_reset_try(void);

/* The same with explicit mailbox devices, for tests and measurements. */
int alp_se_soc_reset_try_on(const struct device *send_dev, const struct device *recv_dev);

#endif /* ALP_SE_SOC_RESET_H */
