/*
 * Copyright (C) 2025 Alif Semiconductor.
 * Copyright (c) 2026 Alp Lab AB
 *
 * SPDX-License-Identifier: Apache-2.0
 *
 * ====== ADR 0017 Tier-2 (vendored fork-driver copy, INTERIM) ======
 * The Alif Ensemble ADC (12-bit x3 + 24-bit x1) is driven by a vendored copy of
 * the Apache-2.0 zephyr_alif fork driver (drivers/adc/adc_alif.c, compatible
 * "alif,adc").  hal_alif ships no ADC class driver -- only the analog_ctrl VREF
 * helper library (drivers/analog, pulled in via CONFIG_USE_ALIF_HAL_ANALOG) --
 * so this is a genuine fork-driver copy carried in-tree so it survives a
 * `west update`.  Retire onto the opt-in sdk-alif fork compatible once the adc
 * nodes are repointed AND bench-verified.  See
 * docs/adr/0017-alp-sdk-over-the-vendor-sdk.md.
 * ==================================================================
 *
 * Vendored from the fork.  The functional changes are listed under "alp-sdk
 * divergence" below; one more edit is mechanical:
 *   - struct adc_data -> struct adc_alif_data.  Upstream Zephyr v4.4 added a
 *     public `struct adc_data` to <zephyr/drivers/adc.h> (the ADC RTIO/decoder
 *     data type), which the older fork driver's private device-data struct
 *     collides with ("redefinition of struct adc_data").  Renaming the driver's
 *     private struct resolves the fork-vs-upstream drift without touching logic.
 * (The driver's own `struct adc_config` does NOT collide -- upstream has none.)
 *
 * The driver's VREF path calls the
 * hal_alif analog_ctrl helpers (enable_adc_ref_voltage / enable_analog_periph*)
 * from "analog_ctrl.h", reached via the hal_alif drivers/analog include dir that
 * CONFIG_USE_ALIF_HAL_ANALOG puts on the build (ADC_ALIF selects it).  The
 * register block layout, IRQ scheme, and clock/VREF sequencing are the fork's.
 * vendor-ext, BENCH-UNVERIFIED (compiles + links on the E8 he target; the
 * single-shot conversion / VREF / clock programming are bench follow-ups).
 *
 * ------------------------- alp-sdk divergence -------------------------
 * adc_start_read() (issue #1120) unconditionally dereferenced
 * `sequence->options->user_data`, even though Zephyr's adc_sequence contract
 * makes `options` optional (NULL for an ordinary one-shot read). The
 * comparator-IRQ handlers (adc_cmpa_irq_handler/adc_cmpb_irq_handler) shared
 * the same unguarded dereference of the resulting data->comparator, reachable
 * whenever DT `interrupt_en` has a comparator bit set regardless of whether
 * the triggering read supplied options. All three sites now guard on
 * data->comparator being non-NULL via adc_alif_sequence_comparator()
 * (adc_alif_comparator.h).
 *
 * A read ends with -ETIMEDOUT when a sampling round does not finish in time
 * (issue #3247): adc_alif_wait(), adc_alif_abort(), adc_alif_settle() and the
 * `active` flag.  The fork waits for ever, and with it every later reader.
 *
 * adc_start_read() selects the start input for each read (issue #3247).  The
 * fork sets it in adc_channel_setup() only, so with two inputs of one ADC set
 * up, reads of the first one failed.  A read of an input that the ADC does not
 * have is refused, and so is one of several inputs on a SINGLE_CHANNEL_SCAN
 * node.
 *
 * Each read programs the differential or single-ended mode of its own inputs,
 * and a sequence that mixes them is refused (issue #3247).  In the fork the
 * mode bit was only ever set, never cleared.
 *
 * adc_alif_channel_setup() takes the context lock, and adc_shared_lock guards
 * the registers that all ADC blocks share (issue #3247).  The fork has neither.
 *
 * Reapply these divergences if the file is ever re-synced from the fork.
 * -------------------------------------------------------------------------
 */

#include <zephyr/device.h>
#include <zephyr/devicetree.h>
#include <zephyr/drivers/adc.h>
#include <zephyr/logging/log.h>
#include "adc_alif_comparator.h"
LOG_MODULE_REGISTER(ADC);

#include <stddef.h>
#include <stdint.h>
#include <zephyr/kernel.h>
#include <zephyr/sys/byteorder.h>
#include <zephyr/sys/util.h>
#include <zephyr/sys/device_mmio.h>
#include <zephyr/irq.h>
#include <zephyr/drivers/pinctrl.h>
#include <soc_common.h>
#include "analog_ctrl.h"

#define DT_DRV_COMPAT alif_adc

#define ADC_CONTEXT_USES_KERNEL_TIMER
#define ADC_CONTEXT_ENABLE_ON_COMPLETE
#include "adc_context.h"

struct adc_config {
	DEVICE_MMIO_NAMED_ROM(comp_reg);
	DEVICE_MMIO_NAMED_ROM(analog_reg);
	DEVICE_MMIO_NAMED_ROM(adc_reg);
	DEVICE_MMIO_NAMED_ROM(aon_regs);
#if CONFIG_ANALOG_ALIASING
	DEVICE_MMIO_NAMED_ROM(adc_vref);
#endif
	void (*irq_config_func)(const struct device *dev);
	const struct pinctrl_dev_config *pcfg;
	uint32_t sample_width;
	uint32_t clock_div;
	uint32_t shift_n_bits;
	uint32_t avg_sample_num;
	uint32_t drv_inst;
	uint32_t pga_gain;
	uint32_t comparator_threshold_a;
	uint32_t comparator_threshold_b;
	uint8_t shift_direction;
	uint8_t comparator_bias;
	uint8_t pga_enable;
	uint8_t scan_mode;
	uint8_t conv_mode;
	uint8_t comparator_threshold_comparison;
	uint8_t adc24_output_rate;
	uint8_t adc24_bias;
};

/* The analog control and PMU registers belong to all ADC blocks together, so
 * the lock of one block is not enough for them. */
static struct k_spinlock adc_shared_lock;

struct adc_alif_data {
	DEVICE_MMIO_NAMED_RAM(comp_reg);
	DEVICE_MMIO_NAMED_RAM(analog_reg);
	DEVICE_MMIO_NAMED_RAM(adc_reg);
	DEVICE_MMIO_NAMED_RAM(aon_regs);
#if CONFIG_ANALOG_ALIASING
	DEVICE_MMIO_NAMED_RAM(adc_vref);
#endif
	const struct device *dev;
	struct adc_context ctx;
	volatile uint32_t curr_cnt;
	uint32_t *buffer;
	uint32_t buffer_size;
	uint32_t *repeat_buffer;
	uint32_t samples_count;
	uint32_t channels;
	uint32_t channels_count;
	uint32_t differential; /* inputs set up as differential, one bit each */
	uint8_t  interrupts;
	uint8_t *comparator;
	/* A round is running: only then may an ISR touch the buffer.  Changes in
	 * thread context need interrupts locked. */
	volatile bool active;
	bool          settle;       /* the last read was aborted */
	int64_t       round_start;  /* uptime ticks */
	int64_t       settle_until; /* uptime ticks */
};

enum ADC_INSTANCE {
	ADC_INSTANCE_ADC24_0,
	ADC_INSTANCE_ADC12_0,
	ADC_INSTANCE_ADC12_1,
	ADC_INSTANCE_ADC12_2,
};

#define DEV_DATA(dev) ((struct adc_alif_data *)((dev)->data))
#define DEV_CFG(dev)  ((struct adc_config *)((dev)->config))

/* ADC register offsets */
#define ADC_START_SRC      (0x00)
#define ADC_COMP_THRESH_A  (0x04)
#define ADC_COMP_THRESH_B  (0x08)
#define ADC_CLK_DIVISOR    (0x0C)
#define ADC_INTERRUPT      (0x10)
#define ADC_INTERRUPT_MASK (0x14)
#define ADC_SAMPLE_WIDTH   (0x18)
#define ADC_AVG_NUM        (0x20)
#define ADC_SHIFT_CONTROL  (0x24)
#define ADC_CONTROL        (0x30)
#define ADC_SEQUENCER_CTRL (0x34)
#define ADC_REG1           (0x38)
#define ADC_SEL            (0x3C)
#define ADC_PERIPH         (0x40)
#define ADC_SAMPLE_REG_0   (0x50)

/****ADC Register macros****/
#define ADC_START_CONTINUOUS_CONV          (1U << 6)
#define ADC_START_ENABLE                   (1U << 7)
#define ADC_START_SINGLE_SHOT_CONV         (1U << 0)

/****ADC Differential macros****/
#define ADC_DIFFERENTIAL_ENABLE      (0X01)
#define ADC_MAX_DIFFERENTIAL_CHANNEL (0X03)

/****ADC Differential mask macros****/
#define ADC120_DIFFERENTIAL_ENABLE (1UL << 1)
#define ADC121_DIFFERENTIAL_ENABLE (1UL << 7)
#define ADC122_DIFFERENTIAL_ENABLE (1UL << 13)
#define ADC_DIFFERENTIAL_ENABLE_MSK                                                                \
	(ADC120_DIFFERENTIAL_ENABLE | ADC121_DIFFERENTIAL_ENABLE | ADC122_DIFFERENTIAL_ENABLE)

