/*
 * Switched power-domain sequencing.
 *
 * Every l0destar PCB gates parts of the circuit behind GPIO-controlled rails
 * (load switches / FETs / buck enables).  Any nRF pin that terminates inside
 * a switched domain must never be driven high while that domain is off: the
 * peripheral's ESD clamps sit at VDD + 0.3 V (MCP2518FD) or VCCA + 0.5 V
 * (TXS0104E), so a high pin backfeeds the dead rail through the clamp
 * diodes.  Pull-ups that live on a switched rail (CAN_INT/CAN_CS 10K,
 * v3.0/v3.1 K_TX/K_RX 10K) float when it is down, so inputs get the nRF
 * internal pulldown while parked.
 *
 * Rules implemented here:
 *   - park  (domain off): every domain pin -> INPUT | PULL_DOWN.  The nRF
 *     sources nothing, floating pull-ups are defeated.
 *   - release (domain on): outputs that idle low (SPI SCK/SDI, L_SEND,
 *     K_SLEEP) -> OUTPUT_LOW; everything else -> INPUT no-pull, letting the
 *     now-powered board pull-ups define the idle level (CS/INT high, K
 *     recessive).
 *   - order: release pins BEFORE raising the enable (inputs float up with
 *     the rail via their pull-ups; low outputs source nothing), park pins
 *     BEFORE dropping the enable.
 *
 * Domains are reference-counted so shared rails (v3.0 OBD feeds both CAN
 * and K-line; AUX feeds GPS bias plus, on v2.x, the OBD circuits) only drop
 * when the last user lets go.  v3.1 splits OBD into independent CAN_EN and
 * K_EN domains, so the unused interface never has to be powered.
 *
 * v3.1 also feeds each rail's actual state back on a sense input, so the
 * enable is no longer taken on trust: hw_domain_request() waits for the
 * sense line(s) before it reports success, and re-parks everything and
 * fails if the rail never appears.  Without that check a failed load switch
 * would leave the drivers bit-banging 3.3 V into an unpowered MCP2518FD or
 * TJA1027T through their clamp diodes — exactly what the parking rules above
 * exist to prevent.
 *
 * v5.0p2 reads the senses through its I2C expander (io_exp.c), with the same
 * rules.  A reading the expander does not give is not a rail failure: the rail
 * goes unchecked, as on a board with no senses, and io_exp raises its own
 * alert.  It also senses the receiver's backup supply, which is checked each
 * time it is switched on.
 *
 * A domain with no signal pins (v3.x AUX: GPS_ENABLE gates only the antenna
 * bias tee) has nothing to protect, so a rail that fails to report up is
 * treated differently: the fault is logged and alerted, but the enable is
 * left asserted and the domain counted as on.  Dropping it would only
 * guarantee no GPS for the session, whereas a late-rising rail or a bad
 * sense divider still gets a working bias tee this way.
 *
 * v4.0's AUX is that rail and more: PP3V3_GNSS also supplies the receiver, so
 * its UART and 1PPS pins end in it, and it is treated like the CAN and K
 * rails above.  The UART is a peripheral and not a GPIO, which a pin
 * still connected to it would keep driving whatever dom_park() says, so a
 * driver that owns one registers hw_domain_notify_set() and is told to let go
 * before the pins are parked.
 */

#include <stdio.h>

#include <zephyr/kernel.h>
#include <zephyr/drivers/gpio.h>
#include <zephyr/logging/log.h>
#include <hal/nrf_gpio.h>
#include <date_time.h>

#include "app.h"
#include "backup_cutoff.h"
#include "backup_log.h"
#include "hw_common.h"
#include "hw_domain.h"
#include "io_exp.h"
#include "pins.h"

LOG_MODULE_REGISTER(hw_domain, CONFIG_APP_LOG_LEVEL);

/* Rail settle after the enable rises: covers the SiP32431 soft-start, the
 * ITS4060 turn-on and the v2.5K/v2.6K LT8609 5V buck start-up. */
#define DOMAIN_SETTLE_MS 15

