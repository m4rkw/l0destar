/*
 * v5.0p2's TCA6408A I2C expander: the registers, the board's wiring and how
 * the ports are set up.  Pure C with no Zephyr includes, so it is checked on
 * the host: tests/test_io_exp.py.  The bus work is io_exp.c.
 *
 * Every input must sit at a defined level (a floating one draws current and
 * moves INT), so a port with nothing to read is made an output:
 *   - P5-P7 are not connected: outputs, low.
 *   - A rail sense of an interface that is not fitted has no parts to hold it.
 *     It is driven to the level it would have with the rail off, which costs
 *     nothing whether the parts are there or not: low for a 3.3 V sense
 *     (100K to the dead rail, 1M to ground), high for PP12V_K_ST (a 2N7002's
 *     drain with 100K to 3.3 V, the FET off while the rail is).
 */
#ifndef IO_EXP_CORE_H
#define IO_EXP_CORE_H

#include <stdbool.h>
#include <stdint.h>

#define TCA6408A_ADDR           0x20
#define TCA6408A_REG_INPUT      0x00
#define TCA6408A_REG_OUTPUT     0x01
#define TCA6408A_REG_POLARITY   0x02
#define TCA6408A_REG_CONFIG     0x03	/* 1 = input */

/* What is on each port (the PCB's nets). */
enum io_exp_bit {
	IO_EXP_CAN_ST = 0,	/* PP3V3_CAN_ST */
	IO_EXP_K3V3_ST = 1,	/* PP3V3_K_ST */
	IO_EXP_K12V_ST = 2,	/* PP12V_K_ST, low while the rail is up */
	IO_EXP_GNSS_ST = 3,	/* PP3V3_GNSS_ST */
	IO_EXP_BCKP_ST = 4,	/* PP3V3_GNSS_BCKP_ST */
};

/* A rail sense is named by one small number wherever the firmware passes one
 * around: 0-31 is an nRF P0 pin, IO_EXP_SENSE(bit) an expander port, -1 none.
 * The base stays under 128: hw_domain keeps them in an int8_t. */
#define IO_EXP_SENSE_BASE       64
#define IO_EXP_SENSE(bit)       (IO_EXP_SENSE_BASE + (bit))

static inline bool io_exp_sense_is(int sense)
{
	return sense >= IO_EXP_SENSE_BASE && sense < IO_EXP_SENSE_BASE + 8;
}

struct io_exp_setup {
	uint8_t config;		/* the CONFIG register: 1 = input */
	uint8_t output;		/* the OUTPUT register */
};

static inline struct io_exp_setup io_exp_setup_for(bool has_can, bool has_k)
{
	struct io_exp_setup s = {
		.config = (1u << IO_EXP_GNSS_ST) | (1u << IO_EXP_BCKP_ST),
		.output = 0,
	};

	if (has_can) {
		s.config |= 1u << IO_EXP_CAN_ST;
	}
	if (has_k) {
		s.config |= (1u << IO_EXP_K3V3_ST) | (1u << IO_EXP_K12V_ST);
	} else {
		s.output |= 1u << IO_EXP_K12V_ST;
	}
	return s;
}

/* One port's level in a reading of the input register. */
static inline int io_exp_level(uint8_t input, int sense)
{
	return (input >> (sense - IO_EXP_SENSE_BASE)) & 1;
}

#endif