/* Sample width */
#define ADC12_SAMPLE_WIDTH_Msk (0XFFFF)

/* ADC external trigger mask macro */
#define ADC_EXTERNAL_TRIGGER_MAX_VAL (0x3F)

/********Interrupt mask macro*******/
#define ADC_INTR_CMPA_POS            (2)
#define ADC_INTR_CMPA_MSK            (1 << ADC_INTR_CMPA_POS)
#define ADC_INTR_CMPB_POS            (3)
#define ADC_INTR_CMPB_MSK            (1 << ADC_INTR_CMPB_POS)
#define ADC_THRSHLD_CMP_MASK_BIT_POS (16)
#define ADC_THRSHLD_CMP_MASK_BIT     (0x03 << ADC_THRSHLD_CMP_MASK_BIT_POS)

/****Interrupt clear macros****/
#define ADC_INTR_DONE0_CLEAR (0x01)
#define ADC_INTR_DONE1_CLEAR (0x02)
#define ADC_INTR_COMPA_CLEAR (0x04)
#define ADC_INTR_COMPB_CLEAR (0x08)
#define ADC_INTR_ALL         (0x0F)

/*
 * Time limit of one sampling round.  Without it a missing DONE interrupt holds
 * the reader and the context lock for ever (#3247).
 *
 * ADC12: a conversion takes avg_sample_num * clock_div clocks if each sample
 * needs one ADC_CLK (examples/aen/aen-adc-regcheck).  The estimate below adds
 * the sample width and 16 clocks to every sample, so it is on the slow side
 * already; the factor covers a slower PERIPH_CLK (~156 MHz measured, #1823).
 * ADC24: avg_sample_num samples at the output rate, 256 ms with the devicetree
 * defaults.  Calculated, not measured.
 */
#define ADC12_PERIPH_CLK_MHZ (150U)
#define ADC12_EXTRA_CLOCKS   (16U)
#define ADC12_LIMIT_FACTOR   (8U)
#define ADC24_LIMIT_FACTOR   (2U)
#define ADC_LIMIT_FLOOR_US   (10000U)

/****Comparator Macros****/
#define ADC_CMP_THRHLD_ABOVE_A     (0)
#define ADC_CMP_THRHLD_BELOW_A     (1)
#define ADC_CMP_THRHLD_BETWEEN_A_B (2)

#define ADC_CMP_THRHLD_ABOVE_B     (0)
#define ADC_CMP_THRHLD_BELOW_B     (1)
#define ADC_CMP_THRHLD_OUTSIDE_A_B (2)

/****channels Macros****/
#define ADC_LAST_AVAILABLE_CHANNEL (8)

/****Shift bit macro****/
#define ADC_SHIFT_BIT          (16)
#define ADC_SEQUENCER_INIT_Pos (12)
/* ADC_SEQUENCER_CTRL bit 16 MODE, HWRM 19.1.5.3.11: "0x0: Sequencer loops over
 * all 9 analog inputs, while skipping masked inputs ... 0x1: Sequencer is fixed
 * at SEQUENCER_INIT field value."  Bits 8-0 are MASKED, so writing the mode
 * selector at bit 0 masked analog input 0 instead (#1822). */
#define ADC_SEQUENCER_MODE_Pos (16)
#define ADC_SEQUENCER_MODE_Msk (1U << ADC_SEQUENCER_MODE_Pos)
/* Analog inputs the sequencer walks: nine for ADC12, the lower four for ADC24
 * (HWRM 19.1.5.3.11, MODE and MASKED descriptions). */
#define ADC12_SEQ_INPUTS (9U)
#define ADC24_SEQ_INPUTS (4U)

/****Sequencer Macros****/
#define ADC_SEQUENCER_MSK_BIT (0x01)
#define ADC_MAX_INIT_CHANNEL  (0X100)
#define ADC_MSK_INIT_CHANNEL  (0X0F)
#define ADC_MSK_ALL_CHANNELS  (0X1FF)

#ifdef CONFIG_ANALOG_ALIASING
/* ADC reg1 position macro */
#define ADC120_DIFFERENTIAL_EN_Pos (1)
#define ADC120_COMPARATOR_EN_Pos   (2)
#define ADC120_COMPARATOR_BIAS_Pos (3)
#define ADC120_VCM_DIV_Pos         (5)

#define ADC121_DIFFERENTIAL_EN_Pos (1)
#define ADC121_COMPARATOR_EN_Pos   (2)
#define ADC121_COMPARATOR_BIAS_Pos (3)
#define ADC121_VCM_DIV_Pos         (5)

#define ADC122_DIFFERENTIAL_EN_Pos (1)
#define ADC122_COMPARATOR_EN_Pos   (2)
#define ADC122_COMPARATOR_BIAS_Pos (3)
#define ADC122_VCM_DIV_Pos         (5)
#else
/* ADC reg1 position macro */
#define ADC120_DIFFERENTIAL_EN_Pos (1)
#define ADC120_COMPARATOR_EN_Pos   (2)
#define ADC120_COMPARATOR_BIAS_Pos (3)
#define ADC120_VCM_DIV_Pos         (5)

#define ADC121_DIFFERENTIAL_EN_Pos (7)
#define ADC121_COMPARATOR_EN_Pos   (8)
#define ADC121_COMPARATOR_BIAS_Pos (9)
#define ADC121_VCM_DIV_Pos         (11)

#define ADC122_DIFFERENTIAL_EN_Pos (13)
#define ADC122_COMPARATOR_EN_Pos   (14)
#define ADC122_COMPARATOR_BIAS_Pos (15)
#define ADC122_VCM_DIV_Pos         (17)
#endif

/* PMU_PERIPH offset */
#define PMU_PERIPH_OFFSET (0X40)

#ifdef CONFIG_ANALOG_ALIASING
/* PMU_PERIPH field definitions */
#define ADC_PERIPH_ADC1_PGA_EN           (1U << 0)
#define ADC_PERIPH_ADC1_PGA_GAIN_Pos     (1)
#define ADC_PERIPH_ADC1_PGA_GAIN_Msk     (0x7)
#define ADC_PERIPH_ADC2_PGA_EN           (1U << 0)
#define ADC_PERIPH_ADC2_PGA_GAIN_Pos     (1)
#define ADC_PERIPH_ADC2_PGA_GAIN_Msk     (0x7)
#define ADC_PERIPH_ADC3_PGA_EN           (1U << 0)
#define ADC_PERIPH_ADC3_PGA_GAIN_Pos     (1)
#define ADC_PERIPH_ADC3_PGA_GAIN_Msk     (0x7)
#define ADC_PERIPH_ADC24_EN              (1U << 12)
#define ADC_PERIPH_ADC24_OUTPUT_RATE_Pos (13)
#define ADC_PERIPH_ADC24_OUTPUT_RATE_Msk (0x7 << ADC_PERIPH_ADC24_OUTPUT_RATE_Pos)
#define ADC_PERIPH_ADC24_PGA_EN          (1U << 0)
#define ADC_PERIPH_ADC24_PGA_GAIN_Pos    (1)
/* Was (0x7 << ADC_PERIPH_ADC24_OUTPUT_RATE_Pos): a mask for the field at bit 1
 * that actually covered bits 15-13, i.e. ADC24_OUTPUT_RATE (reset 0x4).
 * enable_adc_pga_gain() clears with this mask, so the first differential
 * channel setup wiped the output rate to 000 = 1 kS/s and a node configured
 * for 16 kS/s ran 16x slow, silently (#1822). */
#define ADC_PERIPH_ADC24_PGA_GAIN_Msk    (0x7 << ADC_PERIPH_ADC24_PGA_GAIN_Pos)
#define ADC_PERIPH_ADC24_BIAS_Pos        (20)
#define ADC_PERIPH_ADC24_BIAS_Msk        (0x7 << ADC_PERIPH_ADC24_BIAS_Pos)
#else
/* PMU_PERIPH field definitions */
#define PMU_PERIPH_ADC1_PGA_EN           (1U << 0)
#define PMU_PERIPH_ADC1_PGA_GAIN_Pos     (1)
/* HWRM 8.3.6.3.10 gives "3-1 ADC1_PGA_GAIN", so the mask is 0xE, not 0x7 --
 * the sibling ADC2 (0xE0) and ADC3 (0xE00) masks are already right.  With 0x7,
 * gain bit 3 never cleared, so reconfiguring adc12_0 from 0b100 (12 dB) to
 * 0b001 (8 dB) left 0b101 = 16 dB.  Cold boot is clean (reset 0x0), so this
 * only showed up on reconfiguration (#1822). */