/* How long a sensed rail is given to reach its expected state.  Coming up is
 * fast (soft-start, tens of microseconds to a few ms).  Going down is much
 * slower: nothing on these rails is actively discharged, so the fall time is
 * set by the load.  PP3V3_CAN is the worst case — 10.2 uF against the parked
 * CAN_CS/CAN_INT pulldowns in series with their 10K pull-ups (~11.5 kOhm once
 * the MCP2518FD and MAX33041 drop out of regulation), i.e. ~130 ms to fall
 * below the sense threshold; PP12V_K is ~100 nF against the 280K sense
 * divider plus the TJA1027T's sleep current, i.e. tens of ms.  Only the
 * up-direction is waited on here; hw_selftest owns the (much slower)
 * check that a disabled rail actually falls. */
#define RAIL_UP_TIMEOUT_MS 50
#define RAIL_POLL_MS       5

enum pin_role {
	ROLE_OUT_LOW,   /* released as OUTPUT_LOW (idle-low outputs) */
	ROLE_IN,        /* released as INPUT no-pull (board pulls define idle) */
};

struct domain_pin {
	int8_t pin;
	uint8_t role;
};

/* A rail-status input and the level it reads while its rail is up.  The 3.3V
 * senses are plain dividers (high = up); PP12V_K is inverted by a 2N7002
 * (low = up), per CONFIG_APP_BOARD_RAIL_ST_12V_ACTIVE_LOW.  The name is the
 * schematic net, so a domain that gates more than one rail (K_EN switches
 * both PP3V3_K and PP12V_K) can say which of them failed. */
struct domain_sense {
	int8_t pin;
	uint8_t up_level;
	const char *name;
};

#define DOMAIN_MAX_PINS 12
#define DOMAIN_MAX_SENSE 2

struct domain {
	int8_t enable_pin;               /* -1 = domain absent on this board */
	uint8_t users;
	uint8_t npins;
	uint8_t nsense;
	bool faulted;                    /* rail failed to come up; alerted once */
	struct domain_pin pins[DOMAIN_MAX_PINS];
	struct domain_sense sense[DOMAIN_MAX_SENSE];
};

static struct domain s_dom[HW_DOMAIN_COUNT];

/* v4.0: the receiver's backup supply (V_BCKP) is a switched rail of its own, with
 * a pulldown on its enable and no signal pins or sense line, so it is not a
 * domain.  s_bckp_on is what the enable is driven to. */
#if IS_ENABLED(CONFIG_APP_GNSS_BACKUP_SUPPLY)
#define BCKP_OFF_HOUR CONFIG_APP_GNSS_BACKUP_OFF_UTC_HOUR
#else
#define BCKP_OFF_HOUR (-1)
#endif
static bool s_bckp_on;

/* Changes of s_bckp_on the server has not been told about yet.  Taken from
 * the record builder's thread, written from the sleep loop and the rail
 * requests, so behind a lock. */
static struct bklog s_bklog;
static struct k_spinlock s_bklog_lock;

static void bklog_note(bool on)
{
	k_spinlock_key_t key = k_spin_lock(&s_bklog_lock);

	bklog_add(&s_bklog, on, k_uptime_get());
	k_spin_unlock(&s_bklog_lock, key);
}

int hw_gnss_backup_report(char *buf, size_t size, int *count)
{
	k_spinlock_key_t key = k_spin_lock(&s_bklog_lock);

	*count = bklog_format(&s_bklog, k_uptime_get(), buf, size);
	k_spin_unlock(&s_bklog_lock, key);
	return *count > 0 ? (int)strlen(buf) : 0;
}

void hw_gnss_backup_reported(int count)
{
	k_spinlock_key_t key = k_spin_lock(&s_bklog_lock);

	bklog_drop(&s_bklog, count);
	k_spin_unlock(&s_bklog_lock, key);
}

/* hold: the server wants the supply dropped (gb=0).  It stays down, and is
 * dropped again each time the receiver's rail lets go, until the next ignition
 * on or the server says otherwise.  The startup fix would otherwise bring it
 * back for the rest of the day.  Not kept across a reset: the server holds
 * the state and says it on every reply. */
