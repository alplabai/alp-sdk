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

#include <stdbool.h>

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
 * A read takes 11 core cycles (measured on both cores of an E1M-AEN803), so the
 * real time is 11 times longer than the name says: about 1.1 ms and 11 ms. A
 * slower kernel tick rounds both up to one tick.
 *
 * On top of these, the driver's access-request loop has its own fixed limit
 * of 0xFFFF00 (16776960) reads, used up only when the SE side never grants
 * access. That loop dominates the worst case of one attempt. Measured with it,
 * a whole attempt takes 1164 ms on the M55-HE and 472 ms on the M55-HP.
 *
 * PROVISIONAL: the values are not tuned. tests/zephyr/aen_se_soc_reset
 * (mode SILENT) is the measurement.
 */
#define ALP_SE_SOC_RESET_ACK_WAIT_US    100
#define ALP_SE_SOC_RESET_ANSWER_WAIT_US 1000

/*
 * How long sys_reboot() tries before it prints that the chip has not restarted.
 * It goes on trying after that (se_sys_reboot.c).
 *
 * Two attempts of the longest kind take 2.3 s on the M55-HE (measured, see
 * above), so the value has a wide margin. All times here are measured with the
 * code in ITCM. sys_reboot() switches the caches off, so code in MRAM takes
 * longer; that is not measured. The time is checked between two attempts, so the
 * message can come later by one long attempt.
 *
 * Measure it in steps: the 32-bit cycle counter wraps after 10.7 s at 400 MHz.
 */
#define ALP_SE_SOC_RESET_REPORT_MS 15000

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
 *            not grant access. After -EAGAIN the earlier word is this request
 *            itself, and the SE can still read it.
 *
 * Set-up errors. Trying again does not help:
 *
 *   -ENODEV   a mailbox device is not ready; no attempt was made
 *   -EINVAL   the send mailbox has no channel 0
 *   -ENOTSUP  the send device is a receive mailbox
 *   -ENOSYS   the IPM driver has no polling functions
 *
 * The last three are faults of the build. For the first one, ask
 * alp_se_soc_reset_ready() at start-up, before the watchdog is armed, as
 * alp_wdt_open() does.
 *
 * Each attempt ends with a bounded wait, so a caller needs no delay of its own.
 * The watchdog handler (src/backends/wdt/zephyr_drv.c) repeats for ever,
 * whatever this returns; sys_reboot() (se_sys_reboot.c) does too, but stops
 * the core after a set-up error. Nothing rescues a core from there if the SE never answers: it
 * stays there until an external reset or a power cycle. A caller that limits its
 * tries should limit the TIME, not the number: a try can take anything from
 * microseconds (an old answer was waiting) up to about 1.2 s.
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
 *    access, and up to about 1.2 s when it does not.
 *  - The restart may still come, at any time.
 */
int alp_se_soc_reset_try(void);

/* Are both mailbox devices ready, so that an attempt is made at all? */
bool alp_se_soc_reset_ready(void);

/* The same with explicit mailbox devices, for tests and measurements. */
int alp_se_soc_reset_try_on(const struct device *send_dev, const struct device *recv_dev);

#endif /* ALP_SE_SOC_RESET_H */