#define PMU_PERIPH_ADC1_PGA_GAIN_Msk     (0xE)
#define PMU_PERIPH_ADC2_PGA_EN           (1U << 4)
#define PMU_PERIPH_ADC2_PGA_GAIN_Pos     (5)
#define PMU_PERIPH_ADC2_PGA_GAIN_Msk     (0xE0)
#define PMU_PERIPH_ADC3_PGA_EN           (1U << 8)
#define PMU_PERIPH_ADC3_PGA_GAIN_Pos     (9)
#define PMU_PERIPH_ADC3_PGA_GAIN_Msk     (0xE00)
#define PMU_PERIPH_ADC24_EN              (1U << 12)
#define PMU_PERIPH_ADC24_OUTPUT_RATE_Pos (13)
#define PMU_PERIPH_ADC24_OUTPUT_RATE_Msk (0xE000)
#define PMU_PERIPH_ADC24_PGA_EN          (1U << 16)
#define PMU_PERIPH_ADC24_PGA_GAIN_Pos    (17)
#define PMU_PERIPH_ADC24_PGA_GAIN_Msk    (0xE0000)
#define PMU_PERIPH_ADC24_BIAS_Pos        (20)
#define PMU_PERIPH_ADC24_BIAS_Msk        (0x700000)
#endif

#define COMP_REG2_OFFSET (0X04)

/* ADC_SHIFT_CONTROL (HWRM 19.1.5.3.9) defines "3-0 SHIFT_CONTROL"; bits 15-4
 * are RESERVED, so an unmasked DT value of 16 or more spilled into them. */
#define ADC_SHIFT_CONTROL_Msk (0xFU)

/*
 * PGA gain codes.  The two ladders are DIFFERENT and are not interchangeable
 * (HWRM 8.3.6.3.10):
 *
 *   ADC12 (ADCn_PGA_GAIN, bits 3-1):  000: 4 dB  001: 8 dB  100: 12 dB
 *                                     101: 16 dB 110: 20 dB
 *                                     "Other values should not be used."
 *   ADC24 (ADC24_PGA_GAIN, bits 19-17): 0x0: Do not use  0x1: 6 dB  0x2: 12 dB
 *                                     0x3: 18 dB 0x4: 24 dB 0x5: 30 dB
 *                                     0x6: 36 dB 0x7: 42 dB
 *
 * The binding used to ship ONE ladder -- the ADC24 one -- and the driver wrote
 * the DT enum index straight into whichever field the instance selected.  On an
 * ADC12 instance "ADC_PGA_GAIN_24_DB" became 0b100, which is 12 dB: a factor of
 * four in amplitude, silently.  Both tables below are indexed by the binding's
 * pga_gain enum, and ADC_PGA_GAIN_NA marks a gain that instance cannot produce
 * (#1822).
 */
#define ADC_PGA_GAIN_NA (0xFFU)

/* Binding order: 4, 6, 8, 12, 16, 18, 20, 24, 30, 36, 42 dB. */
static const uint8_t adc12_pga_gain_code[] = {
	0x0U,            /*  4 dB */
	ADC_PGA_GAIN_NA, /*  6 dB -- ADC24 only */
	0x1U,            /*  8 dB */
	0x4U,            /* 12 dB */
	0x5U,            /* 16 dB */
	ADC_PGA_GAIN_NA, /* 18 dB -- ADC24 only */
	0x6U,            /* 20 dB */
	ADC_PGA_GAIN_NA, /* 24 dB -- ADC24 only */
	ADC_PGA_GAIN_NA, /* 30 dB -- ADC24 only */
	ADC_PGA_GAIN_NA, /* 36 dB -- ADC24 only */
	ADC_PGA_GAIN_NA, /* 42 dB -- ADC24 only */
};

static const uint8_t adc24_pga_gain_code[] = {
	ADC_PGA_GAIN_NA, /*  4 dB -- ADC12 only */
	0x1U,            /*  6 dB */
	ADC_PGA_GAIN_NA, /*  8 dB -- ADC12 only */
	0x2U,            /* 12 dB */
	ADC_PGA_GAIN_NA, /* 16 dB -- ADC12 only */
	0x3U,            /* 18 dB */
	ADC_PGA_GAIN_NA, /* 20 dB -- ADC12 only */
	0x4U,            /* 24 dB */
	0x5U,            /* 30 dB */
	0x6U,            /* 36 dB */
	0x7U,            /* 42 dB */
};

/* channels limit */
#define ADC24_MAX_DIFFERENTIAL_CHANNEL   (0x03)
#define ADC12_MAX_DIFFERENTIAL_CHANNEL   (0x02)
/* HWRM 19.1.1 gives ADC12 six external inputs plus TSENS, and 19.1.4.2 step 8's
 * worked example (MASKED = 9b110111100, leaving bits 0, 1 and 6 unmasked for
 * IN0, IN1 and TSENS) pins TSENS at index 6.  Inputs 7 and 8 do not exist on
 * ADC12, so 0x08 accepted two channel IDs the part does not have (#1822). */
#define ADC12_MAX_CHANNELS (0X06)

/**
 * enum _ADC_SCAN_MODE.
 * Set the scan mode for ADC conversion.
 */
enum ADC_SCAN_MODE {
	ADC_SCAN_MODE_MULTI_CH,
	ADC_SCAN_MODE_SINGLE_CH
};

/**
 * enum ADC_CONV_MODE.
 * Set the conversion mode for ADC.
 */
enum ADC_CONV_MODE {
	ADC_CONV_MODE_CONTINUOUS,
	ADC_CONV_MODE_SINGLE_SHOT
};

/**
 * enum ADC_CONV_STAT.
 * Status of an ongoing ADC conversion.
 */
enum ADC_CONV_STAT {
	ADC_CONV_STAT_CMP_THLD_ABOVE_A = (1U << 0),
	ADC_CONV_STAT_CMP_THLD_ABOVE_B = (1U << 1),
	ADC_CONV_STAT_CMP_THLD_BELOW_A = (1U << 2),
	ADC_CONV_STAT_CMP_THLD_BELOW_B = (1U << 3),
	ADC_CONV_STAT_CMP_THLD_BETWEEN_A_B = (1U << 4),
	ADC_CONV_STAT_CMP_THLD_OUTSIDE_A_B = (1U << 5),
};

static inline void adc_clk_config(void)
{
	uintptr_t vbat_reg_base = (uintptr_t) ANA_VBAT_REG2;
	uint32_t data;

	/* CGU Enable 160 Mhz clock */
	data = sys_read32(CGU_CLK_ENA);
	data |= BIT(20);
	sys_write32(data, CGU_CLK_ENA);

	/* Enable LDO and BG for the ANALOG */
	enable_analog_peripherals(vbat_reg_base);

	/* Enable ADC Clock Control */
	data = sys_read32(CLKCTRL_PER_SLV_ADC_CTRL);
	data |= (BIT(0) | BIT(4) | BIT(8) | BIT(12));
	sys_write32(data, CLKCTRL_PER_SLV_ADC_CTRL);

	/* Enable COMP Clock Control */
	data = sys_read32(CLKCTRL_PER_SLV_CMP_CTRL);
	data |= (BIT(0) | BIT(4));
	sys_write32(data, CLKCTRL_PER_SLV_CMP_CTRL);
}

static inline void adc_enable_single_shot_conv(uintptr_t adc)
{
	uint32_t data;

	data = sys_read32(adc + ADC_START_SRC);
	data |= ADC_START_ENABLE;
	sys_write32(data, adc + ADC_START_SRC);

	data = sys_read32(adc + ADC_CONTROL);
	data |= ADC_START_SINGLE_SHOT_CONV;
	sys_write32(data, adc + ADC_CONTROL);
}

static inline void adc_disable_single_shot_conv(uintptr_t adc)
{
	uint32_t data;

	data = sys_read32(adc + ADC_START_SRC);
	data &= ~(ADC_START_ENABLE);
	sys_write32(data, adc + ADC_START_SRC);

	data = sys_read32(adc + ADC_CONTROL);
	data &= ~ADC_START_SINGLE_SHOT_CONV;
	sys_write32(data, adc + ADC_CONTROL);
}

static inline void adc_enable_continuous_conv(uintptr_t adc)
{
	uint32_t data;

	data = sys_read32(adc + ADC_START_SRC);
	data |= ADC_START_CONTINUOUS_CONV;
	sys_write32(data, adc + ADC_START_SRC);
}

static inline void adc_disable_continuous_conv(uintptr_t adc)
{
	uint32_t data;

	data = sys_read32(adc + ADC_START_SRC);
	data &= ~ADC_START_CONTINUOUS_CONV;
	sys_write32(data, adc + ADC_START_SRC);
}

static inline void adc_set_clk_div(uintptr_t adc, uint32_t divisor)
{
	sys_write32(divisor, adc + ADC_CLK_DIVISOR);
}

static inline void adc_set_avg_sample(uintptr_t adc, uint32_t average)
{
	sys_write32(average, adc + ADC_AVG_NUM);
}

static inline void adc_set_sample_width(uintptr_t adc, uint32_t width)
{
	uint32_t data;

	data = sys_read32(adc + ADC_SAMPLE_WIDTH);
	data = (data & ~ADC12_SAMPLE_WIDTH_Msk) | width;
	sys_write32(data, adc + ADC_SAMPLE_WIDTH);
}