static bool s_bckp_hold;

void hw_gnss_backup_hold_clear(void)
{
	s_bckp_hold = false;
}

/* The server's off window (UTC hours), -1 when there is none.  Not kept
 * across a reset: every reply says it. */
static int s_win_from = -1;
static int s_win_to = -1;

void hw_gnss_backup_window(int from_utc, int to_utc)
{
	if (from_utc < 0 || to_utc < 0) {
		from_utc = to_utc = -1;
	}
	s_win_from = from_utc;
	s_win_to = to_utc;
}

/* gx=: what the window and the fixed hour do while on the backup module.
 * Keep the supply on until the server says otherwise.  Not kept across a
 * reset. */
static enum backup_gx_mode s_gx_mode = BACKUP_GX_KEEP;
static int s_gx_from = -1;
static int s_gx_to = -1;

void hw_gnss_backup_gx(int mode, int from_utc, int to_utc)
{
	s_gx_mode = (enum backup_gx_mode)mode;
	s_gx_from = from_utc;
	s_gx_to = to_utc;
}

/* True while the backup module carries the tracker (main.c's s_backup_seen). */
static bool s_on_backup;

void hw_gnss_backup_on_battery(bool on_backup)
{
	s_on_backup = on_backup;
}

/* In the window that applies now (on backup power the gx= rule, else gw=);
 * false without a clock, which holds the supply. */
static bool bckp_window_now(void)
{
	int64_t ms;
	int from = s_win_from, to = s_win_to;

	if (s_on_backup && s_gx_mode == BACKUP_GX_KEEP) {
		return false;
	}
	if (s_on_backup && s_gx_mode == BACKUP_GX_WINDOW) {
		from = s_gx_from;
		to = s_gx_to;
	}
	return from >= 0 && date_time_now(&ms) == 0 &&
	       backup_window_contains(ms / 1000, from, to);
}

bool hw_gnss_backup_is_on(void)
{
	return s_bckp_on;
}

/* True for a rail sense that is on the expander; constant false, and its
 * branches gone, on every other board. */
static inline bool sense_on_exp(int sense)
{
	return IS_ENABLED(CONFIG_APP_BOARD_HAS_IO_EXPANDER) &&
	       io_exp_sense_is(sense);
}

int hw_rail_sense_get(int sense)
{
	if (sense < 0) {
		return -EINVAL;
	}
	if (sense_on_exp(sense)) {
		return io_exp_get(sense);
	}
	return gpio_pin_get(hw_gpio0, sense);
}

bool hw_rail_sense_present(int sense)
{
	return sense >= 0 && (!sense_on_exp(sense) || io_exp_ok());
}

/* The backup supply has no signal pins and no domain, so a sense that says it
 * did not come up is reported and the enable left as it is. */
static bool s_bckp_faulted;

static void bckp_verify(void)
{
	if (PIN_BCKP_RAIL_ST < 0 || !hw_rail_sense_present(PIN_BCKP_RAIL_ST)) {
		return;
	}
	for (int waited = 0;; waited += RAIL_POLL_MS) {
		int v = hw_rail_sense_get(PIN_BCKP_RAIL_ST);

		if (v != 0) {
			if (v > 0) {
				s_bckp_faulted = false;
			}
			return;		/* up, or no reading to judge by */
		}
		if (waited >= RAIL_UP_TIMEOUT_MS) {
			break;
		}
		k_msleep(RAIL_POLL_MS);
	}
	LOG_ERR("PP3V3_GNSS_BCKP did not come up (EN P0.%d)", PIN_GNSS_BCKP_EN);
	if (!s_bckp_faulted) {
		alert_enqueue("RAIL:PP3V3_GNSS_BCKP fail", 1);
		s_bckp_faulted = true;
	}
}

bool hw_gnss_backup_faulted(void)
{
	return s_bckp_faulted;
}

