#include <zephyr/kernel.h>
#include <zephyr/drivers/gpio.h>
#include <zephyr/logging/log.h>

#include "app.h"
#include "hw_common.h"
#include "hw_domain.h"
#include "pins.h"

LOG_MODULE_REGISTER(hw_power, CONFIG_APP_LOG_LEVEL);

static const struct bb_i2c ina_bus = {
	.scl_pin = PIN_INA_SCL,
	.sda_pin = PIN_INA_SDA
};

#define INA228_ADDR     0x40
#define INA228_ADC_CFG  0x01
#define INA228_ADC_CONT 0xB920
#define INA228_ADC_SHUT 0x0920

/* INA228 and INA238 share the address, manufacturer ID and ADC_CONFIG
 * layout; DEVICE_ID (0x3F) tells them apart (die ID in bits 15:4).  VBUS
 * differs: 20 bits left-justified in 24 at 195.3125 uV (INA228), 16 bits
 * at 3.125 mV (INA238). */
#define INA_DEVICE_ID   0x3F
#define INA_VBUS        0x05
#define INA228_DIE      0x228
#define INA238_DIE      0x238

static bool s_ina238;
static bool s_ident;    /* DEVICE_ID read: s_ina238 is the answer */

static bool s_ok;
static bool s_converting;   /* ADC in continuous mode (hw_power_wake) */

int hw_power_init(void)
{
	bb_init(&ina_bus);
	bb_pin_test(&ina_bus, "INA2x8");
	if (PIN_INA_ALRT >= 0) {
		gpio_pin_configure(hw_gpio0, PIN_INA_ALRT, GPIO_INPUT);
	}
	/* The comparator drives it high and the board's 2.2M holds it low with
	 * no cell: no pull of the nRF's own, which would outweigh the 2.2M. */
	if (PIN_BACKUP_PWR >= 0) {
		gpio_pin_configure(hw_gpio0, PIN_BACKUP_PWR, GPIO_INPUT);
	}
	/* The PCBs sense ignition through a 2N7002 open-drain with an external
	 * 56K pull-up to the always-on 3.3V rail; adding the internal pull-up
	 * would roughly triple the sense current whenever ignition is on.
	 * Without it, the pulsed pull-up starts released: see ignition_read(). */
	if (IS_ENABLED(CONFIG_APP_BOARD_IGN_EXT_PULLUP)) {
		gpio_pin_configure(hw_gpio0, PIN_IGN_SENSE, GPIO_INPUT);
	} else if (IS_ENABLED(CONFIG_APP_IGN_PULSED_PULLUP)) {
		ignition_sense_hold(false);
	} else {
		gpio_pin_configure(hw_gpio0, PIN_IGN_SENSE,
				   GPIO_INPUT | GPIO_PULL_UP);
	}

	if (!bb_write16(&ina_bus, INA228_ADDR, 0x00, 0x8000)) {
		LOG_ERR("INA2x8 reset NACK");
		return -EIO;
	}
	k_msleep(5);

	uint8_t id[2];
	if (!bb_read_regs(&ina_bus, INA228_ADDR, 0x3E, id, 2)) {
		LOG_ERR("INA2x8 MFR_ID NACK");
		return -EIO;
	}
	uint16_t mfr = (id[0] << 8) | id[1];
	if (mfr != 0x5449) {
		LOG_ERR("INA2x8 MFR_ID=0x%04X (expect 0x5449)", mfr);
		return -EIO;
	}
	if (!bb_read_regs(&ina_bus, INA228_ADDR, INA_DEVICE_ID, id, 2)) {
		LOG_ERR("INA DEVICE_ID NACK");
		return -EIO;
	}
	uint16_t die = (uint16_t)((id[0] << 8) | id[1]) >> 4;
	if (die != INA228_DIE && die != INA238_DIE) {
		LOG_ERR("INA DEVICE_ID=0x%02X%02X (expect INA228 or INA238)",
			id[0], id[1]);
		return -EIO;
	}
	s_ina238 = die == INA238_DIE;
	s_ident = true;

	bb_write16(&ina_bus, INA228_ADDR, INA228_ADC_CFG, INA228_ADC_CONT);
	bb_write16(&ina_bus, INA228_ADDR, 0x0B, 0x0000);
	k_msleep(10);

	s_ok = true;
	s_converting = true;
	float v = battery_read_voltage();
	LOG_INF("%s ready — VBUS=%.3f V", s_ina238 ? "INA238" : "INA228",
		(double)v);
	return 0;
}

/* The AUX domain (GPS bias tee; on v2.x also the OBD/aux rails) is
 * reference-counted in hw_domain so subsystem users can't fight the main
 * state machine.  These wrappers hold/release the main state's claim, with
 * all domain-pin park/release sequencing handled inside hw_domain. */