static inline void adc_set_n_shift_bit(uintptr_t adc, uint32_t shift_number,
				       uint32_t shift_left_right_control)
{
	uint32_t data;

	data = sys_read32(adc + ADC_SHIFT_CONTROL);
	/* HWRM 19.1.5.3.9 defines "3-0 SHIFT_CONTROL" with 15-4 RESERVED, so mask
	 * the DT value rather than letting 16 or more spill into them (#1822). */
	data = ((shift_number & ADC_SHIFT_CONTROL_Msk) | shift_left_right_control << 16);
	sys_write32(data, adc + ADC_SHIFT_CONTROL);
}

static inline void adc_set_comparator_a(uintptr_t adc, uint32_t threshold)
{
	sys_write32(threshold, adc + ADC_COMP_THRESH_A);
}

static inline void adc_set_comparator_b(uintptr_t adc, uint32_t threshold)
{
	sys_write32(threshold, adc + ADC_COMP_THRESH_B);
}

static inline void adc_set_comparator_ctrl_bit(uintptr_t adc, uint32_t arg)
{
	sys_write32((arg << 16), adc + ADC_CONTROL);
}

/*
 * ADC_INTERRUPT_MASK (offset 0x14, HWRM 19.1.5.3.6) is active-HIGH with reset
 * 0x1 on every bit: 3 CMPB, 2 CMPA, 1 DONE1, 0 DONE0, each "Mask for <x>
 * interrupt".  So enabling means clearing bits and disabling means setting
 * them, and both helpers must be read-modify-write so one caller does not
 * silently re-enable another's masked source.
 *
 * adc_mask_interrupt() used to be byte-identical to adc_unmask_interrupt() --
 * it read the register into a dead store and then wrote the same
 * (~arg) & 0xF ENABLE expression.  Both DONE handlers call it to stop the
 * conversion once channels_count is reached, so in continuous mode the source
 * stayed live: every further DONE0 before disable_adc() re-entered at index 0
 * and overwrote results the caller had already been handed (#1822).
 */
static inline void adc_unmask_interrupt(uintptr_t adc, uint8_t arg)
{
	uint32_t data = sys_read32(adc + ADC_INTERRUPT_MASK);

	sys_write32(data & ~((uint32_t)arg & 0xFU), adc + ADC_INTERRUPT_MASK);
}

static inline void adc_mask_interrupt(uintptr_t adc, uint8_t arg)
{
	uint32_t data = sys_read32(adc + ADC_INTERRUPT_MASK);

	sys_write32(data | ((uint32_t)arg & 0xFU), adc + ADC_INTERRUPT_MASK);
}

static inline void adc_sequencer_msk_ch_control(uintptr_t adc, uint32_t mask_channel)
{
	uint32_t data;

	data = sys_read32(adc + ADC_SEQUENCER_CTRL);
	data &= ~(ADC_MSK_ALL_CHANNELS);
	data |= ((~mask_channel) & ADC_MSK_ALL_CHANNELS);
	sys_write32(data, adc + ADC_SEQUENCER_CTRL);
}

static inline void adc_init_channel_select(uintptr_t adc, uint32_t channel)
{
	uint32_t data;

	data = sys_read32(adc + ADC_SEQUENCER_CTRL);
	data &= ~(ADC_MSK_INIT_CHANNEL << ADC_SEQUENCER_INIT_Pos);
	data |= (channel << ADC_SEQUENCER_INIT_Pos);
	sys_write32(data, adc + ADC_SEQUENCER_CTRL);
}

static inline void adc_set_ch_scan_mode(const struct device *dev)
{
	uint32_t regs = DEVICE_MMIO_NAMED_GET(dev, adc_reg);
	const struct adc_config *config = dev->config;
	uint32_t data;

	data = sys_read32(regs + ADC_SEQUENCER_CTRL);
	data &= ~ADC_SEQUENCER_MODE_Msk;
	data |= ((uint32_t)config->scan_mode << ADC_SEQUENCER_MODE_Pos) & ADC_SEQUENCER_MODE_Msk;
	sys_write32(data, regs + ADC_SEQUENCER_CTRL);
}

static inline void enable_adc24(const struct device *dev)
{
	uint32_t data = 0;
#ifdef CONFIG_ANALOG_ALIASING
	uint32_t regs = DEVICE_MMIO_NAMED_GET(dev, adc_reg);

	data = sys_read32(regs + ADC_PERIPH);
	data |= ADC_PERIPH_ADC24_EN;
	sys_write32(data, (regs + ADC_PERIPH));
#else
	uintptr_t aon_ctrl = DEVICE_MMIO_NAMED_GET(dev, aon_regs);

	data = sys_read32(aon_ctrl + PMU_PERIPH_OFFSET);
	data |= PMU_PERIPH_ADC24_EN;
	sys_write32(data, (aon_ctrl + PMU_PERIPH_OFFSET));
#endif
}

static inline void set_adc24_bias(const struct device *dev, uint32_t bias)
{
	uint32_t data;
#ifdef CONFIG_ANALOG_ALIASING
	uint32_t regs = DEVICE_MMIO_NAMED_GET(dev, adc_reg);

	data = sys_read32(regs + ADC_PERIPH);
	data |= ((bias << ADC_PERIPH_ADC24_BIAS_Pos) & ADC_PERIPH_ADC24_BIAS_Msk);
	sys_write32(data, (regs + ADC_PERIPH));
#else
	uintptr_t aon_ctrl = DEVICE_MMIO_NAMED_GET(dev, aon_regs);

	data = sys_read32(aon_ctrl + PMU_PERIPH_OFFSET);
	data |= ((bias << PMU_PERIPH_ADC24_BIAS_Pos) & PMU_PERIPH_ADC24_BIAS_Msk);
	sys_write32(data, aon_ctrl + PMU_PERIPH_OFFSET);
#endif
}

static inline void set_adc24_output_rate(const struct device *dev, uint32_t rate)
{
	uint32_t data;
#ifdef CONFIG_ANALOG_ALIASING
	uint32_t regs = DEVICE_MMIO_NAMED_GET(dev, adc_reg);

	data = sys_read32(regs + ADC_PERIPH);
	data |= ((rate << ADC_PERIPH_ADC24_OUTPUT_RATE_Pos) & ADC_PERIPH_ADC24_OUTPUT_RATE_Msk);
	sys_write32(data, regs + ADC_PERIPH);
#else
	uintptr_t aon_ctrl = DEVICE_MMIO_NAMED_GET(dev, aon_regs);

	data = sys_read32(aon_ctrl + PMU_PERIPH_OFFSET);
	data |= ((rate << PMU_PERIPH_ADC24_OUTPUT_RATE_Pos) & PMU_PERIPH_ADC24_OUTPUT_RATE_Msk);
	sys_write32(data, aon_ctrl + PMU_PERIPH_OFFSET);
#endif
}

void adc_analog_config(const struct device *dev)
{

#ifdef CONFIG_ANALOG_ALIASING
	uintptr_t adc_vref_base = DEVICE_MMIO_NAMED_GET(dev, adc_vref);

	enable_adc_ref_voltage_alias_mode(adc_vref_base);
#else
	uintptr_t comp_regs = DEVICE_MMIO_NAMED_GET(dev, comp_reg);

	enable_adc_ref_voltage(comp_regs + COMP_REG2_OFFSET);
#endif
}

/*
 * The analog input whose result has just landed.
 *
 * ADC_SEL (HWRM 19.1.5.3.13, field 3-0 SAMPLE_REG_NUM) "Indicates the current
 * ADC_SAMPLE_REG_n number TO BE LOADED with an ADC result" -- it names the
 * NEXT register, not the one that just completed.  Reading buffer[i] from
 * ADC_SAMPLE_REG_[ADC_SEL] therefore returned the reset value on the first lap
 * and a full-lap-stale value afterwards, and the last input of a sequence was
 * never read out at all.  A single-channel read hid it, because in fixed mode
 * next and current coincide (#1822).
 *
 * In fixed mode (MODE = 1) ADC_SEL is the completed input.  In looping mode,
 * step back to the previous UNMASKED input.
 */
static uint8_t adc_completed_input(uintptr_t regs, uint8_t num_inputs)
{
	uint32_t seq  = sys_read32(regs + ADC_SEQUENCER_CTRL);
	uint8_t  next = (uint8_t)(sys_read32(regs + ADC_SEL) & 0xFU);
	uint32_t masked;
	uint8_t  ch;

	if (seq & ADC_SEQUENCER_MODE_Msk) {
		return next;
	}

	masked = seq & ADC_MSK_ALL_CHANNELS;
	ch     = next;
	for (uint8_t i = 0; i < num_inputs; i++) {
		ch = (ch == 0U) ? (uint8_t)(num_inputs - 1U) : (uint8_t)(ch - 1U);
		if ((masked & BIT(ch)) == 0U) {
			return ch;
		}
	}

	/* Every input masked: nothing could have converted.  Report ADC_SEL so
	 * the read stays in range rather than indexing off the register block. */
	return next;
}