static void bckp_set(bool on)
{
	if (!IS_ENABLED(CONFIG_APP_GNSS_BACKUP_SUPPLY) || PIN_GNSS_BCKP_EN < 0 ||
	    on == s_bckp_on) {
		return;
	}
	gpio_pin_configure(hw_gpio0, PIN_GNSS_BCKP_EN,
			   on ? GPIO_OUTPUT_HIGH : GPIO_OUTPUT_LOW);
	s_bckp_on = on;
	bklog_note(on);
	if (on) {
		bckp_verify();
	}
}

static hw_domain_notify_t s_notify[HW_DOMAIN_COUNT];

static const char *dom_name(enum hw_domain d);

static void dom_add(struct domain *d, int pin, enum pin_role role)
{
	if (pin < 0 || d->npins >= DOMAIN_MAX_PINS) {
		return;
	}
	d->pins[d->npins++] = (struct domain_pin){ (int8_t)pin, (uint8_t)role };
}

static void dom_park(const struct domain *d)
{
	for (int i = 0; i < d->npins; i++) {
		gpio_pin_configure(hw_gpio0, d->pins[i].pin,
				   GPIO_INPUT | GPIO_PULL_DOWN);
	}
}

static void dom_release_pins(const struct domain *d)
{
	for (int i = 0; i < d->npins; i++) {
		gpio_pin_configure(hw_gpio0, d->pins[i].pin,
				   d->pins[i].role == ROLE_OUT_LOW ?
				   GPIO_OUTPUT_LOW : GPIO_INPUT);
	}
}

static void dom_add_sense(struct domain *d, int pin, bool active_low,
			  const char *name)
{
	if (pin < 0 || d->nsense >= DOMAIN_MAX_SENSE) {
		return;
	}
	d->sense[d->nsense++] = (struct domain_sense){ (int8_t)pin,
						       active_low ? 0 : 1,
						       name };
}

/* A rail-status input, if its interface is fitted: attached to the domain
 * and read as an input.  The 3.3V senses are dividers that define both levels
 * themselves, so they get no pull (an internal one would fight the 100K/1M).
 * An inverted sense is a 2N7002's open drain, whose high level is only ever a
 * pull-up, so it gets the nRF's as well as the board's 100K.  Without one a
 * net the board leaves floating reads low, which is "rail present": the v4.0
 * bench's PP12V_K_ST did that with the rail off, and the request path would
 * have taken a dead rail for a live one.  The pull-up costs ~250 uA, and only
 * while the rail is up and the 2N7002 is conducting.
 *
 * If it is not fitted, the pin is left disconnected instead.  The parts that
 * drive a sense line belong to its interface (S7R3/S7R4 for CAN; S7R8/S7R9
 * and S7Q1/S7R7 for the K line), so on a board built with one interface the
 * other's sense lines are bare nets, and a connected input on a bare net
 * floats.  Disconnected draws nothing whatever is fitted.  A low output or
 * the internal pulldown would not: on a board with both interfaces fitted,
 * S7R7 holds PP12V_K_ST at 3.3 V and either would sink ~30 uA from it.
 * Written through the HAL, because GPIO_DISCONNECTED leaves alone a pin
 * the driver has not configured, whatever state it is actually in. */
static void dom_rail_sense(struct domain *d, int pin, bool active_low,
			   const char *name, bool fitted)
{
	if (pin < 0) {
		return;
	}
	if (sense_on_exp(pin)) {
		/* The expander's ports were set up as a whole, an unfitted
		 * interface's among them (io_exp_setup_for()). */
		if (fitted) {
			dom_add_sense(d, pin, active_low, name);
		}
		return;
	}
	if (!fitted) {
		nrf_gpio_cfg_default(NRF_GPIO_PIN_MAP(0, pin));
		return;
	}
	dom_add_sense(d, pin, active_low, name);
	gpio_pin_configure(hw_gpio0, pin,
			   active_low ? GPIO_INPUT | GPIO_PULL_UP : GPIO_INPUT);
}

/* True once every sense line for this domain reads the wanted state. */
static bool dom_rail_at(const struct domain *d, bool up)
{
	for (int i = 0; i < d->nsense; i++) {
		int want = up ? d->sense[i].up_level : !d->sense[i].up_level;
		int got = hw_rail_sense_get(d->sense[i].pin);

		if (got < 0 && sense_on_exp(d->sense[i].pin)) {
			continue;	/* nothing to check against */
		}
		if (got != want) {
			return false;
		}
	}
	return true;
}

