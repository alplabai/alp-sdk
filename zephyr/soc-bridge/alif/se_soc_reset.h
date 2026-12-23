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
 * a return only says how far the request got:
 *
 *   0        the SE has read the request; the chip was still running after the
 *            answer wait. The restart can follow at any moment.
 *   -EAGAIN  the request is posted, the SE has not read it yet. It still acts
 *            on it once it does.
 *   -EBUSY   not posted: an earlier word is still unread, or the SE side did
 *            not grant access.
 *   -ENODEV  a mailbox device is not ready; no attempt was made.
 *
 * On anything but -ENODEV call it again: for ever (watchdog), or a few times
 * before giving up (sys_arch_reboot()). Each attempt ends with a bounded wait,
 * so a caller needs no delay of its own.
 *
 * It uses no kernel object, no kernel time and no logging. It holds interrupts
 * locked while it posts. Call it only when the chip is meant to go down: it
 * throws away whatever the SE has answered, so an SE service call running in
 * another thread can time out.
 */
int alp_se_soc_reset_try(void);

/* The same with explicit mailbox devices, for tests and measurements. */
int alp_se_soc_reset_try_on(const struct device *send_dev, const struct device *recv_dev);

#endif /* ALP_SE_SOC_RESET_H */