/* Calculated time of one round over all inputs of the sequence, rounded up. */
static uint32_t adc_alif_round_us(const struct device *dev)
{
	const struct adc_config    *config = dev->config;
	const struct adc_alif_data *data   = dev->data;
	uint64_t                    us;

	if (config->drv_inst == ADC_INSTANCE_ADC24_0) {
		/* adc24_output_rate is the binding's index: 1, 2, 4, 8, 16 kS/s. */
		us = DIV_ROUND_UP((uint64_t)config->avg_sample_num * USEC_PER_SEC,
		                  1000U << config->adc24_output_rate);
	} else {
		us = DIV_ROUND_UP((uint64_t)config->avg_sample_num * config->clock_div *
		                      (config->sample_width + ADC12_EXTRA_CLOCKS),
		                  ADC12_PERIPH_CLK_MHZ);
	}
	return (uint32_t)(us * data->channels_count);
}

static uint32_t adc_alif_limit_us(const struct device *dev)
{
	const struct adc_config *config = dev->config;
	uint32_t factor = (config->drv_inst == ADC_INSTANCE_ADC24_0) ? ADC24_LIMIT_FACTOR
	                                                             : ADC12_LIMIT_FACTOR;

	return MAX(adc_alif_round_us(dev) * factor, ADC_LIMIT_FLOOR_US);
}

/* One tick more: the first one counted may be almost over already. */
static int64_t adc_alif_us_to_ticks(uint32_t us)
{
	return (int64_t)k_us_to_ticks_ceil64(us) + 1;
}

void adc_done0_irq_handler(const struct device *dev)
{
	uint32_t channel_sample_reg;
	uintptr_t regs = DEVICE_MMIO_NAMED_GET(dev, adc_reg);
	uint32_t sample_reg = (regs + ADC_SAMPLE_REG_0);
	struct adc_alif_data *data = dev->data;
	const struct adc_config *config = dev->config;
	uint8_t                  channel    = adc_completed_input(
	    regs, (config->drv_inst == ADC_INSTANCE_ADC24_0) ? ADC24_SEQ_INPUTS : ADC12_SEQ_INPUTS);

	/* Clearing the done0 IRQ*/
	sys_write32(ADC_INTR_DONE0_CLEAR, regs + ADC_INTERRUPT);

	/* Late, after an aborted read: the buffer is no longer ours. */
	if (!data->active) {
		return;
	}

	if (config->conv_mode == ADC_CONV_MODE_CONTINUOUS) {
		/* storing the address to be fetched for particular channels */
		channel_sample_reg = sample_reg + sizeof(uint32_t) * channel;

		/* storing the digital output to the respective buffer cells */
		*(data->buffer + data->curr_cnt++) = sys_read32(channel_sample_reg);

		/* Check if the required number of samples has been read */
		if (data->curr_cnt >= data->channels_count) {
			data->curr_cnt = 0U;
			data->active   = false;
			/* disable the interrupt*/
			adc_mask_interrupt(regs, data->interrupts);
			adc_context_on_sampling_done(&data->ctx, dev);
		}
	}
}

void adc_done1_irq_handler(const struct device *dev)
{
	uint32_t channel_sample_reg;
	uintptr_t regs = DEVICE_MMIO_NAMED_GET(dev, adc_reg);
	uintptr_t sample_reg = (regs + ADC_SAMPLE_REG_0);
	struct adc_alif_data *data = dev->data;
	const struct adc_config *config = dev->config;
	uint8_t                  channel    = adc_completed_input(
	    regs, (config->drv_inst == ADC_INSTANCE_ADC24_0) ? ADC24_SEQ_INPUTS : ADC12_SEQ_INPUTS);

	/* Clearing the done1 IRQ*/
	sys_write32(ADC_INTR_DONE1_CLEAR, regs + ADC_INTERRUPT);

	/* See adc_done0_irq_handler(). */
	if (!data->active) {
		return;
	}

	if (config->conv_mode == ADC_CONV_MODE_SINGLE_SHOT) {
		/* storing the address to be fetched for particular channels */
		channel_sample_reg = sample_reg + sizeof(uint32_t) * channel;

		/* storing the digital output to the respected buffer cells */
		*(data->buffer + data->curr_cnt++) = sys_read32(channel_sample_reg);

		/* Check if the required number of samples has been read */
		if (data->curr_cnt >= data->channels_count) {
			data->curr_cnt = 0U;
			data->active   = false;
			/*disable the interrupt */
			adc_mask_interrupt(regs, data->interrupts);
			adc_context_on_sampling_done(&data->ctx, dev);
		}
	}
}

void adc_cmpa_irq_handler(const struct device *dev)
{
	uint32_t value;
	uintptr_t regs = DEVICE_MMIO_NAMED_GET(dev, adc_reg);
	struct adc_alif_data *data = dev->data;

	/* Clearing CMPA interrupt */
	sys_write32(ADC_INTR_COMPA_CLEAR, regs + ADC_INTERRUPT);

	/* data->comparator is only set when the read that started this
	 * conversion supplied sequence->options (#1120); the CMPA interrupt
	 * itself is gated by DT `interrupt_en`, independent of that, so a
	 * NULL-options one-shot read with CMPA enabled in DT must not
	 * dereference it here.
	 */
	if (!data->comparator) {
		return;
	}

	value = sys_read32(regs + ADC_CONTROL);
	value &= ADC_THRSHLD_CMP_MASK_BIT;
	value >>= ADC_SHIFT_BIT;

	switch (value) {
	case ADC_CMP_THRHLD_ABOVE_A:
		*(data->comparator) |= ADC_CONV_STAT_CMP_THLD_ABOVE_A;
		break;
	case ADC_CMP_THRHLD_BELOW_A:
		*(data->comparator) |= ADC_CONV_STAT_CMP_THLD_BELOW_A;
		break;
	case ADC_CMP_THRHLD_BETWEEN_A_B:
		*(data->comparator) |= ADC_CONV_STAT_CMP_THLD_BETWEEN_A_B;
		break;
	}
}

void adc_cmpb_irq_handler(const struct device *dev)
{
	uint32_t value;
	uintptr_t regs = DEVICE_MMIO_NAMED_GET(dev, adc_reg);
	struct adc_alif_data *data = dev->data;

	/* Clearing CMPB interrupt */
	sys_write32(ADC_INTR_COMPB_CLEAR, regs + ADC_INTERRUPT);

	/* See the matching comment in adc_cmpa_irq_handler() (#1120). */
	if (!data->comparator) {
		return;
	}

	value = sys_read32(regs + ADC_CONTROL);
	value &= ADC_THRSHLD_CMP_MASK_BIT;
	value >>= ADC_SHIFT_BIT;

	switch (value) {
	case ADC_CMP_THRHLD_ABOVE_B:
		*(data->comparator) |= ADC_CONV_STAT_CMP_THLD_ABOVE_B;
		break;
	case ADC_CMP_THRHLD_BELOW_B:
		*(data->comparator) |= ADC_CONV_STAT_CMP_THLD_BELOW_B;
		break;
	case ADC_CMP_THRHLD_OUTSIDE_A_B:
		*(data->comparator) |= ADC_CONV_STAT_CMP_THLD_OUTSIDE_A_B;
		break;
	}
}

void adc_context_start_sampling(struct adc_context *ctx)
{
	struct adc_alif_data *data = CONTAINER_OF(ctx, struct adc_alif_data, ctx);
	const struct adc_config *config = data->dev->config;

	uintptr_t regs = DEVICE_MMIO_NAMED_GET(data->dev, adc_reg);

	data->repeat_buffer = data->buffer;

	/* Runs in the DONE and timer ISRs too, with the reader waiting on
	 * ctx->sync: that semaphore is reset in adc_start_read() only. */
	data->curr_cnt = 0U;
	sys_write32(ADC_INTR_ALL, regs + ADC_INTERRUPT);
	data->round_start = k_uptime_ticks();
	data->active      = true;
	adc_unmask_interrupt(regs, data->interrupts);

	if (config->conv_mode == ADC_CONV_MODE_SINGLE_SHOT) {
		adc_enable_single_shot_conv(regs);
	} else {
		adc_enable_continuous_conv(regs);
	}
}

void adc_context_update_buffer_pointer(struct adc_context *ctx, bool repeat_sampling)
{
	struct adc_alif_data *data = CONTAINER_OF(ctx, struct adc_alif_data, ctx);

	/* adc_context_on_sampling_done() calls this between rounds: a repeat
	 * re-samples into the same slot, otherwise the next round of
	 * extra_samplings must land after this one.  The ISRs write
	 * data->buffer + curr_cnt and reset curr_cnt per round, so without the
	 * advance every round overwrote the first channels_count words (#2941). */
	if (repeat_sampling) {
		data->buffer = data->repeat_buffer;
	} else {
		data->buffer += data->channels_count;
	}
}

static int check_buffer_size(const struct adc_sequence *sequence, uint8_t active_channels)
{
	size_t needed_buffer_size;

	needed_buffer_size = active_channels * sizeof(uint32_t);

	if (sequence->options) {
		needed_buffer_size *= (1 + sequence->options->extra_samplings);
	}

	if (sequence->buffer_size < needed_buffer_size) {
		LOG_ERR("Provided buffer is too small (%u/%u)", sequence->buffer_size,
			needed_buffer_size);
		return -ENOMEM;
	}

	return 0;
}