/* Names of the sense lines that are NOT at the wanted state, joined with '+'
 * ("PP3V3_K", "PP3V3_K+PP12V_K").  Falls back to the domain name when the
 * domain has no named senses. */
static void dom_fault_names(const struct domain *d, enum hw_domain dom, bool up,
			    char *buf, size_t len)
{
	size_t used = 0;

	buf[0] = '\0';
	for (int i = 0; i < d->nsense; i++) {
		int want = up ? d->sense[i].up_level : !d->sense[i].up_level;

		int got = hw_rail_sense_get(d->sense[i].pin);

		if (got == want || (got < 0 && sense_on_exp(d->sense[i].pin))) {
			continue;
		}
		used += snprintf(buf + used, (used < len) ? len - used : 0,
				 "%s%s", used ? "+" : "", d->sense[i].name);
		if (used >= len) {
			break;
		}
	}
	if (buf[0] == '\0') {
		snprintf(buf, len, "%s", dom_name(dom));
	}
}

static bool dom_wait_rail(const struct domain *d, bool up, int timeout_ms)
{
	if (d->nsense == 0) {
		return true;
	}
	for (int waited = 0;; waited += RAIL_POLL_MS) {
		if (dom_rail_at(d, up)) {
			return true;
		}
		if (waited >= timeout_ms) {
			return false;
		}
		k_msleep(RAIL_POLL_MS);
	}
}

static void dom_add_can_pins(struct domain *d)
{
	dom_add(d, PIN_CAN_SCK, ROLE_OUT_LOW);
	dom_add(d, PIN_CAN_SDI, ROLE_OUT_LOW);
	dom_add(d, PIN_CAN_SDO, ROLE_IN);
	dom_add(d, PIN_CAN_CS,  ROLE_IN);      /* 10K pull-up on the CAN rail */
	dom_add(d, PIN_CAN_INT, ROLE_IN);      /* 10K pull-up on the CAN rail */
}

static void dom_add_kline_pins(struct domain *d)
{
	dom_add(d, PIN_K1_TX,   ROLE_IN);      /* board/shifter pull-ups idle high */
	dom_add(d, PIN_K1_RX,   ROLE_IN);
	dom_add(d, PIN_L_SEND,  ROLE_OUT_LOW); /* gates the L pulldown FET */
	dom_add(d, PIN_L_RECV,  ROLE_IN);
	dom_add(d, PIN_K_SLEEP, ROLE_OUT_LOW); /* TJA1027 stays asleep until used */
}

