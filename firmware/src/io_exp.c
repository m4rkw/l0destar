/*
 * TCA6408A I2C expander (v5.0p2): the rail senses (io_exp_core.h).
 *
 * Driven over hw_common's bit-banged I2C like the INA and the accelerometer,
 * not Zephyr's tca6408a GPIO driver: that one needs a Zephyr I2C controller
 * described in the devicetree, and the pins of this bus are bit-banged and set
 * from Kconfig, so it would mean moving all three parts to a TWIM.
 *
 * INT is open drain with a 10K pull-up: from the moment an input differs from
 * what was last read it draws ~330 uA, until the port is read.  Nothing here
 * waits on it.  The rails it watches are switched by this firmware, so there is
 * nothing to learn from the interrupt; io_exp_int_clear() only releases it,
 * before and during the sleep waits (a rail can take a long while to fall after
 * its switch opens).
 */

#include <zephyr/kernel.h>
#include <zephyr/drivers/gpio.h>
#include <zephyr/logging/log.h>

#include "app.h"
#include "hw_common.h"
#include "io_exp.h"
#include "pins.h"

LOG_MODULE_REGISTER(io_exp, CONFIG_APP_LOG_LEVEL);

#define IO_EXP_TRIES 3

static const struct bb_i2c s_bus = {
	.scl_pin = PIN_TWI_SCL,
	.sda_pin = PIN_TWI_SDA,
};

static bool s_ok;

/* Once a boot, whether it was missing at boot or stopped answering later. */
static void fault(void)
{
	static bool alerted;

	if (alerted) {
		return;
	}
	alerted = true;
	LOG_WRN("GPIO expander not responding (I2C 0x%02x): rails not checked",
		TCA6408A_ADDR);
	alert_enqueue("GPIO expander not responding (I2C): rail state not checked",
		      CONFIG_APP_HW_FAULT_PRIORITY);
}

static bool reg_read(uint8_t reg, uint8_t *val)
{
	for (int i = 0; i < IO_EXP_TRIES; i++) {
		if (bb_read_regs(&s_bus, TCA6408A_ADDR, reg, val, 1)) {
			return true;
		}
	}
	return false;
}

static bool reg_write(uint8_t reg, uint8_t val)
{
	for (int i = 0; i < IO_EXP_TRIES; i++) {
		if (bb_write_reg(&s_bus, TCA6408A_ADDR, reg, val)) {
			return true;
		}
	}
	return false;
}

int io_exp_init(struct io_exp_setup setup)
{
	uint8_t config, output, input;

	if (PIN_EXP_INT >= 0) {
		gpio_pin_configure(hw_gpio0, PIN_EXP_INT, GPIO_INPUT);
	}
	bb_init(&s_bus);

	/* The levels before the directions: a port turned into an output
	 * drives whatever the output register holds, all ones after power-up.
	 * Read back, so that a part that is not this one does not pass. */
	if (!reg_write(TCA6408A_REG_OUTPUT, setup.output) ||
	    !reg_write(TCA6408A_REG_POLARITY, 0x00) ||
	    !reg_write(TCA6408A_REG_CONFIG, setup.config) ||
	    !reg_read(TCA6408A_REG_CONFIG, &config) || config != setup.config ||
	    !reg_read(TCA6408A_REG_OUTPUT, &output) || output != setup.output ||
	    !reg_read(TCA6408A_REG_INPUT, &input)) {
		s_ok = false;
		fault();
		return -EIO;
	}
	s_ok = true;
	LOG_INF("GPIO expander ready (TCA6408A 0x%02x): inputs 0x%02x, reading 0x%02x",
		TCA6408A_ADDR, config, input);
	return 0;
}

bool io_exp_ok(void)
{
	return s_ok;
}

int io_exp_get(int sense)
{
	uint8_t input;

	if (!io_exp_sense_is(sense)) {
		return -EINVAL;
	}
	if (!s_ok) {
		return -ENODEV;
	}
	if (!reg_read(TCA6408A_REG_INPUT, &input)) {
		fault();
		return -EIO;
	}
	return io_exp_level(input, sense);
}

void io_exp_int_clear(void)
{
	uint8_t input;

	if (!s_ok) {
		return;
	}
	if (PIN_EXP_INT >= 0 && gpio_pin_get(hw_gpio0, PIN_EXP_INT) != 0) {
		return;		/* idle: nothing to release */
	}
	if (!reg_read(TCA6408A_REG_INPUT, &input)) {
		fault();
		return;
	}
	/* Still low straight after a read, twice: not an input that changed
	 * again, but a line held down. */
	if (PIN_EXP_INT >= 0 && gpio_pin_get(hw_gpio0, PIN_EXP_INT) == 0 &&
	    reg_read(TCA6408A_REG_INPUT, &input) &&
	    gpio_pin_get(hw_gpio0, PIN_EXP_INT) == 0) {
		static bool warned;

		if (!warned) {
			warned = true;
			LOG_WRN("EXP_INT (P0.%d) stays low after a read: ~330 uA",
				PIN_EXP_INT);
		}
	}
}