static void disable_adc(const struct device *dev)
{
	uintptr_t regs = DEVICE_MMIO_NAMED_GET(dev, adc_reg);
	const struct adc_config *config = dev->config;

	if (config->conv_mode == ADC_CONV_MODE_SINGLE_SHOT) {
		adc_disable_single_shot_conv(regs);
	} else {
		adc_disable_continuous_conv(regs);
	}
}

static void adc_context_on_complete(struct adc_context *ctx, int status)
{
	struct adc_alif_data *data = CONTAINER_OF(ctx, struct adc_alif_data, ctx);

	ARG_UNUSED(status);

	disable_adc(data->dev);
}

/* Give up on the running round.  Call with interrupts locked. */
static void adc_alif_abort(const struct device *dev)
{
	uintptr_t             regs = DEVICE_MMIO_NAMED_GET(dev, adc_reg);
	struct adc_alif_data *data = dev->data;

	data->active     = false;
	data->buffer     = NULL;
	data->comparator = NULL;

	adc_mask_interrupt(regs, ADC_INTR_ALL);
	disable_adc(dev);
	adc_context_disable_timer(&data->ctx);
	sys_write32(ADC_INTR_ALL, regs + ADC_INTERRUPT);

	data->curr_cnt = 0U;
	k_sem_reset(&data->ctx.sync);

	data->settle       = true;
	data->settle_until = k_uptime_ticks() + adc_alif_us_to_ticks(adc_alif_round_us(dev));
}

/* The converter may still finish what an aborted read started.  Let it, with
 * the interrupts masked, so that the next read does not get that sample. */
static void adc_alif_settle(const struct device *dev)
{
	uintptr_t             regs = DEVICE_MMIO_NAMED_GET(dev, adc_reg);
	struct adc_alif_data *data = dev->data;
	int64_t               left;

	if (!data->settle) {
		return;
	}
	left = data->settle_until - k_uptime_ticks();
	if (left > 0) {
		k_sleep(K_TICKS(left));
	}
	sys_write32(ADC_INTR_ALL, regs + ADC_INTERRUPT);
	data->settle = false;
}

/*
 * Wait for the end of the sequence.  The limit is per round, so interval_us,
 * extra_samplings and a repeating callback may take as long as they need.
 */
static int adc_alif_wait(const struct device *dev)
{
	struct adc_alif_data *data  = dev->data;
	const int64_t         limit = adc_alif_us_to_ticks(adc_alif_limit_us(dev));
	int64_t               left  = limit;
	unsigned int          key;

	while (k_sem_take(&data->ctx.sync, K_TICKS(left)) != 0) {
		key = irq_lock();
		if (!data->active) {
			/* It finished between the expiry and the lock, so the
			 * semaphore is given.  Or it is between two rounds, and
			 * the context timer starts the next. */
			left = limit;
		} else {
			left = data->round_start + limit - k_uptime_ticks();
			if (left <= 0) {
				adc_alif_abort(dev);
				irq_unlock(key);
				LOG_ERR("%s: conversion did not finish", dev->name);
				return -ETIMEDOUT;
			}
		}
		irq_unlock(key);
	}

	return data->ctx.status;
}

static void adc_alif_apply_mode(const struct device *dev, bool differential);

static int adc_start_read(const struct device *dev, const struct adc_sequence *sequence)
{
	uintptr_t regs = DEVICE_MMIO_NAMED_GET(dev, adc_reg);
	struct adc_alif_data *data = dev->data;
	const struct adc_config *config = dev->config;
	const uint32_t inputs = (config->drv_inst == ADC_INSTANCE_ADC24_0)
	                            ? BIT_MASK(ADC24_SEQ_INPUTS)
	                            : BIT_MASK(ADC12_MAX_CHANNELS + 1U);
	uint32_t differential;
	int error;

	if (sequence->channels == 0U || (sequence->channels & ~inputs) != 0U) {
		LOG_ERR("no input selected, or one that does not exist");
		return -EINVAL;
	}

	if (config->scan_mode == ADC_SCAN_MODE_SINGLE_CH && !IS_POWER_OF_TWO(sequence->channels)) {
		LOG_ERR("SINGLE_CHANNEL_SCAN converts one input per read");
		return -ENOTSUP;
	}

	/* The mode is one bit for the whole ADC. */
	differential = sequence->channels & data->differential;
	if (differential != 0U && differential != sequence->channels) {
		LOG_ERR("differential and single-ended inputs in one read");
		return -EINVAL;
	}

	adc_alif_settle(dev);

	data->buffer = (uint32_t *)sequence->buffer;
	data->buffer_size = sequence->buffer_size;
	data->channels = sequence->channels;
	data->channels_count = POPCOUNT(data->channels);
	data->comparator = adc_alif_sequence_comparator(sequence);

	adc_sequencer_msk_ch_control(regs, sequence->channels);

	/* The samples come in the order of the conversions, and Zephyr wants the
	 * lowest input first.  adc_channel_setup() leaves the start input at the
	 * one that was set up last (#3247). */
	adc_init_channel_select(regs, find_lsb_set(sequence->channels) - 1U);

	if (sequence->calibrate != 0U) {
		LOG_ERR("calibrate not supported");
		return -ENOTSUP;
	}

	if (sequence->oversampling != 0U) {
		LOG_ERR("oversampling not supported");
		return -ENOTSUP;
	}

	if (sequence->resolution != 0U) {
		LOG_ERR("resolutionc not supported");
		return -ENOTSUP;
	}

	error = check_buffer_size(sequence, data->channels_count);
	if (error) {
		return error;
	}

	adc_alif_apply_mode(dev, differential != 0U);

	k_sem_reset(&data->ctx.sync);
	adc_context_start_read(&data->ctx, sequence);

	return adc_alif_wait(dev);
}

static int adc_alif_read(const struct device *dev, const struct adc_sequence *sequence)
{
	struct adc_alif_data *data = dev->data;
	int error;

	adc_context_lock(&data->ctx, false, NULL);
	error = adc_start_read(dev, sequence);
	adc_context_release(&data->ctx, error);

	return error;
}

static void adc_set_comparator_ctrl(const struct device *dev, uint8_t instance)
{
	uint32_t data = 0;
	uint32_t value = 0;

	const struct adc_config *config = dev->config;

	switch (instance) {
	case ADC_INSTANCE_ADC12_0: {
		value |= (1 << ADC120_COMPARATOR_EN_Pos |
			  config->comparator_bias << ADC120_COMPARATOR_BIAS_Pos);
		break;
	}
	case ADC_INSTANCE_ADC12_1: {
		value |= (1 << ADC121_COMPARATOR_EN_Pos |
			  config->comparator_bias << ADC121_COMPARATOR_BIAS_Pos);
		break;
	}
	case ADC_INSTANCE_ADC12_2: {
		value |= (1 << ADC122_COMPARATOR_EN_Pos |
			  config->comparator_bias << ADC122_COMPARATOR_BIAS_Pos);
		break;
	}
	default: {
		break;
	}
	}
#ifdef CONFIG_ANALOG_ALIASING
	uintptr_t regs = DEVICE_MMIO_NAMED_GET(dev, adc_reg);

	data = sys_read32(regs + ADC_REG1);
	data |= value;
	sys_write32(data, regs + ADC_REG1);
#else
	uintptr_t adc_ctrl = DEVICE_MMIO_NAMED_GET(dev, analog_reg);

	data = sys_read32(adc_ctrl + ADC_REG1);
	data |= value;
	sys_write32(data, adc_ctrl + ADC_REG1);
#endif
}

static inline void adc_set_differential_ctrl(const struct device *dev, uint8_t instance,
					     bool differential_en)
{
	uint32_t data = 0;
	uint32_t value = 0;
	uint32_t differential = 0;

	switch (instance) {
	case ADC_INSTANCE_ADC12_0: {
		value = 1U << ADC120_VCM_DIV_Pos;
		differential = 1U << ADC120_DIFFERENTIAL_EN_Pos;
		break;
	}
	case ADC_INSTANCE_ADC12_1: {
		value = 1U << ADC121_VCM_DIV_Pos;
		differential = 1U << ADC121_DIFFERENTIAL_EN_Pos;
		break;
	}
	case ADC_INSTANCE_ADC12_2: {
		value = 1U << ADC122_VCM_DIV_Pos;
		differential = 1U << ADC122_DIFFERENTIAL_EN_Pos;
		break;
	}
	default: {
		break;
	}
	}

	if (differential_en) {
		value |= differential;
	}

#ifdef CONFIG_ANALOG_ALIASING
	uintptr_t regs = DEVICE_MMIO_NAMED_GET(dev, adc_reg);

	data = sys_read32(regs + ADC_REG1);
	data = (data & ~differential) | value;
	sys_write32(data, regs + ADC_REG1);
#else
	uintptr_t adc_ctrl = DEVICE_MMIO_NAMED_GET(dev, analog_reg);

	data = sys_read32(adc_ctrl + ADC_REG1);
	data = (data & ~differential) | value;
	sys_write32(data, adc_ctrl + ADC_REG1);
#endif
}