int hw_domain_init(void)
{
	struct domain *aux = &s_dom[HW_DOMAIN_AUX];
	struct domain *obd = &s_dom[HW_DOMAIN_OBD];
	struct domain *can = &s_dom[HW_DOMAIN_CAN];
	struct domain *k   = &s_dom[HW_DOMAIN_K];

	aux->enable_pin = PIN_AUX_SW;
	obd->enable_pin = PIN_OBD_EN;
	can->enable_pin = PIN_CAN_EN;
	k->enable_pin   = PIN_K_EN;

	if (IS_ENABLED(CONFIG_APP_BOARD_HAS_CAN)) {
		if (IS_ENABLED(CONFIG_APP_BOARD_CAN_ON_AUX)) {
			dom_add_can_pins(aux);
		} else if (IS_ENABLED(CONFIG_APP_BOARD_SPLIT_OBD_DOMAIN)) {
			dom_add_can_pins(can);
		} else if (IS_ENABLED(CONFIG_APP_BOARD_OBD_DOMAIN)) {
			dom_add_can_pins(obd);
		}
	}
	if (IS_ENABLED(CONFIG_APP_BOARD_HAS_KLINE)) {
		if (IS_ENABLED(CONFIG_APP_BOARD_KLINE_ON_AUX)) {
			dom_add_kline_pins(aux);
		} else if (IS_ENABLED(CONFIG_APP_BOARD_KLINE_SHIFT_ON_AUX)) {
			/* Shifter A-side rail is AUX but the pins are only
			 * usable with the K rails up too: gate them on K. */
			dom_add_kline_pins(k);
		} else if (IS_ENABLED(CONFIG_APP_BOARD_SPLIT_OBD_DOMAIN)) {
			dom_add_kline_pins(k);
		} else if (IS_ENABLED(CONFIG_APP_BOARD_OBD_DOMAIN)) {
			dom_add_kline_pins(obd);
		}
	}
	/* v4.0: the external GNSS receiver's UART and 1PPS end in the AUX rail.
	 * TX is released as an input like the others: the receiver's RXD has an
	 * internal pull-up, and the UARTE drives the pin once the driver opens
	 * it, which is after the rail is up. */
	if (IS_ENABLED(CONFIG_APP_BOARD_HAS_EXT_GNSS)) {
		dom_add(aux, PIN_GNSS_TX,        ROLE_IN);
		dom_add(aux, PIN_GNSS_RX,        ROLE_IN);
		dom_add(aux, PIN_GNSS_TIMEPULSE, ROLE_IN);
	}

	/* Everything starts parked with the enables low. */
	for (int i = 0; i < HW_DOMAIN_COUNT; i++) {
		struct domain *d = &s_dom[i];
		d->users = 0;
		dom_park(d);
		if (d->enable_pin >= 0) {
			gpio_pin_configure(hw_gpio0, d->enable_pin,
					   GPIO_OUTPUT_LOW);
		}
	}

#ifdef CONFIG_APP_BOARD_HAS_IO_EXPANDER
	/* Before anything reads a sense, the backup supply's among them. */
	(void)io_exp_init(io_exp_setup_for(IS_ENABLED(CONFIG_APP_BOARD_HAS_CAN),
					   IS_ENABLED(CONFIG_APP_BOARD_HAS_KLINE)));
#endif
#ifndef CONFIG_APP_BOARD_HAS_IO_EXPANDER
	/* The backup supply's sense on a pin (v5.0p3): an input from the start. */
	if (PIN_BCKP_RAIL_ST >= 0) {
		gpio_pin_configure(hw_gpio0, PIN_BCKP_RAIL_ST, GPIO_INPUT);
	}
#endif

	/* v4.0: the backup supply is up from boot, through sleep, until
	 * APP_GNSS_BACKUP_OFF_UTC_HOUR if that is set, and comes back with the
	 * receiver's rail: it is what lets the receiver hot-start
	 * (APP_GNSS_BACKUP_SUPPLY). */
	if (IS_ENABLED(CONFIG_APP_BOARD_HAS_EXT_GNSS) && PIN_GNSS_BCKP_EN >= 0) {
		/* Up from boot; a server that wants it dropped says so in its
		 * first reply (hw_gnss_backup_want()). */
		s_bckp_on = IS_ENABLED(CONFIG_APP_GNSS_BACKUP_SUPPLY);
		gpio_pin_configure(hw_gpio0, PIN_GNSS_BCKP_EN,
				   s_bckp_on ? GPIO_OUTPUT_HIGH : GPIO_OUTPUT_LOW);
		/* Not noted: coming up is not a change, and the server holds the
		 * state.  A note here read as "it is on" and overrode a server
		 * that wanted it off. */
		if (s_bckp_on) {
			bckp_verify();
		}
	}

	/* Rail-sense inputs (v3.1+): always-on status from the load switches.
	 * Attaching them to their domains is what lets hw_domain_request()
	 * verify the rail instead of assuming the enable worked.  Only the
	 * fitted interfaces' senses are inputs; see dom_rail_sense(). */
	if (IS_ENABLED(CONFIG_APP_BOARD_HAS_RAIL_SENSE)) {
		const bool inv_12v =
			IS_ENABLED(CONFIG_APP_BOARD_RAIL_ST_12V_ACTIVE_LOW);
		const bool has_can = IS_ENABLED(CONFIG_APP_BOARD_HAS_CAN);
		const bool has_k = IS_ENABLED(CONFIG_APP_BOARD_HAS_KLINE);

		dom_rail_sense(aux, PIN_GPS_RAIL_ST,  false,   GPS_RAIL_NAME,
			       true);
		dom_rail_sense(can, PIN_CAN_RAIL_ST,  false,   "PP3V3_CAN",
			       has_can);
		dom_rail_sense(k,   PIN_K3V3_RAIL_ST, false,   "PP3V3_K",
			       has_k);
		dom_rail_sense(k,   PIN_K12V_RAIL_ST, inv_12v, "PP12V_K",
			       has_k);
	}

	/* AIO inputs (v2.1): external 100K/10K dividers define the level. */
	static const int8_t aio[] = { PIN_AIO1, PIN_AIO2, PIN_AIO3,
				      PIN_AIO4, PIN_AIO5, PIN_AIO6 };
	for (int i = 0; i < (int)ARRAY_SIZE(aio); i++) {
		if (aio[i] >= 0) {
			gpio_pin_configure(hw_gpio0, aio[i], GPIO_INPUT);
		}
	}

	return 0;
}

