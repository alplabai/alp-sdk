/*
 * Copyright 2026 Alp Lab AB
 * SPDX-License-Identifier: Apache-2.0
 */

/**
 * @file peripheral.h
 * @brief Alp SDK peripheral abstraction (I2C, SPI, GPIO, UART).
 *
 * Thin C99 surface that the alp-studio pin allocator targets.  The studio
 * picks a peripheral instance per block at codegen time; this header is
 * what the generated init/usage code (and any hand-written application
 * code) calls into.
 *
 * Each peripheral handle is opaque.  Backends are picked by the
 * `<alp/backend.h>` registry mechanism; the Zephyr backends live
 * under `src/backends/<peripheral>/` and the Yocto / baremetal
 * backends fill in alongside their respective build trees.
 *
 * @par ABI status: [ABI-STABLE]
 *      v0.1 surface; locked across every release since v0.1.
 *      See docs/abi-markers.md for the convention.
 */

#ifndef ALP_PERIPHERAL_H
#define ALP_PERIPHERAL_H

#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>

#include <alp/cap_instance.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Pixel format shared by the display, camera, and JPEG-encoder APIs.
 *
 * @ref ALP_PIXFMT_YUV420_PLANAR and @ref ALP_PIXFMT_NV12 were appended
 * (new numeric values after @ref ALP_PIXFMT_ARGB8888) for <alp/jpeg.h>'s
 * @c alp_jpeg_encode_req_t::format -- existing values are unchanged, so
 * this stays ABI-safe for every display/camera caller already switching
 * on this enum.
 *
 * @ref ALP_PIXFMT_GREY8, @ref ALP_PIXFMT_RAW8, and @ref ALP_PIXFMT_RAW10
 * were appended (new numeric values after @ref ALP_PIXFMT_NV12) for
 * <alp/camera.h> sensors that hand raw, undemosaiced pixels to the
 * application instead of an already-converted RGB/YUV frame -- again
 * additive only, existing values unchanged.  @ref ALP_PIXFMT_RAW8 and
 * @ref ALP_PIXFMT_RAW10 don't fix a Bayer order in the enum itself: which
 * of the four CFA arrangements (BGGR/GBRG/GRBG/RGGB) a frame actually
 * uses is a property of the SENSOR, not the request -- open()ing camera
 * @c N with @ref ALP_PIXFMT_RAW10 always yields that camera's native
 * order.  This API version has no runtime query for it (no
 * `alp_camera_get_format()`); an application learns the order the same
 * place it learns which sensor is wired at all -- the board/shield
 * documentation (e.g. docs/camera-shields.md's per-shield table) -- and
 * hardcodes it, the same way it already hardcodes the requested
 * width/height.  @ref ALP_PIXFMT_RAW10 is always delivered UNPACKED: one
 * 16-bit little-endian sample per pixel (the low 10 bits carry data, the
 * high 6 are zero), never the MIPI CSI-2 wire's 5-bytes-per-4-pixels
 * packed form -- so a frame's row stride is a caller-computable constant,
 * `width * 2`, with no pitch query needed either.
 */
typedef enum {
	ALP_PIXFMT_MONO_VLSB = 0, /**< 1 bpp, vertical bytes (SSD1306 native). */
	ALP_PIXFMT_RGB565    = 1,
	ALP_PIXFMT_RGB888    = 2,
	ALP_PIXFMT_ARGB8888  = 3,
	ALP_PIXFMT_YUV420_PLANAR =
	    4, /**< I420: separate Y, U, V planes, each its own base pointer + stride (4:2:0). */
	ALP_PIXFMT_NV12 =
	    5, /**< Semi-planar 4:2:0: one Y plane immediately followed by one interleaved U/V plane. */
	ALP_PIXFMT_GREY8 = 6, /**< 8 bpp mono, one byte per pixel, no colour info (e.g. OV9281). */
	ALP_PIXFMT_RAW8 =
	    7, /**< Sensor-native 8-bit raw: one byte per pixel, Bayer CFA (order is the sensor's) or mono. */
	ALP_PIXFMT_RAW10 =
	    8, /**< Sensor-native 10-bit raw, unpacked to one 16-bit little-endian sample per pixel (high 6 bits zero); Bayer CFA (order is the sensor's) or mono. */
} alp_pixfmt_t;

/** Status codes returned by ALP peripheral functions. */
typedef enum {
	ALP_OK               = 0,
	ALP_ERR_INVAL        = -1, /**< Invalid argument. */
	ALP_ERR_NOT_READY    = -2, /**< The handle is not in a state to perform this operation. */
	ALP_ERR_BUSY         = -3, /**< Peripheral busy. */
	ALP_ERR_TIMEOUT      = -4, /**< Transfer timed out. */
	ALP_ERR_IO           = -5, /**< Bus / line error. */
	ALP_ERR_NOSUPPORT    = -6, /**< Backend lacks this feature. */
	ALP_ERR_NOMEM        = -7, /**< Allocation failure. */
	ALP_ERR_OUT_OF_RANGE = -8, /**< Config exceeds the SoC's documented hardware caps. */
	ALP_ERR_NOT_PRESENT_ON_THIS_SOC =
	    -9, /**< Hardware does not exist on this silicon (silicon-absent). Paired with ALP_BACKEND_AVAILABLE() == 0 at compile time. */
	ALP_ERR_NOT_IMPLEMENTED =
	    -10, /**< Backend exists for this silicon but the implementation is a tracked stub (planned, not yet wired). Consult the linked @par Tracking: GitHub issue on the stub backend. */
	ALP_ERR_VERSION = -11, /**< Format/container version is newer than this reader supports. */
	ALP_ERR_NO_BACKEND =
	    -12, /**< .alpmodel has no blob for any backend available on this SoM (and no CPU fallback). */
	ALP_ERR_NO_FIT =
	    -13, /**< A backend matched but no blob fits the device NPU envelope (e.g. arena SRAM too small), and no CPU fallback. */
	ALP_ERR_NOT_FOUND = -14, /**< An explicitly-requested backend is absent from the package. */
	ALP_ERR_NOT_PROVISIONED =
	    -15, /**< Hardware identity store (e.g. the on-module EEPROM manifest) is blank / unprogrammed -- the module has not been provisioned by the factory tool yet. */
	ALP_STATUS_ENUM_FLOOR =
	    -15 /**< End-of-enum sentinel: equal to the most negative status code.  NOT a status -- never returned by any API.  Use it for membership checks (`s <= ALP_OK && s >= ALP_STATUS_ENUM_FLOOR`); keep it equal to the last real member when adding codes. */
} alp_status_t;

/**
 * @brief Return the stable symbolic name of a status code (e.g. "ALP_OK",
 *        "ALP_ERR_INVAL").
 *
 * Generated from the @ref alp_status_t enum by
 * scripts/gen_status_strings.py (src/status_strings.c) -- the enum is the
 * single source of truth, so every member (except the
 * @ref ALP_STATUS_ENUM_FLOOR sentinel) has a matching name here.  Cheap
 * (pure `.rodata` table lookup) and always compiled, unlike @ref
 * alp_status_description.
 *
 * @param status  Any @ref alp_status_t value.
 * @return Pointer to a static string.  A value outside the declared
 *         `ALP_STATUS_ENUM_FLOOR..ALP_OK` range returns the documented
 *         fallback `"ALP_STATUS_UNKNOWN"` -- never NULL.
 */
const char *alp_status_name(alp_status_t status);

/**
 * @brief Return a short human-readable description of a status code.
 *
 * Generated from each @ref alp_status_t member's inline doc comment
 * (first sentence) by scripts/gen_status_strings.py.  Intended for logs
 * and diagnostics, not for programmatic branching -- switch on the
 * @ref alp_status_t value itself for that.
 *
 * The description table is compiled in only when
 * `CONFIG_ALP_STATUS_DESCRIPTIONS` is enabled (default y); a
 * footprint-sensitive build can turn it off to drop the string table
 * while @ref alp_status_name stays available.  When compiled out, this
 * function still returns a documented fallback string instead of NULL.
 *
 * @param status  Any @ref alp_status_t value.
 * @return Pointer to a static string.  Never NULL: an out-of-range value
 *         returns a documented fallback, and a build with the
 *         description table disabled returns a string saying so.
 */
const char *alp_status_description(alp_status_t status);

/**
 * @brief Read the most recent error encountered on this thread.
 *
 * `alp_*_open` functions return NULL on failure for the v0.1 ABI
 * stability reason; this helper lets callers learn *why*.  Common
 * cases:
 *
 *   - @ref ALP_ERR_INVAL        — NULL config, bus_id out of range
 *   - @ref ALP_ERR_NOT_READY    — DT alias unset or device not ready
 *   - @ref ALP_ERR_NOMEM        — handle pool exhausted
 *   - @ref ALP_ERR_OUT_OF_RANGE — config exceeds the active SoC's caps
 *                                  (e.g. 16-bit ADC requested on a SoC
 *                                  whose ADC tops out at 12 bits)
 *   - @ref ALP_ERR_NOSUPPORT    — Zephyr driver returned -ENOTSUP
 *
 * The value is **thread-local** — concurrent open() calls on
 * different threads don't clobber each other's diagnostic.  A
 * successful open() on a thread clears its slot.  Every thread's
 * initial state (before that thread has called any `alp_*_open`) is
 * @ref ALP_OK.
 *
 * @return The thread's last error code, or @ref ALP_OK if no error
 *         has been recorded since the last successful open().
 */
alp_status_t alp_last_error(void);

/* ------------------------------------------------------------------ */
/* SDK lifecycle                                                       */
/* ------------------------------------------------------------------ */

/**
 * @brief Initialise the Alp SDK runtime.
 *
 * Applications SHOULD call this once at startup, before the first
 * `alp_*_open` call.  Today the call is thin -- the backend registry
 * is linker-section based and needs no runtime setup, so every
 * current backend works even when the call is skipped -- but future
 * backends (bridge links, clock bring-up, vendor HAL init) are
 * allowed to rely on it, so portable application code must not.
 *
 * Idempotent: calling it again after a successful return is a no-op
 * that returns @ref ALP_OK.
 *
 * Thread-safety: safe to call concurrently -- an atomic once-guard
 * ensures exactly one caller performs the bring-up work; the others
 * return @ref ALP_OK immediately.  Do NOT race @ref alp_deinit
 * against alp_init or against in-flight peripheral calls: the
 * deinit/re-init sequence is single-threaded by contract.
 *
 * @return @ref ALP_OK on success (the only result the current
 *         implementation produces).  Future backends may surface
 *         @ref ALP_ERR_NOT_READY / @ref ALP_ERR_IO when their
 *         bring-up work fails.
 *
 * @par ABI status: [ABI-EXPERIMENTAL] -- v0.9 new.
 */
alp_status_t alp_init(void);

/**
 * @brief Release SDK-global runtime state acquired by @ref alp_init.
 *
 * Peripheral handles are NOT closed for the caller -- close every
 * open handle first.  Idempotent; safe to call without a prior
 * @ref alp_init.  After it returns, @ref alp_init may be called
 * again to re-initialise.
 *
 * @return @ref ALP_OK on success (the only result the current
 *         implementation produces).
 *
 * @par ABI status: [ABI-EXPERIMENTAL] -- v0.9 new.
 */
alp_status_t alp_deinit(void);

/* ------------------------------------------------------------------ */
/* Delay primitives                                                    */
/* ------------------------------------------------------------------ */

/**
 * @brief Busy-wait for at least @p us microseconds.
 *
 * Backends use the platform's cycle-accurate spin primitive
 * (Zephyr's @c k_busy_wait, Yocto's @c clock_nanosleep with a
 * busy-loop fallback, vendor-HAL spin on baremetal).  Does not
 * yield to other threads -- callers needing scheduler-friendly
 * waits should use @ref alp_delay_ms for sub-thread-tick durations
 * or k_msleep / equivalent directly.
 *
 * Useful for sub-millisecond hardware-timing sequences (chip
 * power-on hold times, bus deassert intervals, post-write settle
 * delays).  Precision is platform-defined; the contract is
 * "at least @p us microseconds elapse before return".
 *
 * @param[in] us  Microseconds to spin.  0 = no-op.
 */
void alp_delay_us(uint32_t us);

/**
 * @brief Sleep the calling thread for at least @p ms milliseconds.
 *
 * Yields to the scheduler so other threads can run during the
 * wait (unlike @ref alp_delay_us).  On baremetal this falls
 * through to a calibrated busy-loop since there's no scheduler.
 *
 * @param[in] ms  Milliseconds to sleep.  0 = no-op.
 */
void alp_delay_ms(uint32_t ms);

/**
 * @brief Milliseconds since an arbitrary fixed epoch (usually boot).
 *
 * Monotonic and unaffected by wall-clock / RTC adjustments -- backends
 * source it from the platform's own monotonic clock (Zephyr's
 * @c k_uptime_get(), Yocto's @c clock_gettime(CLOCK_MONOTONIC), a
 * calibrated running total on the clockless baremetal fallback).  Two
 * epochs need not agree across backends, or even across two runs of the
 * same backend -- only subtraction between two readings taken by the
 * SAME process is meaningful, e.g. bounding a retry loop to a deadline:
 *
 * @code
 * uint64_t deadline_ms = alp_uptime_ms() + timeout_ms;
 * while (alp_uptime_ms() < deadline_ms) { ... }
 * @endcode
 *
 * Exists so OS-agnostic code (e.g. the `chips/cc3501e/` core, which
 * deliberately includes no Zephyr/vendor header) can measure real
 * elapsed time -- @ref alp_delay_ms alone lets a retry loop charge its
 * own back-off sleeps against a budget, but not the time spent in
 * between them (issue #1953).
 *
 * @par Wraparound: a @c uint64_t millisecond count wraps after roughly
 *      584 million years -- never, in practice.  Callers may compare two
 *      readings directly instead of needing wraparound-safe unsigned
 *      subtraction.
 *
 * @return Milliseconds since the epoch.
 *
 * @par ABI status: [ABI-EXPERIMENTAL] -- v0.17 new.
 */
uint64_t alp_uptime_ms(void);

/**
 * @brief Microseconds since an unspecified, backend-defined epoch.
 *
 * Same contract as @ref alp_uptime_ms, in microseconds: only the
 * difference between two readings in the same process is meaningful.
 * Exists so OS-agnostic code can wait "until N us after an event" instead
 * of "N us from now", letting CPU work it does in between count toward the
 * wait (the CC3501E bridge's inter-phase settles, #2052).
 *
 * @par Resolution: sub-microsecond where the backend has a cycle counter
 *      (Zephyr with CONFIG_TIMER_HAS_64BIT_CYCLE_COUNTER, e.g. AEN), else
 *      one kernel tick; CLOCK_MONOTONIC on Linux.  A reading can lag real
 *      time by up to one resolution step, so a deadline wait built on it
 *      may run short by that much on a tick-resolution backend.
 *
 * @return Microseconds since the epoch.
 *
 * @par ABI status: [ABI-EXPERIMENTAL] -- v0.17 new.
 */
uint64_t alp_uptime_us(void);

/* ------------------------------------------------------------------ */
/* GPIO                                                                */
/* ------------------------------------------------------------------ */

/** Pin direction. */
typedef enum { ALP_GPIO_INPUT = 0, ALP_GPIO_OUTPUT = 1 } alp_gpio_dir_t;

/** Pin pull configuration. */
typedef enum {
	ALP_GPIO_PULL_NONE = 0,
	ALP_GPIO_PULL_UP   = 1,
	ALP_GPIO_PULL_DOWN = 2
} alp_gpio_pull_t;

/** Edge for interrupt-on-change. */
typedef enum {
	ALP_GPIO_EDGE_NONE    = 0,
	ALP_GPIO_EDGE_RISING  = 1,
	ALP_GPIO_EDGE_FALLING = 2,
	ALP_GPIO_EDGE_BOTH    = 3
} alp_gpio_edge_t;

typedef struct alp_gpio alp_gpio_t;

typedef void (*alp_gpio_cb_t)(alp_gpio_t *pin, void *user);

/**
 * @brief Acquire a GPIO handle for the given studio-resolved pin id.
 *
 * @param pin_id  Implementation-defined pin id supplied by the
 *                alp-studio pin allocator.  On Zephyr this typically
 *                indexes into a generated devicetree label table.
 * @return  GPIO handle, or NULL on error.
 */
alp_gpio_t *alp_gpio_open(uint32_t pin_id);

/**
 * @brief Configure a pin's direction + pull-up / pull-down resistors.
 *
 * @param[in] pin   Handle from @ref alp_gpio_open.
 * @param[in] dir   Direction (@ref ALP_GPIO_INPUT / @ref ALP_GPIO_OUTPUT).
 * @param[in] pull  Pull-up / pull-down resistor selection.
 *
 * @note Interaction with an enabled interrupt (@ref alp_gpio_irq_enable)
 *       is backend-specific.  On the Yocto/Linux backend, edge detection
 *       and output are mutually exclusive in the kernel: reconfiguring
 *       to @ref ALP_GPIO_OUTPUT disables the IRQ and drops its callback
 *       (only once the new configuration was applied; on error the IRQ
 *       is left enabled), while reconfiguring to @ref ALP_GPIO_INPUT
 *       keeps the active edge detection and callback.  The Zephyr
 *       backend does not touch the interrupt configuration here, so
 *       portable code that needs a deterministic state should call
 *       @ref alp_gpio_irq_disable before switching a pin to output.
 *
 * @return ALP_OK / ALP_ERR_INVAL / ALP_ERR_NOT_READY /
 *         ALP_ERR_NOSUPPORT.
 */
alp_status_t alp_gpio_configure(alp_gpio_t *pin, alp_gpio_dir_t dir, alp_gpio_pull_t pull);

/**
 * @brief Drive an output pin to @p level.
 *
 * @param[in] pin    Handle from @ref alp_gpio_open.
 * @param[in] level  true = drive high, false = drive low.
 *
 * @return ALP_OK / ALP_ERR_INVAL / ALP_ERR_NOT_READY (NULL or closed
 *         @p pin; also a pin not configured as output, on backends
 *         that report that case this way) / ALP_ERR_IO.
 */
alp_status_t alp_gpio_write(alp_gpio_t *pin, bool level);

/**
 * @brief Read the current level of an input pin.
 *
 * @param[in]  pin    Handle from @ref alp_gpio_open.
 * @param[out] level  Receives the read level.  Must be non-NULL.
 *
 * @return ALP_OK / ALP_ERR_INVAL / ALP_ERR_NOT_READY / ALP_ERR_IO.
 */
alp_status_t alp_gpio_read(alp_gpio_t *pin, bool *level);

/**
 * @brief Register an edge-triggered callback for @p pin.
 *
 * Callback runs in the IRQ context (ISR) on Zephyr; keep work minimal
 * + defer to a thread / workqueue for anything substantive.  On the
 * Yocto backend the callback instead runs on a shared dispatcher
 * thread, OUTSIDE any internal lock (issue #756): it is safe to call
 * @ref alp_gpio_irq_disable or @ref alp_gpio_close on @p pin (a
 * self-disable/self-close) -- or on any OTHER open pin -- from within
 * this callback; neither re-locks anything the callback itself is
 * still holding.
 *
 * @param[in] pin   Handle from @ref alp_gpio_open.
 * @param[in] edge  Edge polarity (RISING / FALLING / BOTH / NONE).
 *                  NONE rejects with INVAL when @p cb is non-NULL.
 * @param[in] cb    Per-edge callback.  NULL with edge != NONE
 *                  rejects with INVAL.
 * @param[in] user  Opaque pointer forwarded to @p cb.
 *
 * @return ALP_OK / ALP_ERR_INVAL / ALP_ERR_NOT_READY /
 *         ALP_ERR_NOSUPPORT.
 */
alp_status_t
alp_gpio_irq_enable(alp_gpio_t *pin, alp_gpio_edge_t edge, alp_gpio_cb_t cb, void *user);

/**
 * @brief Tear down the IRQ registration from @ref alp_gpio_irq_enable.
 *
 * @param[in] pin  Handle from @ref alp_gpio_open.
 *
 * @return ALP_OK / ALP_ERR_INVAL / ALP_ERR_NOT_READY.
 */
alp_status_t alp_gpio_irq_disable(alp_gpio_t *pin);

/**
 * @brief Release the GPIO handle.  Idempotent on NULL.
 *
 * On the Yocto backend, safe to call from @p pin's own
 * @ref alp_gpio_cb_t (a self-close, issue #756) or from a different
 * pin's callback -- see @ref alp_gpio_irq_enable's doc comment.
 *
 * @param[in] pin  Handle from @ref alp_gpio_open, or NULL.
 */
void alp_gpio_close(alp_gpio_t *pin);

/**
 * @brief Query the capabilities of an opened GPIO pin handle.
 *
 * @param pin  Handle from @ref alp_gpio_open, or NULL.
 * @return Pointer valid for the handle's lifetime; NULL if @p pin is NULL.
 */
const alp_capabilities_t *alp_gpio_capabilities(const alp_gpio_t *pin);

/* ------------------------------------------------------------------ */
/* I2C                                                                 */
/* ------------------------------------------------------------------ */

typedef struct alp_i2c alp_i2c_t;

typedef struct {
	uint32_t bus_id;     /**< Studio-resolved bus instance id. */
	uint32_t bitrate_hz; /**< 100k / 400k / 1M typical. */
} alp_i2c_config_t;

/**
 * @brief Default-initialize an @ref alp_i2c_config_t for bus @p id.
 *
 * Fills the identity field from @p id and every other field with its
 * canonical default: @c bitrate_hz = 100 kHz (I2C standard-mode, the
 * universally-safe rate). Override any field after expansion:
 * @code
 * alp_i2c_config_t cfg = ALP_I2C_CONFIG_DEFAULT(ALP_E1M_I2C0);
 * cfg.bitrate_hz = 400000u; // fast-mode
 * alp_i2c_t *bus = alp_i2c_open(&cfg);
 * @endcode
 *
 * @note Expands to a compound literal (a GCC/Clang extension in C++ -- the
 *       SDK's toolchains; standard through C23).  Usable as an initializer
 *       or an expression.  On a compiler that rejects compound literals in
 *       C++ (e.g. MSVC), initialize the config's fields individually.
 */
#define ALP_I2C_CONFIG_DEFAULT(id) ((alp_i2c_config_t){ .bus_id = (id), .bitrate_hz = 100000u })

/**
 * @brief Acquire an I2C bus handle.
 *
 * @param[in] cfg  Bus configuration.  Must be non-NULL.
 *
 * @return Open handle on success; NULL with @ref alp_last_error
 *         set to @ref ALP_ERR_INVAL / @ref ALP_ERR_NOT_READY /
 *         @ref ALP_ERR_NOSUPPORT.
 */
alp_i2c_t *alp_i2c_open(const alp_i2c_config_t *cfg);

/**
 * @brief 7-bit-address blocking write.
 *
 * @param[in] bus   Handle from @ref alp_i2c_open.
 * @param[in] addr  7-bit slave address.
 * @param[in] data  Source bytes.
 * @param[in] len   Byte count, at least 1.
 *
 * An empty transfer (@p len 0) is not a portable address probe.  To look for
 * a device, read one byte with @ref alp_i2c_read.  Every backend under Zephyr
 * refuses an empty transfer: it puts nothing on the bus and returns
 * ALP_ERR_NOSUPPORT.  On Linux and on bare metal the length goes to the
 * driver below, and the result depends on that driver.
 *
 * After ALP_ERR_TIMEOUT:
 *   - The buffer is yours again.
 *   - It is not known how many bytes reached the device.  Repeat only what
 *     is safe to repeat.
 *   - While a line is still held low, the next call can return
 *     ALP_ERR_BUSY or ALP_ERR_IO, or time out again.
 *
 * The limit is a setting of the bus, not of the call.  On the Alif modules
 * under Zephyr it is 500 ms for one message.  A project changes it for all
 * buses with @c CONFIG_I2C_TRANSFER_TIMEOUT_MS, or for one bus with the
 * devicetree property @c zephyr,transfer-timeout-ms.  The time that a call
 * waits for another thread on the same bus comes on top.
 *
 * @return ALP_OK / ALP_ERR_INVAL (@p data NULL with @p len > 0) /
 *         ALP_ERR_NOT_READY (NULL or closed @p bus) /
 *         ALP_ERR_IO (NACK / bus fault) /
 *         ALP_ERR_TIMEOUT (the transfer did not finish in time) /
 *         ALP_ERR_BUSY (the bus is in use; on Linux also: a kernel driver
 *         owns @p addr) / ALP_ERR_NOSUPPORT.
 */
alp_status_t alp_i2c_write(alp_i2c_t *bus, uint8_t addr, const uint8_t *data, size_t len);

/**
 * @brief 7-bit-address blocking read.
 *
 * @param[in]  bus   Handle from @ref alp_i2c_open.
 * @param[in]  addr  7-bit slave address.
 * @param[out] data  Destination buffer.
 * @param[in]  len   Byte count to read, at least 1.
 *
 * An empty transfer (@p len 0) is not a portable address probe; see
 * @ref alp_i2c_write.
 *
 * After ALP_ERR_TIMEOUT the buffer is yours again, but its content is
 * undefined.  It is not known how many bytes the device has sent, so repeat
 * the read only if that is safe for the device (a FIFO or a clear-on-read
 * register may have lost data).  For a line that is still held low, see
 * @ref alp_i2c_write.
 *
 * @return ALP_OK / ALP_ERR_INVAL (@p data NULL with @p len > 0) /
 *         ALP_ERR_NOT_READY (NULL or closed @p bus) /
 *         ALP_ERR_IO (NACK / bus fault) /
 *         ALP_ERR_TIMEOUT (the transfer did not finish in time) /
 *         ALP_ERR_BUSY (the bus is in use; on Linux also: a kernel driver
 *         owns @p addr) / ALP_ERR_NOSUPPORT.
 */
alp_status_t alp_i2c_read(alp_i2c_t *bus, uint8_t addr, uint8_t *data, size_t len);

/**
 * @brief Write-then-read (typical register read pattern).
 *
 * Issues a write phase followed by a repeated START + read phase
 * with no STOP between -- the canonical "read register N" idiom.
 *
 * @param[in]  bus    Handle from @ref alp_i2c_open.
 * @param[in]  addr   7-bit slave address.
 * @param[in]  wdata  Bytes to write (typically register address).
 * @param[in]  wlen   Write length.
 * @param[out] rdata  Receive buffer.
 * @param[in]  rlen   Read length.
 *
 * Portable code uses at least 1 for both lengths.  With one length 0, Zephyr
 * and Linux do only the other half, as a plain read or write.  With both
 * lengths 0 they put nothing on the bus; Zephyr returns ALP_ERR_NOSUPPORT,
 * Linux ALP_OK.  On bare metal both halves always go to the driver below, and
 * the result of an empty one depends on that driver.
 *
 * After ALP_ERR_TIMEOUT both buffers are yours again, but the content of
 * @p rdata is undefined.  It is not known how many of the @p wdata bytes
 * reached the device, so repeat only what is safe to repeat.  For a line
 * that is still held low, see @ref alp_i2c_write.
 *
 * @return ALP_OK / ALP_ERR_INVAL (@p wdata NULL with @p wlen > 0, or
 *         @p rdata NULL with @p rlen > 0) / ALP_ERR_NOT_READY (NULL or
 *         closed @p bus) / ALP_ERR_IO (NACK / bus fault) /
 *         ALP_ERR_TIMEOUT (the transfer did not finish in time) /
 *         ALP_ERR_BUSY (the bus is in use) / ALP_ERR_NOSUPPORT.
 */
alp_status_t alp_i2c_write_read(alp_i2c_t     *bus,
                                uint8_t        addr,
                                const uint8_t *wdata,
                                size_t         wlen,
                                uint8_t       *rdata,
                                size_t         rlen);

/**
 * @brief Release the I2C bus handle.  Idempotent on NULL.
 *
 * @param[in] bus  Handle from @ref alp_i2c_open, or NULL.
 */
void alp_i2c_close(alp_i2c_t *bus);

/**
 * @brief Query the capabilities of an opened I2C bus handle.
 *
 * @param bus  Handle from @ref alp_i2c_open, or NULL.
 * @return Pointer valid for the handle's lifetime; NULL if @p bus is NULL.
 */
const alp_capabilities_t *alp_i2c_capabilities(const alp_i2c_t *bus);

/* ------------------------------------------------------------------ */
/* I2C -- target (slave) mode                                          */
/*                                                                     */
/* Makes this MCU answer on the bus as an addressable device (a       */
/* "register-mapped peripheral" from the external controller's point   */
/* of view).  Byte-granular callbacks mirror the wire protocol, so a  */
/* register-file slave is a ~20-line state machine on top of them.    */
/*                                                                     */
/* Availability: requires controller-driver target support (Zephyr:   */
/* CONFIG_I2C_TARGET + a driver that implements target_register).     */
/* Drivers without it fail open() with ALP_ERR_NOSUPPORT (or          */
/* ALP_ERR_NOT_READY when the bus alias is unset) -- applications     */
/* must degrade cleanly.  native_sim's emulated controller accepts    */
/* the registration but no external controller ever drives it, so     */
/* callbacks never fire there.                                         */
/*                                                                     */
/* ABI status: [ABI-EXPERIMENTAL] -- v0.9 new.                         */
/* ------------------------------------------------------------------ */

/** @brief Opaque handle for an I2C target (slave) registration. */
typedef struct alp_i2c_target alp_i2c_target_t;

/**
 * @brief Per-byte write callback: the external controller clocked one
 *        byte to us.
 *
 * Runs in ISR context -- keep the work minimal (update a state
 * machine, stash into a `volatile` register file) and defer anything
 * substantive to a thread / workqueue.
 *
 * @param[in] byte  The byte received from the controller.
 * @param[in] user  Opaque pointer from @ref alp_i2c_target_config_t.
 */
typedef void (*alp_i2c_target_write_cb_t)(uint8_t byte, void *user);

/**
 * @brief Per-byte read callback: the external controller is clocking a
 *        byte out of us -- supply it.
 *
 * Runs in ISR context.  Called once for the first byte after the
 * address phase and again for every additional byte the controller
 * ACKs.
 *
 * @param[out] byte  Store the byte to drive onto the bus here.
 * @param[in]  user  Opaque pointer from @ref alp_i2c_target_config_t.
 *
 * @return ALP_OK to continue the transfer; any error NAKs / ends it.
 */
typedef alp_status_t (*alp_i2c_target_read_cb_t)(uint8_t *byte, void *user);

/**
 * @brief STOP-condition callback: the controller ended the transaction.
 *
 * Runs in ISR context.  The canonical use is resetting a register-file
 * pointer state machine so the next transaction starts clean.
 *
 * @param[in] user  Opaque pointer from @ref alp_i2c_target_config_t.
 */
typedef void (*alp_i2c_target_stop_cb_t)(void *user);

/** @brief I2C target (slave) registration config: own address + ISR callbacks. */
typedef struct {
	uint32_t                  bus_id;        /**< Studio-resolved bus instance id. */
	uint8_t                   own_addr_7bit; /**< Address this target answers on (0x08..0x77). */
	alp_i2c_target_write_cb_t on_write;      /**< Byte received from the controller.  Required. */
	alp_i2c_target_read_cb_t  on_read;       /**< Byte requested by the controller.  Required. */
	alp_i2c_target_stop_cb_t  on_stop;       /**< STOP condition.  Optional; may be NULL. */
	void                     *user;          /**< Forwarded to every callback. */
} alp_i2c_target_config_t;

/**
 * @brief Default-initialize an @ref alp_i2c_target_config_t for bus @p id.
 *
 * Identity from @p id.  @c own_addr_7bit, @c on_write, and @c on_read
 * are all mandatory -- @ref alp_i2c_target_open rejects a reserved
 * address (0x00-0x07 / 0x78-0x7F) or a NULL callback with
 * @ref ALP_ERR_INVAL -- so they default to 0 / NULL / NULL, a
 * deliberate "you must set this" sentinel: 0x00 falls in the reserved
 * range, so a caller who forgets to set @c own_addr_7bit fails loudly
 * at open() rather than silently claiming an unintended address.
 * @c on_stop and @c user default to NULL (both documented optional).
 * Set @c own_addr_7bit / @c on_write / @c on_read before calling open().
 *
 * @note Expands to a compound literal (a GCC/Clang extension in C++ -- the
 *       SDK's toolchains; standard through C23).  Usable as an initializer
 *       or an expression.  On a compiler that rejects compound literals in
 *       C++ (e.g. MSVC), initialize the config's fields individually.
 */
#define ALP_I2C_TARGET_CONFIG_DEFAULT(id) \
	((alp_i2c_target_config_t){ .bus_id        = (id), \
	                            .own_addr_7bit = 0u, \
	                            .on_write      = NULL, \
	                            .on_read       = NULL, \
	                            .on_stop       = NULL, \
	                            .user          = NULL })

/**
 * @brief Register this MCU as an I2C target (slave) on @p cfg->bus_id.
 *
 * The callbacks start firing as soon as this returns; prime any state
 * they read (register files, counters) BEFORE calling.
 *
 * @param[in] cfg  Target configuration.  Must be non-NULL with
 *                 non-NULL @c on_write / @c on_read and
 *                 @c own_addr_7bit inside 0x08..0x77 (the reserved
 *                 7-bit ranges 0x00-0x07 / 0x78-0x7F are rejected).
 *
 * @return Open handle on success; NULL with @ref alp_last_error set to
 *         @ref ALP_ERR_INVAL (NULL cfg/callbacks, reserved address) /
 *         @ref ALP_ERR_NOT_PRESENT_ON_THIS_SOC (no I2C backend for
 *         this silicon) / @ref ALP_ERR_OUT_OF_RANGE (bus_id beyond
 *         this SoC's documented I2C count) / @ref ALP_ERR_NOT_READY /
 *         @ref ALP_ERR_NOSUPPORT (backend or controller driver has no
 *         target mode) / @ref ALP_ERR_BUSY (driver refused the
 *         registration, e.g. the address slot is already taken) /
 *         @ref ALP_ERR_NOMEM.
 */
alp_i2c_target_t *alp_i2c_target_open(const alp_i2c_target_config_t *cfg);

/**
 * @brief Unregister the target and release the handle.  Idempotent on
 *        NULL.  No callback fires after this returns.
 *
 * @param[in] tgt  Handle from @ref alp_i2c_target_open, or NULL.
 */
void alp_i2c_target_close(alp_i2c_target_t *tgt);

/* ------------------------------------------------------------------ */
/* SPI                                                                 */
/* ------------------------------------------------------------------ */

typedef struct alp_spi alp_spi_t;

typedef enum {
	ALP_SPI_MODE_0 = 0, /**< CPOL=0, CPHA=0 */
	ALP_SPI_MODE_1 = 1, /**< CPOL=0, CPHA=1 */
	ALP_SPI_MODE_2 = 2, /**< CPOL=1, CPHA=0 */
	ALP_SPI_MODE_3 = 3  /**< CPOL=1, CPHA=1 */
} alp_spi_mode_t;

/**
 * @brief @ref alp_spi_config_t.cs_pin_id sentinel: no controller-driven
 *        chip-select (single-device bus, or CS handled externally / in
 *        software by the application).
 */
#define ALP_SPI_NO_CS 0xFFFFFFFFu

typedef struct {
	uint32_t       bus_id;
	uint32_t       freq_hz;
	alp_spi_mode_t mode;
	uint8_t        bits_per_word; /**< Usually 8. */
	uint32_t       cs_pin_id;     /**< Studio-resolved chip-select pin, or
                                   *   @ref ALP_SPI_NO_CS for none. */
} alp_spi_config_t;

/**
 * @brief Default-initialize an @ref alp_spi_config_t for bus @p id.
 *
 * Identity from @p id; canonical defaults: @c freq_hz = 1 MHz,
 * @c mode = @ref ALP_SPI_MODE_0 (CPOL=0/CPHA=0), @c bits_per_word = 8,
 * @c cs_pin_id = @ref ALP_SPI_NO_CS (no controller-driven chip-select).
 * Set @c cs_pin_id / @c mode / @c freq_hz for the target device after
 * expansion.
 *
 * @note Expands to a compound literal (a GCC/Clang extension in C++ -- the
 *       SDK's toolchains; standard through C23).  Usable as an initializer
 *       or an expression.  On a compiler that rejects compound literals in
 *       C++ (e.g. MSVC), initialize the config's fields individually.
 */
#define ALP_SPI_CONFIG_DEFAULT(id) \
	((alp_spi_config_t){ .bus_id        = (id), \
	                     .freq_hz       = 1000000u, \
	                     .mode          = ALP_SPI_MODE_0, \
	                     .bits_per_word = 8u, \
	                     .cs_pin_id     = ALP_SPI_NO_CS })

/**
 * @brief Acquire an SPI bus handle.
 *
 * @param[in] cfg  Bus configuration (bus id + freq + mode + bits-
 *                 per-word + chip-select pin).  Must be non-NULL.
 *
 * @return Open handle on success; NULL with @ref alp_last_error
 *         set to @ref ALP_ERR_INVAL (including a @c cs_pin_id that is
 *         neither @ref ALP_SPI_NO_CS nor a resolvable pin) /
 *         @ref ALP_ERR_NOT_READY / @ref ALP_ERR_NOSUPPORT, or the
 *         mapped driver error (e.g. @ref ALP_ERR_IO) when configuring
 *         the chip-select GPIO fails.
 */
alp_spi_t *alp_spi_open(const alp_spi_config_t *cfg);

/**
 * @brief Full-duplex SPI transfer (simultaneous TX + RX).
 *
 * @param[in]  bus  Handle from @ref alp_spi_open.
 * @param[in]  tx   Bytes to send.  May be NULL for "send 0xFF".
 * @param[out] rx   Receive buffer.  May be NULL to discard MISO.
 * @param[in]  len  Transfer length in bytes.
 *
 * DMA and the data cache: @p tx and @p rx may live in ordinary cacheable
 * memory -- a caller does not have to allocate them out of TCM or a
 * non-cacheable region.  Where a backend moves the data over a DMA master
 * that does not snoop the CPU cache, the driver owns the maintenance: it
 * cleans @p tx before the transfer and invalidates @p rx after it.  (On
 * AEN the PL330 is programmed AxCACHE = 0b0010 -- Normal non-cacheable,
 * non-bufferable -- so it neither snoops nor allocates; see #1830.)
 *
 * The one thing that is the caller's job is granularity.  Cache
 * maintenance operates on whole cache lines, so a partially-covered line
 * is invalidated in full: if @p rx shares a cache line with other live
 * data, a CPU write to that neighbour during the transfer window can be
 * discarded by the post-transfer invalidate.  Give a DMA-sized @p rx
 * buffer its own cache line(s).  This does not apply to @p tx, which is
 * only ever cleaned, never invalidated.
 *
 * @return ALP_OK / ALP_ERR_INVAL (@p len exceeds the per-transfer
 *         ceiling) / ALP_ERR_NOT_READY (NULL or closed @p bus) /
 *         ALP_ERR_IO / ALP_ERR_NOSUPPORT.
 */
alp_status_t alp_spi_transceive(alp_spi_t *bus, const uint8_t *tx, uint8_t *rx, size_t len);

/**
 * @brief Half-duplex SPI write (no MISO read).
 *
 * @param[in] bus  Handle from @ref alp_spi_open.
 * @param[in] tx   Bytes to send.  Must be non-NULL when @p len > 0.
 * @param[in] len  Byte count.
 *
 * @return ALP_OK / ALP_ERR_INVAL (@p tx NULL with @p len > 0) /
 *         ALP_ERR_NOT_READY (NULL or closed @p bus) /
 *         ALP_ERR_IO / ALP_ERR_NOSUPPORT.
 */
alp_status_t alp_spi_write(alp_spi_t *bus, const uint8_t *tx, size_t len);

/**
 * @brief Half-duplex SPI read (no MOSI write).
 *
 * @param[in]  bus  Handle from @ref alp_spi_open.
 * @param[out] rx   Receive buffer.  Must be non-NULL when @p len > 0.
 * @param[in]  len  Byte count.
 *
 * @return ALP_OK / ALP_ERR_INVAL (@p rx NULL with @p len > 0) /
 *         ALP_ERR_NOT_READY (NULL or closed @p bus) /
 *         ALP_ERR_IO / ALP_ERR_NOSUPPORT.
 */
alp_status_t alp_spi_read(alp_spi_t *bus, uint8_t *rx, size_t len);

/**
 * @brief Release the SPI bus handle.  Idempotent on NULL.
 *
 * @param[in] bus  Handle from @ref alp_spi_open, or NULL.
 */
void alp_spi_close(alp_spi_t *bus);

/**
 * @brief Query the capabilities of an opened SPI bus handle.
 *
 * @param bus  Handle from @ref alp_spi_open, or NULL.
 * @return Pointer valid for the handle's lifetime; NULL if @p bus is NULL.
 */
const alp_capabilities_t *alp_spi_capabilities(const alp_spi_t *bus);

/* ------------------------------------------------------------------ */
/* SPI -- target (slave) mode                                          */
/*                                                                     */
/* Makes this MCU the clocked side of the bus: the external           */
/* controller owns SCK + /CS and decides when (and how many) bytes    */
/* move.  Because SPI is full-duplex and the target cannot see a      */
/* command before responding within the SAME transfer, the surface is  */
/* transfer-based: preload a TX response, block until the controller  */
/* clocks a transfer, inspect what arrived, preload the next reply.   */
/*                                                                     */
/* Availability: requires controller-driver slave support (patchy     */
/* across Zephyr SoC drivers; needs CONFIG_SPI_PERIPHERAL).  Backend-level */
/* absence fails open() with ALP_ERR_NOSUPPORT / ALP_ERR_NOT_READY;   */
/* driver-level absence surfaces on the FIRST transceive as           */
/* ALP_ERR_NOSUPPORT (the Zephyr backend cannot probe it at open).    */
/* native_sim: the emulated controller accepts a slave-mode open, but */
/* nothing external ever clocks a transfer -- degrade cleanly (and    */
/* bound your waits) either way.                                      */
/*                                                                     */
/* ABI status: [ABI-EXPERIMENTAL] -- v0.9 new.                         */
/* ------------------------------------------------------------------ */

/** @brief Opaque handle for an SPI bus claimed in target (slave) mode. */
typedef struct alp_spi_target alp_spi_target_t;

/** @brief SPI target (slave) config: bus + clocking must match the controller. */
typedef struct {
	uint32_t       bus_id;        /**< Studio-resolved bus instance id. */
	alp_spi_mode_t mode;          /**< CPOL/CPHA -- must match the external controller. */
	uint8_t        bits_per_word; /**< Usually 8 (0 defaults to 8; max 32) -- must
	                               *   match the external controller. */
} alp_spi_target_config_t;

/**
 * @brief Default-initialize an @ref alp_spi_target_config_t for bus @p id.
 *
 * Identity from @p id; canonical defaults: @c mode = @ref
 * ALP_SPI_MODE_0 (CPOL=0/CPHA=0, matching the controller-mode default),
 * @c bits_per_word = 0 (documented as defaulting to 8). Both @c mode
 * and @c bits_per_word MUST still match whatever the external
 * controller drives.
 *
 * @note Expands to a compound literal (a GCC/Clang extension in C++ -- the
 *       SDK's toolchains; standard through C23).  Usable as an initializer
 *       or an expression.  On a compiler that rejects compound literals in
 *       C++ (e.g. MSVC), initialize the config's fields individually.
 */
#define ALP_SPI_TARGET_CONFIG_DEFAULT(id) \
	((alp_spi_target_config_t){ .bus_id = (id), .mode = ALP_SPI_MODE_0, .bits_per_word = 0u })

/**
 * @brief Claim @p cfg->bus_id in target (slave) mode.
 *
 * The bus's /CS line is driven by the external controller; no
 * @c cs_pin_id is configured on the target side.
 *
 * @param[in] cfg  Target configuration.  Must be non-NULL with
 *                 @c mode in 0..3 and @c bits_per_word 0 (default 8)
 *                 or 1..32.
 *
 * @return Open handle on success; NULL with @ref alp_last_error set to
 *         @ref ALP_ERR_INVAL (NULL cfg, mode > 3, bits_per_word > 32)
 *         / @ref ALP_ERR_NOT_PRESENT_ON_THIS_SOC (no SPI backend for
 *         this silicon) / @ref ALP_ERR_OUT_OF_RANGE (bus_id beyond
 *         this SoC's documented SPI count) / @ref ALP_ERR_NOT_READY /
 *         @ref ALP_ERR_NOSUPPORT (backend has no slave mode -- e.g.
 *         the SW-fallback loopback and the yocto/baremetal stubs; a
 *         controller DRIVER without slave support surfaces NOSUPPORT
 *         on the first transceive instead) / @ref ALP_ERR_NOMEM.
 */
alp_spi_target_t *alp_spi_target_open(const alp_spi_target_config_t *cfg);

/**
 * @brief Stage one target-side transfer and wait (bounded by
 *        @p timeout_ms) for the external controller to clock it.
 *
 * @p tx is driven onto the data-out line while the controller clocks;
 * whatever the controller drives lands in @p rx.  The controller may
 * clock FEWER bytes than @p len -- @p rx_len reports how many actually
 * moved (in bytes, regardless of @c bits_per_word).
 *
 * Timeouts: @c UINT32_MAX blocks until the controller completes the
 * transfer (deasserts /CS) -- call from a thread that may wait
 * indefinitely.  A finite @p timeout_ms bounds the wait; on the
 * Zephyr backend this needs @c CONFIG_SPI_ASYNC (a finite timeout on
 * a sync-only build fails with @ref ALP_ERR_NOSUPPORT rather than
 * silently blocking forever).
 *
 * After @ref ALP_ERR_TIMEOUT the transfer is STILL armed in the
 * controller driver (SPI slave hardware has no portable cancel): the
 * handle answers @ref ALP_ERR_BUSY -- and @ref alp_spi_target_close
 * refuses teardown -- until the external controller clocks the
 * pending transfer.  Keep @p tx / @p rx valid until a subsequent call
 * on this handle stops returning @ref ALP_ERR_BUSY.
 *
 * One transfer at a time: a second thread calling while a transceive
 * is in flight gets @ref ALP_ERR_BUSY.
 *
 * @param[in]  bus         Handle from @ref alp_spi_target_open.
 * @param[in]  tx          Bytes to present on data-out.  May be NULL
 *                         to drive the idle pattern.
 * @param[out] rx          Receive buffer.  May be NULL to discard
 *                         input.
 * @param[in]  len         Buffer length in bytes (both directions).
 *                         Must be > 0: unlike controller-mode
 *                         @ref alp_spi_transceive (where len == 0 is a
 *                         no-op @ref ALP_OK), a target cannot stage a
 *                         zero-length transfer -- @ref ALP_ERR_INVAL.
 * @param[out] rx_len      Bytes actually clocked by the controller.
 *                         May be NULL when the caller doesn't care.
 * @param[in]  timeout_ms  Max wait for the controller to clock the
 *                         transfer; @c UINT32_MAX to wait forever.
 *
 * @return ALP_OK / ALP_ERR_INVAL / ALP_ERR_NOT_READY / ALP_ERR_BUSY /
 *         ALP_ERR_TIMEOUT / ALP_ERR_IO / ALP_ERR_NOSUPPORT.
 */
alp_status_t alp_spi_target_transceive(alp_spi_target_t *bus,
                                       const uint8_t    *tx,
                                       uint8_t          *rx,
                                       size_t            len,
                                       size_t           *rx_len,
                                       uint32_t          timeout_ms);

/**
 * @brief Release the target handle.  Idempotent on NULL and on an
 *        already-closed handle.
 *
 * Refuses with @ref ALP_ERR_BUSY -- and frees NOTHING -- while another
 * thread is blocked in @ref alp_spi_target_transceive on this handle,
 * or while a timed-out transfer is still armed in the controller
 * driver.  Retry after the in-flight transfer completes (or use a
 * finite transceive timeout so the blocked thread returns first).
 *
 * @param[in] tgt  Handle from @ref alp_spi_target_open, or NULL.
 *
 * @return @ref ALP_OK on release (or NULL/already-closed no-op);
 *         @ref ALP_ERR_BUSY when a transfer is in flight.
 */
alp_status_t alp_spi_target_close(alp_spi_target_t *tgt);

/* ------------------------------------------------------------------ */
/* UART                                                                */
/* ------------------------------------------------------------------ */

typedef struct alp_uart alp_uart_t;

typedef enum {
	ALP_UART_PARITY_NONE = 0,
	ALP_UART_PARITY_EVEN = 1,
	ALP_UART_PARITY_ODD  = 2
} alp_uart_parity_t;

/**
 * @brief Hardware/software line flow control for @ref alp_uart_config_t.
 *
 * On a real UART port, a backend that cannot honour a non-@ref
 * ALP_UART_FLOW_NONE value returns @ref ALP_ERR_NOSUPPORT from @ref
 * alp_uart_open instead of silently accepting the request and dropping
 * it (issue #1639).  This is a guarantee about the backend's own
 * configuration layer: where the driver exposes a way to read its
 * applied setting back (Zephyr's @c uart_config_get, Linux @c
 * tcgetattr), a request that was accepted but not actually applied is
 * caught and turned into @ref ALP_ERR_NOSUPPORT; where it does not (no
 * @c config_get, or the CMSIS-Driver @c Control call itself refusing
 * the mode), @ref ALP_OK trusts the driver's own success return with
 * nothing further to check locally.  It does NOT cover the pads: @ref
 * alp_uart_open can return @ref ALP_OK for @ref ALP_UART_FLOW_RTS_CTS
 * although no pad carries RTS and CTS, and then flow control does not
 * work on the line.  On E1M-AEN modules the generated board files route
 * the two pads when the UART entry in @c board.yaml names them (@c
 * rts_pad / @c cts_pad, see docs/board-config-emit.md); on every other
 * module, and with a hand-written overlay, routing them is up to the
 * board's devicetree.  This governs backends that drive an
 * actual line (Zephyr driver, Yocto tty, vendor CMSIS); it does not
 * extend to the test doubles under @c CONFIG_ALP_SDK_TESTING_UART or
 * @c CONFIG_ALP_SDK_UART_SW_FALLBACK, which are not real ports and
 * document their own always-succeeds contract.
 */
typedef enum {
	ALP_UART_FLOW_NONE     = 0, /**< No flow control (default). */
	ALP_UART_FLOW_RTS_CTS  = 1, /**< 4-wire hardware flow control. */
	ALP_UART_FLOW_XON_XOFF = 2  /**< In-band software framing; many drivers reject. */
} alp_uart_flow_t;

typedef struct {
	/**
	 * Port selector.  On Yocto/Linux it picks a tty family by range:
	 * 0..99 -> `/dev/ttyS<n>`, 100..199 -> `/dev/ttyAMA<n - 100>`,
	 * 200..299 -> `/dev/ttyUSB<n - 200>`, 300..399 -> `/dev/ttySC<n - 300>`
	 * (Renesas SCIF, e.g. RZ/V2N); anything >= 400 fails with
	 * @ref ALP_ERR_INVAL.  On Zephyr it is the backend's UART index.
	 */
	uint32_t          port_id;
	uint32_t          baudrate;
	uint8_t           data_bits; /**< Usually 8. */
	uint8_t           stop_bits; /**< 1 or 2. */
	alp_uart_parity_t parity;
	alp_uart_flow_t   flow_control; /**< Default @ref ALP_UART_FLOW_NONE. */
} alp_uart_config_t;

/**
 * @brief Default-initialize an @ref alp_uart_config_t for port @p id.
 *
 * Identity from @p id; canonical defaults = 115200 8N1, no flow control:
 * @c baudrate = 115200, @c data_bits = 8, @c stop_bits = 1,
 * @c parity = @ref ALP_UART_PARITY_NONE,
 * @c flow_control = @ref ALP_UART_FLOW_NONE.
 *
 * @note Expands to a compound literal (a GCC/Clang extension in C++ -- the
 *       SDK's toolchains; standard through C23).  Usable as an initializer
 *       or an expression.  On a compiler that rejects compound literals in
 *       C++ (e.g. MSVC), initialize the config's fields individually.
 */
#define ALP_UART_CONFIG_DEFAULT(id) \
	((alp_uart_config_t){ .port_id      = (id), \
	                      .baudrate     = 115200u, \
	                      .data_bits    = 8u, \
	                      .stop_bits    = 1u, \
	                      .parity       = ALP_UART_PARITY_NONE, \
	                      .flow_control = ALP_UART_FLOW_NONE })

/**
 * @brief Acquire a UART port handle.
 *
 * @param[in] cfg  Port configuration.  Must be non-NULL.  A non-@ref
 *                 ALP_UART_FLOW_NONE @c flow_control the backend
 *                 cannot honour fails the whole open with @ref
 *                 ALP_ERR_NOSUPPORT rather than silently dropping it
 *                 and configuring the line with no flow control.
 *
 * @return Open handle on success; NULL with @ref alp_last_error
 *         set to @ref ALP_ERR_INVAL / @ref ALP_ERR_NOT_READY /
 *         @ref ALP_ERR_NOSUPPORT / @ref ALP_ERR_BUSY (Alif UARTs: the
 *         UART was still sending or receiving, so the new settings were
 *         not taken; try again).
 *
 * @note On the Alif UARTs, opening a port also empties its transmitter:
 *       bytes accepted through an earlier or another handle but not yet
 *       sent (up to 32) are lost.
 */
alp_uart_t *alp_uart_open(const alp_uart_config_t *cfg);

/**
 * @brief UART class-scoped capability bits.
 *
 * Carried in `alp_capabilities_t.class_flags`, see @ref
 * alp_uart_capabilities.  Only meaningful once `ALP_INSTANCE_CAP_REPORTED`
 * is set in `flags` (<alp/cap_instance.h>).
 *
 * @par ABI status: [ABI-EXPERIMENTAL] -- v0.19 new.
 */
#define ALP_UART_CAP_WRITE_TIMEOUT (1u << 0) /**< @ref alp_uart_write_timeout works on this port. */

/**
 * @brief Blocking UART write.
 *
 * @warning There is no time limit.  With flow control on, this call never
 *          returns while the other side does not let us send, and on the
 *          Alif UARTs it keeps interrupts locked while it waits.  Use @ref
 *          alp_uart_write_timeout where the port supports it.
 *
 * @param[in] port  Handle from @ref alp_uart_open.
 * @param[in] data  Source bytes.
 * @param[in] len   Byte count.
 *
 * @return ALP_OK / ALP_ERR_INVAL (@p data NULL with @p len > 0) /
 *         ALP_ERR_NOT_READY (NULL or closed @p port) /
 *         ALP_ERR_IO / ALP_ERR_NOSUPPORT.
 */
alp_status_t alp_uart_write(alp_uart_t *port, const uint8_t *data, size_t len);

/**
 * @brief UART write that stops at a deadline.
 *
 * Sleeps while the transmitter is full, so other threads run and interrupts
 * stay on.  Supported on the Alif UARTs under Zephyr; check
 * @ref ALP_UART_CAP_WRITE_TIMEOUT in @ref alp_uart_capabilities.
 *
 * After @ref ALP_ERR_TIMEOUT these rules hold:
 *  - Exactly the first @p *written bytes were accepted, in order.  They are
 *    sent as soon as the line allows it, unless the port is opened again
 *    first: @ref alp_uart_open empties the transmitter, and up to 32
 *    accepted bytes are lost.  Do not send them again; continue at
 *    @c data @c + @c *written.
 *  - @p data is no longer used, and the port stays usable for the next
 *    timed write.
 *  - Do not call @ref alp_uart_write while the line is still stuck: it hangs.
 *
 * A plain @ref alp_uart_write, or a @c printk to the same UART, right after
 * this call first waits until the accepted bytes are sent: up to 32
 * characters (2.8 ms at 115200 baud) with interrupts locked, also when the
 * line is healthy and this call returned @ref ALP_OK.
 *
 * These rules hold for the UART only.  Do not expect them from a time limit
 * on another bus.
 *
 * Throughput: the transmitter is refilled once per system tick, with at most
 * one FIFO (32 bytes on the Alif UARTs).  If the line sends that in less time
 * than the thread sleeps, the rate stays below the line rate.  This happens at
 * high baud rates with a slow tick (@c CONFIG_SYS_CLOCK_TICKS_PER_SEC).
 *
 * Only one timed write runs per handle.  Bytes of a plain @ref alp_uart_write
 * from another thread, or of any write from another handle on the same port,
 * can end up between the bytes of this call.
 *
 * @par ABI status: [ABI-EXPERIMENTAL] -- v0.19 new.
 *
 * @param[in]  port        Handle from @ref alp_uart_open.
 * @param[in]  data        Source bytes.
 * @param[in]  len         Byte count.
 * @param[out] written     Bytes accepted; valid on every return.  May be NULL.
 * @param[in]  timeout_ms  Limit for the whole call.  0 = hand over what fits
 *                         now and never wait; @c UINT32_MAX = wait for ever.
 *                         The call never gives up early; it can end a few
 *                         system ticks late.
 *
 * @return ALP_OK (all bytes accepted; the last ones may not be on the wire
 *         yet.  Also for @p len 0 on a port without the capability, so an
 *         empty write is no test for support) /
 *         ALP_ERR_TIMEOUT (deadline passed, @p *written < @p len) /
 *         ALP_ERR_NOT_READY (NULL or closed @p port, or closed during the
 *         wait) /
 *         ALP_ERR_BUSY (another timed write runs on this handle; 0 bytes) /
 *         ALP_ERR_NOSUPPORT (this backend or port cannot stop at a deadline;
 *         0 bytes) /
 *         ALP_ERR_INVAL (@p data NULL with @p len > 0, or called from an
 *         interrupt).
 */
alp_status_t alp_uart_write_timeout(alp_uart_t    *port,
                                    const uint8_t *data,
                                    size_t         len,
                                    size_t        *written,
                                    uint32_t       timeout_ms);

/**
 * @brief Blocking UART read with millisecond timeout.
 *
 * Returns @ref ALP_OK ONLY when all @p len bytes were received.
 * @p timeout_ms bounds the ENTIRE call, not just the gap between two
 * already-arrived bytes: if the deadline is reached before @p len bytes
 * arrived -- with zero bytes or with only some -- the call returns
 * @ref ALP_ERR_TIMEOUT.  On ANY non-OK return the contents of @p data
 * are unspecified and the bytes received so far are consumed (they are
 * not redelivered).  For partial or streaming reads that need a count,
 * on Zephyr attach an RX ring with @ref alp_uart_rx_ringbuf_attach and
 * use @ref alp_uart_rx_ringbuf_pop; on backends without the ring (Yocto,
 * baremetal) call this with @p len == 1 in a loop.  @c timeout_ms == 0
 * is a single non-blocking poll: it returns @ref ALP_OK only if @p len
 * bytes are already available, otherwise @ref ALP_ERR_TIMEOUT.
 *
 * Data loss is never silent.  Without a ring buffer attached the read
 * polls the controller FIFO, so a burst longer than the FIFO that
 * arrives faster than the caller polls (high baud, a long
 * timeout-free gap between calls) overruns it; the call then returns
 * @ref ALP_ERR_IO instead of @ref ALP_OK with a corrupted frame (UART
 * overrun, framing or parity error reported by the driver).  On
 * ns16550-class UARTs (the Alif UARTs) TX polling reads the
 * line-status register, which clears the overrun flag; @ref alp_uart_write
 * therefore checks for a line error before each byte and the next
 * read or ring pop reports it as @ref ALP_ERR_IO, but an overrun that
 * lands inside the single LSR read of one TX byte can still be missed.
 * For full-duplex use, or bursts longer than the hardware FIFO, attach
 * an RX ring buffer with @ref alp_uart_rx_ringbuf_attach (Zephyr:
 * CONFIG_ALP_SDK_UART_RX_RINGBUF=y): while one is attached this call
 * takes bytes from the ring, woken by the RX interrupt rather than
 * polling, and returns @ref ALP_ERR_IO if bytes were lost (ring
 * overflow or a hardware FIFO overrun seen by the RX interrupt) since
 * the last read/pop.  Loss already recorded when the call starts is
 * reported before any byte is consumed.
 *
 * On @ref ALP_ERR_IO bytes may already have been consumed from the ring
 * or FIFO -- treat the stream as having a gap and resynchronise.
 *
 * Concurrency: with a ring attached, this call and
 * @ref alp_uart_rx_ringbuf_pop are the SAME single consumer of the ring;
 * call them from one thread, or serialise them in the caller.  If the
 * ring is detached while this call waits, it returns promptly with
 * @ref ALP_ERR_NOT_READY (any bytes already received are consumed).
 *
 * @param[in]  port        Handle from @ref alp_uart_open.
 * @param[out] data        Destination buffer.
 * @param[in]  len         Byte count to read.
 * @param[in]  timeout_ms  Max wait for the whole call; 0 = poll once,
 *                         don't block.
 *
 * @return ALP_OK / ALP_ERR_INVAL (@p data NULL with @p len > 0) /
 *         ALP_ERR_NOT_READY (NULL or closed @p port, or the ring buffer
 *         was detached during the wait) /
 *         ALP_ERR_TIMEOUT (fewer than @p len bytes by the deadline) /
 *         ALP_ERR_IO (line error or RX overrun: bytes were lost) /
 *         ALP_ERR_NOSUPPORT.
 */
alp_status_t alp_uart_read(alp_uart_t *port, uint8_t *data, size_t len, uint32_t timeout_ms);

/**
 * @brief Release the UART port handle.  Idempotent on NULL.
 *
 * If a ring buffer is attached via @ref alp_uart_rx_ringbuf_attach, it
 * is detached (RX IRQs disabled, pool slot released) before the port
 * handle itself is released -- callers do not need to detach manually
 * before closing.
 *
 * Waits for calls that are still running on the handle.  A waiting @ref
 * alp_uart_write_timeout is ended early with @ref ALP_ERR_NOT_READY; a read
 * runs to its own time limit and a plain @ref alp_uart_write to its end.
 *
 * Does not wait until accepted bytes are sent.  On the Alif UARTs they still
 * go out after this call, but opening the port again loses those that are
 * left (up to 32).
 *
 * @param[in] port  Handle from @ref alp_uart_open, or NULL.
 */
void alp_uart_close(alp_uart_t *port);

/**
 * @brief Query the capabilities of an opened UART port handle.
 *
 * @param port  Handle from @ref alp_uart_open, or NULL.
 * @return Pointer valid for the handle's lifetime; NULL if @p port is NULL.
 */
const alp_capabilities_t *alp_uart_capabilities(const alp_uart_t *port);

/* ------------------------------------------------------------------ */
/* UART -- byte-granular RX ring buffer (optional)                     */
/*                                                                     */
/* Opt-in helper layered on top of an open alp_uart_t.  Once attached, */
/* the SDK's interrupt-driven RX path drains the controller FIFO into  */
/* a caller-supplied backing store on every byte; the consumer thread  */
/* pops bytes via alp_uart_rx_ringbuf_pop without polling the device.  */
/*                                                                     */
/* Availability:                                                       */
/*   - Zephyr: requires CONFIG_ALP_SDK_UART_RX_RINGBUF=y plus           */
/*     CONFIG_UART_INTERRUPT_DRIVEN=y.  Other backends return           */
/*     NULL / ALP_ERR_NOSUPPORT today (Yocto-side termios already      */
/*     buffers in-kernel; baremetal lands once UART IRQ wiring does).  */
/*                                                                     */
/* Concurrency: alp_uart_rx_ringbuf_pop / _count run from the          */
/* consumer thread only, and alp_uart_read() on the parent port is     */
/* the same consumer while a ring is attached (one thread, or          */
/* caller-serialised); the producer side (UART IRQ) runs inside the    */
/* SDK and uses LwRB's single-producer-single-consumer guarantees.     */
/* ------------------------------------------------------------------ */

typedef struct alp_uart_rx_ringbuf alp_uart_rx_ringbuf_t;

/**
 * @brief Attach a byte-granular RX ring buffer to an open UART port.
 *
 * Exclusive ownership: at most one ring buffer may be attached to a
 * port at a time (the underlying driver exposes a single IRQ callback
 * slot per UART device).  Attaching a second buffer while the first
 * is still attached is refused with @ref ALP_ERR_BUSY -- detach the
 * first (or close the port) before attaching a replacement.
 *
 * Lifetime: @ref alp_uart_close() on the parent port automatically
 * detaches an attached ring buffer (disabling RX IRQs and releasing
 * the pool slot) before the port handle is released, so the buffer
 * can never outlive its parent.  Calling @ref alp_uart_rx_ringbuf_detach
 * explicitly first (e.g. to attach a replacement without closing the
 * port) is also fine -- detach is idempotent.
 *
 * @param port           UART handle from alp_uart_open().
 * @param backing        Caller-owned buffer; must outlive the returned
 *                       handle.  Should be >= 64 bytes to absorb the
 *                       worst-case FIFO drain latency.
 * @param backing_size   Capacity in bytes (one byte is reserved for
 *                       empty / full disambiguation, so usable
 *                       capacity is @p backing_size - 1).
 *
 * @return Handle on success; NULL with alp_last_error() set on failure.
 *         Returns NULL + ALP_ERR_NOSUPPORT on builds without
 *         CONFIG_ALP_SDK_UART_RX_RINGBUF; NULL + ALP_ERR_BUSY when a
 *         ring buffer is already attached to @p port.
 */
alp_uart_rx_ringbuf_t *
alp_uart_rx_ringbuf_attach(alp_uart_t *port, uint8_t *backing, size_t backing_size);

/**
 * @brief Pop up to @p max_len bytes out of the ring.
 *
 * Non-blocking.  Writes the number of bytes actually copied into
 * @p got (may be zero if the ring is empty).  If the RX interrupt had to
 * drop bytes because the ring was full since the last report, the
 * buffered bytes are still copied but the call returns
 * @ref ALP_ERR_IO once, so the loss is never silent.
 *
 * @param rb         Handle from alp_uart_rx_ringbuf_attach.
 * @param out        Caller-supplied destination buffer.
 * @param max_len    Maximum bytes to copy.
 * @param got        [out] Bytes actually copied; may be NULL.
 *
 * @return ALP_OK on success.  ALP_ERR_NOT_READY if @p rb is NULL or
 *         detached.  ALP_ERR_INVAL if @p out is NULL with @p max_len > 0.
 *         ALP_ERR_IO if the ring overflowed (bytes lost) since the last
 *         pop/read.
 */
alp_status_t
alp_uart_rx_ringbuf_pop(alp_uart_rx_ringbuf_t *rb, uint8_t *out, size_t max_len, size_t *got);

/**
 * @brief Number of bytes currently buffered.
 *
 * Safe to call from the consumer thread.  Returns zero on a NULL or
 * detached handle.
 *
 * @param rb   Handle from alp_uart_rx_ringbuf_attach.
 * @return Buffered byte count (range 0 .. backing_size - 1).
 */
size_t alp_uart_rx_ringbuf_count(const alp_uart_rx_ringbuf_t *rb);

/**
 * @brief Detach the ring buffer and release the handle.
 *
 * Disables the IRQ-driven RX path on the underlying port and returns
 * the slot to the pool.  Idempotent on NULL, and idempotent on a
 * repeat call (a second detach is a no-op).  Blocks until any
 * in-flight alp_uart_rx_ringbuf_pop() / _count() on the same handle
 * returns before tearing it down.  The caller's backing store may be
 * reused or freed once this returns.
 *
 * @param rb   Handle from alp_uart_rx_ringbuf_attach.
 */
void alp_uart_rx_ringbuf_detach(alp_uart_rx_ringbuf_t *rb);

#ifdef __cplusplus
} /* extern "C" */
#endif

#endif /* ALP_PERIPHERAL_H */