static inline void enable_adc_pga_gain(const struct device *dev, uint8_t instance, uint32_t gain)
{

	uint32_t data = 0;
#ifdef CONFIG_ANALOG_ALIASING
	uintptr_t regs = DEVICE_MMIO_NAMED_GET(dev, adc_reg);

	switch (instance) {
	case ADC_INSTANCE_ADC24_0:
		sys_clear_bits((regs + ADC_PERIPH), ADC_PERIPH_ADC24_PGA_GAIN_Msk);
		data = sys_read32(regs + ADC_PERIPH);
		data |= (ADC_PERIPH_ADC24_PGA_EN | gain << ADC_PERIPH_ADC24_PGA_GAIN_Pos);
		break;
	case ADC_INSTANCE_ADC12_0:
		sys_clear_bits((regs + ADC_PERIPH), ADC_PERIPH_ADC1_PGA_GAIN_Msk);
		data = sys_read32(regs + ADC_PERIPH);
		data |= (ADC_PERIPH_ADC1_PGA_EN | gain << ADC_PERIPH_ADC1_PGA_GAIN_Pos);
		break;
	case ADC_INSTANCE_ADC12_1:
		sys_clear_bits((regs + ADC_PERIPH), ADC_PERIPH_ADC2_PGA_GAIN_Msk);
		data = sys_read32(regs + ADC_PERIPH);
		data |= (ADC_PERIPH_ADC2_PGA_EN | gain << ADC_PERIPH_ADC2_PGA_GAIN_Pos);
		break;
	case ADC_INSTANCE_ADC12_2:
		sys_clear_bits((regs + ADC_PERIPH), ADC_PERIPH_ADC3_PGA_GAIN_Msk);
		data = sys_read32(regs + ADC_PERIPH);
		data |= (ADC_PERIPH_ADC3_PGA_EN | gain << ADC_PERIPH_ADC3_PGA_GAIN_Pos);
		break;
	}

	sys_write32(data, regs + ADC_PERIPH);
#else
	uintptr_t aon_ctrl = DEVICE_MMIO_NAMED_GET(dev, aon_regs);

	switch (instance) {
	case ADC_INSTANCE_ADC24_0:
		sys_clear_bits((aon_ctrl + PMU_PERIPH_OFFSET), PMU_PERIPH_ADC24_PGA_GAIN_Msk);
		data = sys_read32(aon_ctrl + PMU_PERIPH_OFFSET);
		data |= (PMU_PERIPH_ADC24_PGA_EN | gain << PMU_PERIPH_ADC24_PGA_GAIN_Pos);
		break;
	case ADC_INSTANCE_ADC12_0:
		sys_clear_bits((aon_ctrl + PMU_PERIPH_OFFSET), PMU_PERIPH_ADC1_PGA_GAIN_Msk);
		data = sys_read32(aon_ctrl + PMU_PERIPH_OFFSET);
		data |= (PMU_PERIPH_ADC1_PGA_EN | gain << PMU_PERIPH_ADC1_PGA_GAIN_Pos);
		break;
	case ADC_INSTANCE_ADC12_1:
		sys_clear_bits((aon_ctrl + PMU_PERIPH_OFFSET), PMU_PERIPH_ADC2_PGA_GAIN_Msk);
		data = sys_read32(aon_ctrl + PMU_PERIPH_OFFSET);
		data |= (PMU_PERIPH_ADC2_PGA_EN | gain << PMU_PERIPH_ADC2_PGA_GAIN_Pos);
		break;
	case ADC_INSTANCE_ADC12_2:
		sys_clear_bits((aon_ctrl + PMU_PERIPH_OFFSET), PMU_PERIPH_ADC3_PGA_GAIN_Msk);
		data = sys_read32(aon_ctrl + PMU_PERIPH_OFFSET);
		data |= (PMU_PERIPH_ADC3_PGA_EN | gain << PMU_PERIPH_ADC3_PGA_GAIN_Pos);
		break;
	}

	sys_write32(data, aon_ctrl + PMU_PERIPH_OFFSET);
#endif
}

static uint8_t adc_alif_gain_code(const struct adc_config *config)
{
	const uint8_t *ladder =
	    (config->drv_inst == ADC_INSTANCE_ADC24_0) ? adc24_pga_gain_code : adc12_pga_gain_code;

	return (config->pga_gain < ARRAY_SIZE(adc12_pga_gain_code)) ? ladder[config->pga_gain]
	                                                            : ADC_PGA_GAIN_NA;
}

/*
 * Program the mode of the inputs that are read next.  adc_channel_setup() of
 * another input may have left the ADC in the other mode (#3247).
 *
 * The gain is one devicetree value per ADC, so two inputs cannot differ in it.
 * A single-ended read leaves the PGA as it is: the PGA is on after a reset, and
 * all board results so far were taken that way.
 */
static void adc_alif_apply_mode(const struct device *dev, bool differential)
{
	const struct adc_config *config = dev->config;
	k_spinlock_key_t key = k_spin_lock(&adc_shared_lock);

	if (config->drv_inst != ADC_INSTANCE_ADC24_0) {
		adc_set_differential_ctrl(dev, config->drv_inst, differential);
	}
	if (differential) {
		enable_adc_pga_gain(dev, config->drv_inst, adc_alif_gain_code(config));
	}
	k_spin_unlock(&adc_shared_lock, key);
}

static int adc_channel_select(const struct device *dev, const struct adc_channel_cfg *channel_cf)
{
	const struct adc_config *config = dev->config;
	struct adc_alif_data *data = dev->data;
	uintptr_t regs = DEVICE_MMIO_NAMED_GET(dev, adc_reg);
	k_spinlock_key_t key;

	if (config->drv_inst != ADC_INSTANCE_ADC24_0) {
		key = k_spin_lock(&adc_shared_lock);

		/* set differential control for ADC12 */
		adc_set_differential_ctrl(dev, config->drv_inst, channel_cf->differential);

		adc_set_comparator_ctrl(dev, config->drv_inst);
		k_spin_unlock(&adc_shared_lock, key);
	}

	if (channel_cf->differential) {
		uint8_t code = adc_alif_gain_code(config);

		if (code == ADC_PGA_GAIN_NA) {
			/* The requested dB exists on the other ADC class, not this
			 * one; writing the index anyway would silently deliver a
			 * different gain (#1822). */
			return -EINVAL;
		}

		key = k_spin_lock(&adc_shared_lock);
		enable_adc_pga_gain(dev, config->drv_inst, code);
		k_spin_unlock(&adc_shared_lock, key);
	}

	if (config->drv_inst == ADC_INSTANCE_ADC24_0) {
		if (channel_cf->channel_id > ADC24_MAX_DIFFERENTIAL_CHANNEL) {
			return -EINVAL;
		}
	} else {
		if (channel_cf->differential) {
			if (channel_cf->channel_id > ADC12_MAX_DIFFERENTIAL_CHANNEL) {
				return -EINVAL;
			}
		} else {
			if (channel_cf->channel_id > ADC12_MAX_CHANNELS) {
				return -EINVAL;
			}
		}
	}
	/* set the channel to operate */
	adc_init_channel_select(regs, channel_cf->channel_id);
	WRITE_BIT(data->differential, channel_cf->channel_id, channel_cf->differential);

	return 0;
}

/* Waits for a running read of this ADC: the setup changes its registers. */
static int adc_alif_channel_setup(const struct device *dev, const struct adc_channel_cfg *channel_cf)
{
	struct adc_alif_data *data = dev->data;
	int error;

	adc_context_lock(&data->ctx, false, NULL);
	error = adc_channel_select(dev, channel_cf);
	adc_context_release(&data->ctx, error);

	return error;
}