static const char *dom_name(enum hw_domain d)
{
	switch (d) {
	case HW_DOMAIN_AUX: return "AUX";
	case HW_DOMAIN_OBD: return "OBD";
	case HW_DOMAIN_CAN: return "CAN";
	case HW_DOMAIN_K:   return "K";
	default:            return "?";
	}
}

int hw_domain_request(enum hw_domain dom, uint8_t user)
{
	struct domain *d = &s_dom[dom];
	const bool first = (d->users == 0);

	if (d->enable_pin < 0) {
		return 0;
	}
	if (d->users & user) {
		return 0;
	}
	if (d->users == 0) {
		if (dom == HW_DOMAIN_AUX) {
			if (!bckp_window_now()) {
				bckp_set(true);	/* V_BCKP is up before the receiver's VCC */
			}
		}
		dom_release_pins(d);
		gpio_pin_configure(hw_gpio0, d->enable_pin, GPIO_OUTPUT_HIGH);
		k_msleep(DOMAIN_SETTLE_MS);

		if (!dom_wait_rail(d, true, RAIL_UP_TIMEOUT_MS)) {
			char bad[32];

			dom_fault_names(d, dom, true, bad, sizeof(bad));
			LOG_ERR("%s domain: %s did not come up (EN P0.%d)",
				dom_name(dom), bad, d->enable_pin);
			if (!d->faulted) {
				char msg[48];
				snprintf(msg, sizeof(msg),
					 "RAIL:%s fail", bad);
				alert_enqueue(msg, 1);
				d->faulted = true;
			}
			if (d->npins > 0) {
				/* Load-switch or rail fault: back out
				 * completely so nothing drives into the dead
				 * rail. */
				dom_park(d);
				gpio_pin_configure(hw_gpio0, d->enable_pin,
						   GPIO_OUTPUT_LOW);
				return -EIO;
			}
			/* No signal pins terminate in this domain (v3.x GPS
			 * bias tee), so there is nothing a dead rail can be
			 * backfed through.  Leave the enable high: a rail that
			 * comes up late, or a sense line that is lying, still
			 * gets a working bias tee. */
			LOG_WRN("%s domain left enabled despite %s fault",
				dom_name(dom), bad);
		} else {
			d->faulted = false;
			LOG_INF("%s domain on (P0.%d)", dom_name(dom),
				d->enable_pin);
		}
	}
	d->users |= user;
	if (first && s_notify[dom]) {
		s_notify[dom](true);
	}
	return 0;
}