void hw_aux_power_on(void)
{
    hw_domain_request(HW_DOMAIN_AUX, HW_DOMAIN_USER_MAIN);
}

void hw_aux_power_off(void)
{
    hw_domain_release(HW_DOMAIN_AUX, HW_DOMAIN_USER_MAIN);
}

const char *hw_power_part(void)
{
	return !s_ident ? "none" : s_ina238 ? "INA238" : "INA228";
}

bool hw_power_available(void)
{
	return s_ok;
}

int backup_pwr_read(void)
{
	if (PIN_BACKUP_PWR < 0) {
		return -1;
	}
	return gpio_pin_get(hw_gpio0, PIN_BACKUP_PWR) > 0;
}

/* True when the reading says the inline backup module is carrying the rail.
 * See BACKUP_SUPPLY_MIN/MAX in config.h; always false without the module
 * configured, so callers need no #if of their own. */
bool battery_on_backup(float v)
{
	return BACKUP_SUPPLY_MAX > 0.0f && v >= BACKUP_SUPPLY_MIN && v <= BACKUP_SUPPLY_MAX;
}

/* One VBUS read in volts, either chip; false on a NACK. */
static bool ina_vbus_read(float *v)
{
	uint8_t buf[3];

	if (s_ina238) {
		if (!bb_read_regs(&ina_bus, INA228_ADDR, INA_VBUS, buf, 2)) {
			return false;
		}
		/* Two's complement, but the bus input is never negative. */
		int16_t raw = (int16_t)((uint16_t)buf[0] << 8 | buf[1]);

		*v = (float)(raw < 0 ? 0 : raw) * 3.125e-3f;
		return true;
	}
	if (!bb_read_regs(&ina_bus, INA228_ADDR, INA_VBUS, buf, 3)) {
		return false;
	}
	uint32_t raw = ((uint32_t)buf[0] << 16 |
			(uint32_t)buf[1] << 8 | buf[2]) >> 4;

	*v = (float)raw * 195.3125e-6f;
	return true;
}

float battery_read_voltage(void)
{
#if CONFIG_APP_DEBUG_BATTERY_MV > 0
	/* bench override from local.conf */
	return CONFIG_APP_DEBUG_BATTERY_MV / 1000.0f;
#else
	if (!s_ok) return -1.0f;

	/* Average several conversions rather than trust one.  Alternator ripple
	 * reaches the INA228's bus input and a single ~1 ms conversion samples
	 * a point on it, so the average is the steadier figure.  ADC_CONFIG
	 * runs bus and shunt conversions back to back (~1.05 ms each), so
	 * BATTERY_SAMPLE_GAP_MS apart each read sees a fresh conversion, not
	 * the same register contents again.  A NACK drops that sample; the
	 * read only fails outright when none succeeded.
	 *
	 * This averaging was once believed to explain ~12 V readings mid-drive
	 * "on a car with no charging fault".  It does not: those readings are
	 * real.  The ECU sheds the alternator when the battery is topped up and
	 * the rail genuinely sits at 12.2-12.5 V for minutes at a time — see
	 * engine_is_running() in data.c, which is where that is handled.  What
	 * is left here is ordinary ripple rejection, worth a few tens of mV. */
	float sum = 0.0f, lo = 0.0f, hi = 0.0f;
	int   n = 0;

	/* A shut-down INA is started for just this read and shut down again,
	 * so a parked wake pays ~25 ms of conversions, not the whole report. */
	bool was_shut = !s_converting;

	if (was_shut) {
		bb_write16(&ina_bus, INA228_ADDR, INA228_ADC_CFG, INA228_ADC_CONT);
		k_msleep(3);    /* past the first conversion after the start */
	}

	for (int i = 0; i < BATTERY_SAMPLES; i++) {
		if (i > 0) {
			k_msleep(BATTERY_SAMPLE_GAP_MS);
		}
		float v;

		if (!ina_vbus_read(&v)) {
			continue;
		}

		if (n == 0 || v < lo) lo = v;
		if (n == 0 || v > hi) hi = v;
		sum += v;
		n++;
	}
	if (was_shut) {
		bb_write16(&ina_bus, INA228_ADDR, INA228_ADC_CFG, INA228_ADC_SHUT);
	}
	if (n == 0) {
		return -1.0f;
	}

	float avg = sum / (float)n;

	/* Evidence for the noise theory, and a hint that the average itself
	 * may still be pulled down, without spamming the log on a quiet rail. */
	if (hi - lo >= BATTERY_SPREAD_WARN_V) {
		LOG_WRN("VBUS noisy: %.2f..%.2f V across %d samples, using %.2f V",
			(double)lo, (double)hi, n, (double)avg);
	}
	return avg;
#endif
}