static int adc_init(const struct device *dev)
{
	int err;
	const struct adc_config *config = dev->config;
	struct adc_alif_data *data = dev->data;
	uintptr_t regs;

	DEVICE_MMIO_NAMED_MAP(dev, comp_reg, K_MEM_CACHE_NONE);
	DEVICE_MMIO_NAMED_MAP(dev, adc_reg, K_MEM_CACHE_NONE);
#if CONFIG_ANALOG_ALIASING
	DEVICE_MMIO_NAMED_MAP(dev, adc_vref, K_MEM_CACHE_NONE);
#endif
	regs = DEVICE_MMIO_NAMED_GET(dev, adc_reg);

	data->dev = dev;

	adc_context_init(&data->ctx);

	/* pinctrl is optional: the ADC inputs are fixed-function analog pads, so an
	 * enabled adc node carries no pinctrl-0 and config->pcfg is NULL.  Applying it
	 * unconditionally dereferences NULL in pinctrl_lookup_state (bench: precise
	 * bus fault in adc_init / analog-validate).  Guard on the property, same as
	 * dac_alif.c. */
	if (config->pcfg != NULL) {
		err = pinctrl_apply_state(config->pcfg, PINCTRL_STATE_DEFAULT);
		if (err != 0) {
			return err;
		}
	}

	k_spinlock_key_t key = k_spin_lock(&adc_shared_lock);

	/* adc clock configuration */
	adc_clk_config();

	/* Vref setting */
	adc_analog_config(dev);

	if (config->drv_inst == ADC_INSTANCE_ADC24_0) {
		/* enable adc24 from control register */
		enable_adc24(dev);

		/* set output rate from control register */
		set_adc24_output_rate(dev, config->adc24_output_rate);

		/* Set adc24 bias from control register */
		set_adc24_bias(dev, config->adc24_bias);
	}
	k_spin_unlock(&adc_shared_lock, key);

	/* set Sample width value for ADC12/24 */
	adc_set_sample_width(regs, config->sample_width);

	/*
	 * SILICON CAVEAT (#1823): ADC_CLK is out of spec on E8, and no legal
	 * divisor brings it in.  HWRM Table 19-2 sources ADC_CLK from
	 * PERIPH_CLK, and 19.1.5.3.4 ADC_CLK_DIVISOR accepts only 0x2..0x10
	 * (divide by 2..16).  PERIPH_CLK is bench-measured at ~156.5 MHz on
	 * AE822 -- twice independently: from ADC conversion timing over 2000
	 * reads, and from the SE's own boot line "[SES] SE frequency is
	 * 78.31 MHz", exactly half.  So even the maximum divisor 16 gives
	 * ~9.8 MHz against the ADTS0013 v1.2 maximum of 5000 kHz.
	 *
	 * Consequence for a caller: the SAR gets roughly half the settling
	 * time the part is characterised for, so the datasheet ENOB and
	 * linearity figures do NOT apply to these readings.  Conversions
	 * still complete -- this is an accuracy caveat, not a failure -- but
	 * it is invisible without this line, and silently trusting an
	 * out-of-spec reading is worse than knowing it is one.
	 *
	 * Warn rather than clamp or refuse: there is no in-spec setting to
	 * clamp TO, and refusing would break every working ADC caller for a
	 * limitation the hardware cannot avoid.  Resolving it needs Alif --
	 * either a PERIPH_CLK prescaler not in AHRM0012NDA v0.3, or a divisor
	 * above 16 with a constraint the manual omits.
	 */
	LOG_WRN("%s: ADC_CLK is out of spec -- PERIPH_CLK/%u exceeds the "
		"ADTS0013 v1.2 maximum of 5000 kHz; datasheet ENOB and "
		"linearity figures do not apply (#1823)",
		dev->name, config->clock_div);

	/* set the clock divisor */
	adc_set_clk_div(regs, config->clock_div);

	/* set avg sample value */
	adc_set_avg_sample(regs, config->avg_sample_num);

	/* set number of n shift bits */
	adc_set_n_shift_bit(regs, config->shift_n_bits, config->shift_direction);

	/* set comparator a threshold */
	adc_set_comparator_a(regs, config->comparator_threshold_a);

	/* set comparator b threshold */
	adc_set_comparator_b(regs, config->comparator_threshold_b);

	/* set comparator threshold operation */
	adc_set_comparator_ctrl_bit(regs, config->comparator_threshold_comparison);

	/* set channel scan mode */
	adc_set_ch_scan_mode(dev);

	/* disabling the interrupts; each round unmasks what it needs */
	adc_mask_interrupt(regs, ADC_INTR_ALL);
	sys_write32(ADC_INTR_ALL, regs + ADC_INTERRUPT);

	/* Install ISR handler. */
	config->irq_config_func(dev);

	adc_context_unlock_unconditionally(&data->ctx);

	return 0;
}

DEVICE_API(adc, alif_adc_api) = {
	.channel_setup = &adc_alif_channel_setup,
	.read = &adc_alif_read,
};

#define ADC24_BIAS_GAIN_0 0
#define ADC24_BIAS_GAIN_1 1
#define ADC24_BIAS_GAIN_2 3
#define ADC24_BIAS_GAIN_3 7

#define ADC24_BIAS(inst) UTIL_CAT(ADC24_BIAS_GAIN_, DT_INST_ENUM_IDX_OR(inst, adc24_bias, 0))

#define ADC_ALIF_INIT(inst) \
	static void adc_config_func_##inst(const struct device *dev); \
	IF_ENABLED(DT_INST_NODE_HAS_PROP(inst, pinctrl_0), (PINCTRL_DT_INST_DEFINE(inst))); \
	const struct adc_config config_##inst = { \
		DEVICE_MMIO_NAMED_ROM_INIT_BY_NAME(comp_reg, DT_DRV_INST(inst)), \
		DEVICE_MMIO_NAMED_ROM_INIT_BY_NAME(analog_reg, DT_DRV_INST(inst)), \
		DEVICE_MMIO_NAMED_ROM_INIT_BY_NAME(adc_reg, DT_DRV_INST(inst)), \
		DEVICE_MMIO_NAMED_ROM_INIT_BY_NAME(aon_regs, DT_DRV_INST(inst)), \
		IF_ENABLED(CONFIG_ANALOG_ALIASING, \
		           (DEVICE_MMIO_NAMED_ROM_INIT_BY_NAME(adc_vref, DT_DRV_INST(inst)), )) \
		    .irq_config_func    = adc_config_func_##inst, \
		.sample_width           = COND_CODE_0(DT_INST_ENUM_IDX(inst, driver_instance), \
		                                      (BIT(16)), \
		                                      (DT_INST_PROP(inst, sample_width))), \
		.clock_div              = DT_INST_PROP(inst, clock_div), \
		.shift_n_bits           = DT_INST_PROP(inst, shift_n_bits), \
		.shift_direction        = DT_INST_ENUM_IDX(inst, shift_direction), \
		.comparator_bias        = COND_CODE_0(DT_INST_ENUM_IDX(inst, driver_instance), \
		                                      (0), \
		                                      (DT_INST_ENUM_IDX(inst, comparator_bias))), \
		.avg_sample_num         = DT_INST_PROP(inst, avg_sample_num), \
		.drv_inst               = DT_INST_ENUM_IDX(inst, driver_instance), \
		.pga_enable             = DT_INST_PROP(inst, pga_enable), \
		.pga_gain               = DT_INST_ENUM_IDX(inst, pga_gain), \
		.scan_mode              = DT_INST_ENUM_IDX(inst, adc_channel_scan), \
		.conv_mode              = DT_INST_ENUM_IDX(inst, adc_conversion_mode), \
		.comparator_threshold_a = DT_INST_PROP(inst, comparator_threshold_a), \
		.comparator_threshold_b = DT_INST_PROP(inst, comparator_threshold_b), \
		.comparator_threshold_comparison = \
		    DT_INST_ENUM_IDX(inst, comparator_threshold_comparison), \
		.adc24_output_rate = COND_CODE_1(DT_INST_NODE_HAS_PROP(inst, adc24_output_rate), \
		                                 (DT_INST_ENUM_IDX(inst, adc24_output_rate)), \
		                                 (0)), \
		.adc24_bias        = ADC24_BIAS(inst), \
		IF_ENABLED(DT_INST_NODE_HAS_PROP(inst, pinctrl_0), \
		           (.pcfg = PINCTRL_DT_DEV_CONFIG_GET(DT_DRV_INST(inst)), )) \
	}; \
	struct adc_alif_data data_##inst = { \
		ADC_CONTEXT_INIT_LOCK(data_##inst, ctx), \
		ADC_CONTEXT_INIT_SYNC(data_##inst, ctx), \
		ADC_CONTEXT_INIT_TIMER(data_##inst, ctx), \
		.interrupts = DT_INST_PROP(inst, interrupt_en), \
	}; \
	DEVICE_DT_INST_DEFINE(inst, \
	                      adc_init, \
	                      NULL, \
	                      &data_##inst, \
	                      &config_##inst, \
	                      POST_KERNEL, \
	                      CONFIG_ADC_INIT_PRIORITY, \
	                      &alif_adc_api); \
\
	static void adc_config_func_##inst(const struct device *dev) \
	{ \
		IRQ_CONNECT(DT_INST_IRQ_BY_NAME(inst, done0, irq), \
		            DT_INST_IRQ_BY_NAME(inst, done0, priority), \
		            adc_done0_irq_handler, \
		            DEVICE_DT_INST_GET(inst), \
		            0); \
\
		IRQ_CONNECT(DT_INST_IRQ_BY_NAME(inst, done1, irq), \
		            DT_INST_IRQ_BY_NAME(inst, done1, priority), \
		            adc_done1_irq_handler, \
		            DEVICE_DT_INST_GET(inst), \
		            0); \
\
		IRQ_CONNECT(DT_INST_IRQ_BY_NAME(inst, comp_a, irq), \
		            DT_INST_IRQ_BY_NAME(inst, comp_a, priority), \
		            adc_cmpa_irq_handler, \
		            DEVICE_DT_INST_GET(inst), \
		            0); \
		IRQ_CONNECT(DT_INST_IRQ_BY_NAME(inst, comp_b, irq), \
		            DT_INST_IRQ_BY_NAME(inst, comp_b, priority), \
		            adc_cmpb_irq_handler, \
		            DEVICE_DT_INST_GET(inst), \
		            0); \
\
		irq_enable(DT_INST_IRQ_BY_NAME(inst, done0, irq)); \
		irq_enable(DT_INST_IRQ_BY_NAME(inst, done1, irq)); \
		irq_enable(DT_INST_IRQ_BY_NAME(inst, comp_a, irq)); \
		irq_enable(DT_INST_IRQ_BY_NAME(inst, comp_b, irq)); \
	}

DT_INST_FOREACH_STATUS_OKAY(ADC_ALIF_INIT)