void hw_domain_release(enum hw_domain dom, uint8_t user)
{
	struct domain *d = &s_dom[dom];

	if (d->enable_pin < 0 || !(d->users & user)) {
		return;
	}
	d->users &= ~user;
	if (d->users != 0) {
		return;
	}

	if (s_notify[dom]) {
		s_notify[dom](false);
	}
	dom_park(d);
	/* v2.5K/v2.6K: the K-line pins' A-side rail is AUX — make sure they
	 * are parked whenever AUX drops, even if the K domain bookkeeping
	 * was skipped. */
	if (dom == HW_DOMAIN_AUX &&
	    IS_ENABLED(CONFIG_APP_BOARD_KLINE_SHIFT_ON_AUX)) {
		dom_park(&s_dom[HW_DOMAIN_K]);
	}
	gpio_pin_configure(hw_gpio0, d->enable_pin, GPIO_OUTPUT_LOW);
	LOG_INF("%s domain off (P0.%d)", dom_name(dom), d->enable_pin);
}

void hw_domain_all_off(void)
{
	/* From the last domain down: the others' level shifting may hang off
	 * AUX, the first. */
	for (int i = HW_DOMAIN_COUNT - 1; i >= 0; i--) {
		for (unsigned int user = 1; user <= 0x80; user <<= 1) {
			hw_domain_release((enum hw_domain)i, (uint8_t)user);
		}
	}
}

bool hw_domain_is_on(enum hw_domain dom)
{
	return s_dom[dom].enable_pin >= 0 && s_dom[dom].users != 0;
}

bool hw_domain_fitted(enum hw_domain dom)
{
	return s_dom[dom].enable_pin >= 0;
}

const char *hw_domain_name(enum hw_domain dom)
{
	return dom_name(dom);
}

bool hw_domain_faulted(enum hw_domain dom)
{
	return s_dom[dom].enable_pin >= 0 && s_dom[dom].faulted;
}

void hw_domain_notify_set(enum hw_domain dom, hw_domain_notify_t cb)
{
	s_notify[dom] = cb;
	if (cb && s_dom[dom].enable_pin >= 0 && s_dom[dom].users != 0) {
		cb(true);
	}
}

void hw_gnss_backup_key_on(void)
{
	s_bckp_hold = false;
	bckp_set(true);
}

void hw_gnss_backup_cutoff(int sleep_s, bool on_backup)
{
	int64_t ms;

	if (s_bckp_hold && s_bckp_on && !hw_domain_is_on(HW_DOMAIN_AUX)) {
		bckp_set(false);	/* the startup fix is done */
		return;
	}
	if ((BCKP_OFF_HOUR < 0 && s_win_from < 0 &&
	     !(on_backup && s_gx_mode == BACKUP_GX_WINDOW)) || !s_bckp_on ||
	    hw_domain_is_on(HW_DOMAIN_AUX) || date_time_now(&ms) != 0) {
		return;		/* nothing to drop, or no clock to judge by */
	}
	/* In the window, or about to enter it (the unit is not woken for the
	 * start), or at the fixed hour; on the backup module the gx= rule
	 * decides which of them count. */
	if (backup_drop_due(s_gx_mode, s_gx_from, s_gx_to, s_win_from, s_win_to,
			    BCKP_OFF_HOUR, on_backup, ms / 1000, sleep_s)) {
		bckp_set(false);
	}
}

void hw_gnss_backup_drop(void)
{
	if (!hw_domain_is_on(HW_DOMAIN_AUX)) {
		bckp_set(false);
	}
}

/* The server's word on the supply.  True when it changed what the unit does:
 * dropped now (or as soon as the receiver is done), or supplied again. */
bool hw_gnss_backup_want(bool on)
{
	bool was_on = s_bckp_on;
	bool was_hold = s_bckp_hold;

	if (!IS_ENABLED(CONFIG_APP_GNSS_BACKUP_SUPPLY) || PIN_GNSS_BCKP_EN < 0) {
		return false;
	}
	s_bckp_hold = !on;
	if (on) {
		/* On backup power a supply that was dropped is not raised ahead
		 * of need: it comes up with the receiver's rail. */
		if (!s_on_backup) {
			bckp_set(true);
		}
	} else if (!hw_domain_is_on(HW_DOMAIN_AUX)) {
		bckp_set(false);
	}
	return was_on != s_bckp_on || was_hold != s_bckp_hold;
}

bool hw_gnss_backup_wanted(void)
{
	return !s_bckp_hold;
}