/* One bus conversion from a shut-down INA, for the sleep loop's backup-rail
 * poll: the band it looks for is volts away from a car battery, so one
 * conversion does, and it costs a fifth of battery_read_voltage()'s average
 * on every tilt poll.  Leaves the INA shut down. */
float battery_poll_voltage(void)
{
#if CONFIG_APP_DEBUG_BATTERY_MV > 0
	return CONFIG_APP_DEBUG_BATTERY_MV / 1000.0f;
#else
	if (!s_ok) return -1.0f;

	float v;
	bool ok;

	bb_write16(&ina_bus, INA228_ADDR, INA228_ADC_CFG, INA228_ADC_CONT);
	k_msleep(3);    /* past the first bus conversion (~1.05 ms), so not the
			 * value left over from before the shutdown */
	ok = ina_vbus_read(&v);
	if (!s_converting) {
		bb_write16(&ina_bus, INA228_ADDR, INA228_ADC_CFG, INA228_ADC_SHUT);
	}
	return ok ? v : -1.0f;
#endif
}

void hw_power_shutdown(void)
{
	if (!s_ok) return;
	bb_write16(&ina_bus, INA228_ADDR, INA228_ADC_CFG, INA228_ADC_SHUT);
	s_converting = false;
}

void hw_power_wake(void)
{
	if (!s_ok) return;
	bb_write16(&ina_bus, INA228_ADDR, INA228_ADC_CFG, INA228_ADC_CONT);
	s_converting = true;
	k_msleep(2);
}

/* Uptime of the last ignition_read() that found the line on, -1 before any.
 * Every caller is on the main thread. */
static int64_t s_ign_on_ms = -1;

#if IS_ENABLED(CONFIG_APP_DEBUG_NBIOT_TEST)
int64_t g_debug_key_on_ms;
#endif

/* Pulsed pull-up (APP_IGN_PULSED_PULLUP): held while a parked sleep waits
 * for the key, released otherwise.  13K against the pin's few pF settles in
 * well under a microsecond, so the read waits a generous margin. */
#define IGN_PULSE_SETTLE_US 20

static bool s_ign_held;

/* A released pin has its input buffer disconnected and reads 0, which is
 * "ignition ON": one caller releasing the pin between another's pull-up and
 * read would see the key on.  The lock makes pull-up, settle, read and
 * release one step. */
static K_MUTEX_DEFINE(s_ign_lock);

void ignition_sense_hold(bool on)
{
	if (!IS_ENABLED(CONFIG_APP_IGN_PULSED_PULLUP)) {
		return;
	}
	static bool configured;

	k_mutex_lock(&s_ign_lock, K_FOREVER);
	if (!configured || s_ign_held != on) {
		/* the parked loop re-arms every pass */
		configured = true;
		s_ign_held = on;
		gpio_pin_configure(hw_gpio0, PIN_IGN_SENSE,
				   on ? (GPIO_INPUT | GPIO_PULL_UP)
				      : GPIO_DISCONNECTED);
	}
	k_mutex_unlock(&s_ign_lock);
}

static int ign_pin_get(void)
{
	int v;

	if (!IS_ENABLED(CONFIG_APP_IGN_PULSED_PULLUP)) {
		return gpio_pin_get(hw_gpio0, PIN_IGN_SENSE);
	}
	k_mutex_lock(&s_ign_lock, K_FOREVER);
	if (s_ign_held) {
		v = gpio_pin_get(hw_gpio0, PIN_IGN_SENSE);
	} else {
		gpio_pin_configure(hw_gpio0, PIN_IGN_SENSE,
				   GPIO_INPUT | GPIO_PULL_UP);
		k_busy_wait(IGN_PULSE_SETTLE_US);
		v = gpio_pin_get(hw_gpio0, PIN_IGN_SENSE);
		gpio_pin_configure(hw_gpio0, PIN_IGN_SENSE, GPIO_DISCONNECTED);
	}
	k_mutex_unlock(&s_ign_lock);
	return v;
}

int ignition_read(void)
{
	int v;

#if CONFIG_APP_DEBUG_IGNITION >= 0
	/* bench override from local.conf: 0 = ON, 1 = OFF */
	v = CONFIG_APP_DEBUG_IGNITION;
#else
	/* Active-low sense (pulled up): pin low = ignition present = 0 (ON) */
	v = ign_pin_get();
#endif
#if IS_ENABLED(CONFIG_APP_DEBUG_NBIOT_TEST)
	if (g_debug_key_on_ms && k_uptime_get() >= g_debug_key_on_ms) {
		v = 0;
	}
#endif
	if (v == 0) {
		s_ign_on_ms = k_uptime_get();
	}
	return v;
}

/* When anything last saw the ignition on: a key-on wake reads the line, and
 * the record that follows can be built a second later with the line off for
 * the crank — see BATTERY_WARN_SETTLE_S. */
int64_t ignition_last_on_ms(void)
{
	return s_ign_on_ms;
}
