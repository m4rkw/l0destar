/*
 * Main entry + state machine.  Full port from firmware.ino including sleep
 * states, movement detection, coast-to-stop, and network error recovery.
 *
 * States:
 *   IDLE            — poll ignition/voltage, decide when to send
 *   GPS_COLLECT     — get fix, buffer a record
 *   SEND            — transmit telemetry, process response, transition
 *   IGNITION_SLEEP  — ignition ON but engine OFF; periodic sends, watch for
 *                     engine start or ignition off
 *   SLEEP           — ignition OFF; low-power loop with timer/accel/ign wake
 */

#include <string.h>
#include <stdio.h>
#include <zephyr/kernel.h>
#include <zephyr/drivers/gpio.h>
#include <zephyr/dt-bindings/gpio/nordic-nrf-gpio.h>
#include <zephyr/logging/log.h>
#include <zephyr/logging/log_ctrl.h>
#include <zephyr/pm/device.h>
#include <zephyr/sys/poweroff.h>
#include <hal/nrf_gpio.h>
#include <modem/nrf_modem_lib.h>

#include "app.h"
#include "hw_common.h"
#include "hw_domain.h"
#include "pins.h"
#include "install.h"
#include "disable_core.h"
#include <limits.h>
#include "parked_retry_core.h"
#include "stream_batch.h"
#include "fix_search.h"
#include "backup_pwr.h"
#include "io_exp.h"
#if IS_ENABLED(CONFIG_APP_BOARD_HAS_EXTIO)
#include "extio.h"
#endif
#include "smart_power.h"
#include "tow_wake.h"
#if IS_ENABLED(CONFIG_APP_BOARD_HAS_EXT_FLASH)
#include "extflash.h"
#endif

LOG_MODULE_REGISTER(main, CONFIG_APP_LOG_LEVEL);

/* The PSM timers only exist in Kconfig while APP_PSM_SLEEP is on.  The code
 * that reads them is behind IS_ENABLED(), which drops the branch but still
 * compiles it, so they need a value either way. */
#ifndef CONFIG_APP_PSM_ACTIVE_S
#define CONFIG_APP_PSM_ACTIVE_S 0
#endif
#ifndef CONFIG_APP_PSM_SLEEP_GRACE_S
#define CONFIG_APP_PSM_SLEEP_GRACE_S 0
#endif

/* -- shared state used across modules (declared in app.h) ------------------ */
char     pending_server_cmd[128];
bool     read_udp_response;
bool     power_reboot;

int      gsm_send_failures;
bool     network_ready;
bool     use_cached_gps;
bool     powered_on = true;
char     ignition;
int8_t   previous_ignition = -1;
/* The last exit from sleep was the ignition line.  IDLE clears it once the
 * key is confirmed on, or reports once and sleeps if the key is already off
 * again (a short key cycle) — see the ignition-off branch there. */
static bool s_key_wake;
/* The sleep loop found the backup module taking over — by its ignition pulse
 * or by the rail poll, see do_sleep.  data.c reads and clears it. */
bool     backup_woke;
/* The sleep loop has reported the module carrying the rail, so the rail poll
 * does not report it again every pass.  Cleared by a poll that finds the rail
 * back above the band. */
static bool s_backup_seen;
bool     engine_running;
float    battery_v;
struct wake_report wake_pending;

/* -- state machine --------------------------------------------------------- */
enum main_state {
    STATE_IDLE,
    STATE_GPS_COLLECT,
    STATE_SEND,
    STATE_IGNITION_SLEEP,
    STATE_SLEEP,
};

static enum main_state s_state = STATE_IDLE;
static int64_t s_last_send_ms;
static int     s_buffered_records;
/* When a server reply was last read.  While moving, sends normally do not
 * wait for one; this is what bounds how long a setting changed on the
 * server (interval) takes to reach a driving device. */
static int64_t s_last_resp_ms;

/* -- ignition wake interrupt ----------------------------------------------- */
static K_SEM_DEFINE(s_wake_sem, 0, 1);
static struct gpio_callback s_ign_cb;
static bool s_ign_cb_installed;
/* Latched by ign_isr.  The pin level is not enough on its own: the backup
 * module's wake pulse (CONFIG_APP_BACKUP_SUPPLY) holds the line for only
 * ~0.4 s, so by the time the loop's debounce re-reads it the level is gone. */
static atomic_t s_ign_int_flag;
/* k_uptime_get_32() when ign_isr fired: where the pulse began, for timing
 * how long the line stays on. */
static atomic_t s_ign_int_ms;

/* The sleep loop owes a report the moment the modem registers (resend_owed
 * in do_sleep).  Registration used to be noticed only by the loop's own
 * poll, every RESEND_POLL_S: on 2026-09-27 the network was back at 11:50:54
 * and the ignition-off report went at 11:51:32.  Now the LTE handler ends
 * the wait as registration lands. */
static atomic_t s_report_owed;

static void report_owed_set(bool *owed, bool on)
{
    *owed = on;
    atomic_set(&s_report_owed, on ? 1 : 0);
}

/* From the LTE event handler's thread: only signal. */
static void on_registered(void)
{
    if (atomic_get(&s_report_owed)) {
        k_sem_give(&s_wake_sem);
    }
}

static void ign_isr(const struct device *dev, struct gpio_callback *cb,
                    uint32_t pins)
{
    /* Level trigger: nrfx re-arms the sense after every callback for as
     * long as the pin holds the level, so left armed this would fire
     * back-to-back and starve the sleep loop.  Disarm here; the loop
     * re-arms before each wait. */
    gpio_pin_interrupt_configure(dev, PIN_IGN_SENSE, GPIO_INT_DISABLE);
    atomic_set(&s_ign_int_ms, (atomic_val_t)k_uptime_get_32());
    atomic_set(&s_ign_int_flag, 1);
    k_sem_give(&s_wake_sem);
}

static void ign_irq_arm(gpio_flags_t level)
{
    if (!s_ign_cb_installed) {
        gpio_init_callback(&s_ign_cb, ign_isr, BIT(PIN_IGN_SENSE));
        gpio_add_callback(hw_gpio0, &s_ign_cb);
        s_ign_cb_installed = true;
    }
    /* Level, not edge.  An edge trigger takes a GPIOTE IN channel, which
     * keeps the pin-detect logic clocked for the whole sleep (~20-45 uA on
     * the SiP per Nordic); a level trigger goes through the PORT/sense
     * path, which costs nothing.  One direction is enough: a parked
     * sleep waits for the sense pin going low (ignition present), a key-on
     * sleep for it going high.  The awake
     * side polls ignition and is untouched by this. */
    gpio_pin_interrupt_configure(hw_gpio0, PIN_IGN_SENSE, level);
}

/* With the pulsed pull-up the wait for the key holds it on: the sense FET is
 * off until the key comes, so it draws nothing. */
static void ign_irq_enable(void)
{
    ignition_sense_hold(true);
    ign_irq_arm(GPIO_INT_LEVEL_LOW);
}

static void ign_irq_disable(void)
{
    gpio_pin_interrupt_configure(hw_gpio0, PIN_IGN_SENSE, GPIO_INT_DISABLE);
    ignition_sense_hold(false);
}

/* -- backup power signal (v5.0p2, BACKUP_PWR) ------------------------------- */
/* On the board that has it, a change of the signal wakes the sleeping unit,
 * which then reads the rail to see what happened (backup_pwr.h).  The inline
 * module has no such signal and wakes it with a pulse on the ignition line. */
#define HAS_BACKUP_PWR (PIN_BACKUP_PWR >= 0)
/* What backup_cut_confirm() was woken by, for its log lines. */
#define BACKUP_CUE (HAS_BACKUP_PWR ? "BACKUP_PWR rose" : "the pulse")

#if PIN_BACKUP_PWR >= 0
static struct gpio_callback s_bkp_cb;
static bool s_bkp_cb_installed;
static struct bkp_pwr s_bkp;

static void bkp_isr(const struct device *dev, struct gpio_callback *cb,
                    uint32_t pins)
{
    /* A level trigger, so disarmed here: see ign_isr.  The loop reads the
     * level itself, so there is nothing to latch. */
    gpio_pin_interrupt_configure(dev, PIN_BACKUP_PWR, GPIO_INT_DISABLE);
    k_sem_give(&s_wake_sem);
}

static void bkp_irq_disable(void)
{
    gpio_pin_interrupt_configure(hw_gpio0, PIN_BACKUP_PWR, GPIO_INT_DISABLE);
}

/* Wait for the signal to leave the level last acted on; fires at once if it
 * already has.  Level, not edge, for the sleep current (see ign_irq_arm). */
static void bkp_irq_arm(void)
{
    if (!s_bkp_cb_installed) {
        gpio_init_callback(&s_bkp_cb, bkp_isr, BIT(PIN_BACKUP_PWR));
        gpio_add_callback(hw_gpio0, &s_bkp_cb);
        s_bkp_cb_installed = true;
    }
    if (!bkp_pwr_watched(&s_bkp, k_uptime_get())) {
        bkp_irq_disable();
        return;
    }
    gpio_pin_interrupt_configure(hw_gpio0, PIN_BACKUP_PWR,
                                 s_bkp.handled ? GPIO_INT_LEVEL_LOW
                                               : GPIO_INT_LEVEL_HIGH);
}

static void bkp_sleep_start(void)
{
    bkp_pwr_start(&s_bkp, s_backup_seen);
}

static int bkp_sleep_s(int secs)
{
    return bkp_pwr_wait_s(&s_bkp, k_uptime_get(), secs);
}

/* A change the sleep loop has not acted on yet.  The rail may be on its way
 * between the car's level and the cell's, which reads as a flat battery. */
static bool bkp_changed(void)
{
    return bkp_pwr_pending(&s_bkp, backup_pwr_read() == 1, k_uptime_get());
}
#else
static inline void bkp_irq_disable(void) {}
static inline void bkp_irq_arm(void) {}
static inline void bkp_sleep_start(void) {}
static inline int bkp_sleep_s(int secs) { return secs; }
static inline bool bkp_changed(void) { return false; }
#endif

/* -- console suspend across the sleep wait ---------------------------------- */
/* An enabled UARTE holds the HF clock even with no traffic (~600-900 uA at
 * 3.3 V — the bulk of the parked board's input draw).  The console is
 * suspended only for the blocking wait in do_sleep(), so everything logged
 * while awake still reaches the port.  A message logged mid-wait is dropped
 * harmlessly: with the device suspended the driver's tx path is a no-op.
 *
 * A quiet sleep pass (a tilt poll that finds nothing) runs with the console
 * still suspended — see the quiet test in do_sleep().  Both calls are no-ops
 * in the state they would set, so console_resume() can be dropped in front
 * of any branch that logs without tracking whether it already ran. */
#if DT_HAS_CHOSEN(zephyr_console)
static const struct device *const s_console_dev =
    DEVICE_DT_GET_OR_NULL(DT_CHOSEN(zephyr_console));
#else
static const struct device *const s_console_dev = NULL;
#endif
static bool s_console_on = true;

void console_suspend(void)
{
    if (!s_console_on || s_console_dev == NULL ||
        !device_is_ready(s_console_dev)) {
        return;
    }

    /* Bounded drain of the deferred log queue so the tail isn't lost. */
    for (int i = 0; i < 40 && log_data_pending(); i++) {
        k_msleep(5);
    }
    k_msleep(2);

    int err = pm_device_action_run(s_console_dev, PM_DEVICE_ACTION_SUSPEND);
    if (err && err != -EALREADY) {
        static bool s_warned;
        if (!s_warned) {
            s_warned = true;
            LOG_WRN("console suspend failed (%d)", err);
        }
        return;
    }
    s_console_on = false;
}

void console_resume(void)
{
    if (s_console_on || s_console_dev == NULL ||
        !device_is_ready(s_console_dev)) {
        return;
    }
    (void)pm_device_action_run(s_console_dev, PM_DEVICE_ACTION_RESUME);
    s_console_on = true;
}

/* -- accelerometer wake interrupt ------------------------------------------ */
static struct gpio_callback s_accel_cb;
static bool s_accel_cb_installed;
static atomic_t s_accel_int_flag;
/* True while the sleep-side level trigger is armed on INT1.  The ISR must
 * disarm a level trigger (see ign_isr) but must leave the awake-side edge
 * trigger alone, or the second impact of a drive would never be seen. */
static atomic_t s_accel_level_armed;

static void accel_isr(const struct device *dev, struct gpio_callback *cb,
                      uint32_t pins)
{
    /* Same as ign_isr: the sleep-side trigger is a level, so disarm before
     * nrfx can re-arm it.  The awake-side crash trigger is an edge and
     * stays armed. */
    if (atomic_get(&s_accel_level_armed)) {
        gpio_pin_interrupt_configure(dev, PIN_ACC_INT1, GPIO_INT_DISABLE);
    }
    atomic_set(&s_accel_int_flag, 1);
    k_sem_give(&s_wake_sem);
}

static void accel_cb_install(void)
{
    if (!s_accel_cb_installed) {
        gpio_pin_configure(hw_gpio0, PIN_ACC_INT1, GPIO_INPUT);
        gpio_init_callback(&s_accel_cb, accel_isr, BIT(PIN_ACC_INT1));
        gpio_add_callback(hw_gpio0, &s_accel_cb);
        s_accel_cb_installed = true;
    }
}

/* -- slow tilt in the IMU (APP_TOW_IMU_WAKE, see tow_wake.h) --------------- */
static bool s_tow_alerted;          /* a tow alert is latched */
static struct tow_wake s_tow;
static bool s_tow_abs;              /* the absolute comparator is armed */
static bool s_tow_new_ref;          /* take the reference at the next arm */

/* The parked stay as intelligent power saving sees it (smart_power.h). */
static struct smart_power s_smart;

/* Straight after accel_enable_wake_int(), which leaves the high-pass wake:
 * switches to the absolute one if the unit is where its comparator is quiet.
 * The attitude read here is also the check, on every pass that re-arms, that
 * an IMU which lost its set-up has not let the unit be lifted unseen.  The
 * threshold follows the tow angle, which the server can change. */
static void tow_wake_arm(void)
{
    int ref[3], now[3];

    if (accel_tilt_ref(ref) != 0) return;

    int ths = tow_wake_ths(ref, TOW_TILT_DEG);

    if (ths == 0 || accel_read(&now[0], &now[1], &now[2]) != 0) return;

    int8_t ofs[3] = { tow_wake_ofs(ref[0]), tow_wake_ofs(ref[1]),
                      tow_wake_ofs(ref[2]) };

    if (!tow_wake_centred(&s_tow, s_tow_alerted, now, ofs, ths)) return;
    s_tow_abs = accel_wake_absolute(ofs, ths) == 0;
}

static void accel_irq_enable(void)
{
    s_tow_abs = false;
    if (!accel_available()) return;
    accel_cb_install();
    /* A wake that came in while the pass was busy is dropped below, but the
     * unit still moved.  Read before the set-up, whose own spurious wake is
     * not movement. */
    if (atomic_get(&s_accel_int_flag)) {
        smart_power_moved(&s_smart);
    }
    accel_enable_wake_int();
    if (IS_ENABLED(CONFIG_APP_TOW_IMU_WAKE)) {
        if (s_tow_new_ref) {
            s_tow_new_ref = false;
            accel_snapshot_tilt_ref();
        }
        tow_wake_arm();
    }
    /* Drop anything latched before this arming — a stale flag from the awake
     * path, or the FS/ODR step that fires a spurious wake ~26 ms into
     * accel_enable_wake_int() — so the first sleep iteration doesn't confirm
     * a phantom.  Cleared before the GPIO interrupt is armed, never after,
     * or a real edge arriving here would be swallowed. */
    atomic_clear(&s_accel_int_flag);
    /* Level trigger for the same reason as the ignition wake: no GPIOTE IN
     * channel held for the whole sleep.  INT1 is an active-high pulse that
     * idles low, so level-high is the same event as the rising edge. */
    atomic_set(&s_accel_level_armed, 1);
    gpio_pin_interrupt_configure(hw_gpio0, PIN_ACC_INT1, GPIO_INT_LEVEL_HIGH);
}

static void accel_irq_disable(void)
{
    s_tow_abs = false;
    if (!accel_available()) return;
    atomic_clear(&s_accel_level_armed);
    gpio_pin_interrupt_configure(hw_gpio0, PIN_ACC_INT1, GPIO_INT_DISABLE);
    accel_disable_wake_int();
}

/* The parked unit's wake at the attitude it is at now: the movement baseline,
 * the tow reference and the interrupt.  With APP_TOW_IMU_WAKE the reference
 * waits for the sleep configuration, so accel_irq_enable() takes it. */
static void sleep_accel_start(void)
{
    accel_read_baseline();
    if (IS_ENABLED(CONFIG_APP_TOW_IMU_WAKE)) {
        s_tow = (struct tow_wake){ 0 };
        s_tow_new_ref = true;
    } else {
        accel_snapshot_tilt_ref();
    }
    accel_irq_enable();
}

/* -- crash (impact) interrupt while awake ----------------------------------- */
static void crash_irq_enable(void)
{
    if (!accel_available()) return;
    accel_cb_install();
    atomic_clear(&s_accel_level_armed);
    atomic_clear(&s_accel_int_flag);
    accel_fifo_enable();
    accel_crash_int_enable(CRASH_THRESHOLD_MG);
    gpio_pin_interrupt_configure(hw_gpio0, PIN_ACC_INT1,
                                 GPIO_INT_EDGE_TO_ACTIVE);
}

static void crash_irq_disable(void)
{
    if (!accel_available()) return;
    gpio_pin_interrupt_configure(hw_gpio0, PIN_ACC_INT1, GPIO_INT_DISABLE);
    accel_crash_int_disable();
    accel_fifo_disable();
}

/* -- accelerometer alert priority backoff ----------------------------------
 *
 * Impact, tilt/tow and movement all raise the same high-priority alert, and
 * one physical event routinely trips several of them: opening the glovebox a
 * tracker lives in produces a movement alert, then a tilt alert, then another
 * movement alert.  Waking someone once for that is useful.  Waking them four
 * times teaches them to ignore the alerts entirely, which is worse than not
 * sending any.
 *
 * So the first alert goes out at full priority and opens a window.  Anything
 * inside the window is reported at APP_ACCEL_ALERT_BACKOFF_PRIORITY instead:
 * still sent, still logged, still in the history — just not urgent.
 *
 * The window is fixed rather than sliding.  Once it expires the next event is
 * urgent again, so sustained interference keeps producing high-priority
 * alerts at one per window, rather than being silenced indefinitely by its
 * own persistence.
 */
static int64_t s_accel_alert_window_end;

static int accel_alert_priority(void)
{
    if (ACCEL_ALERT_BACKOFF_S <= 0) {
        return ACCEL_ALERT_PRIORITY;          /* backoff disabled */
    }

    int64_t now = k_uptime_get();

    if (s_accel_alert_window_end && now < s_accel_alert_window_end) {
        LOG_INF("accel alert downgraded to priority %d (%lld s of backoff left)",
                ACCEL_ALERT_BACKOFF_PRIORITY,
                (s_accel_alert_window_end - now) / 1000);
        return ACCEL_ALERT_BACKOFF_PRIORITY;
    }

    s_accel_alert_window_end = now + (int64_t)ACCEL_ALERT_BACKOFF_S * 1000;
    return ACCEL_ALERT_PRIORITY;
}

/* Called from the awake loops.  The FIFO ring holds ~7 s of accel+gyro,
 * and nothing else drains it while the interrupt flag is up (see
 * dr_fifo_service()), so the impact profile is intact even with loop-cadence
 * latency. */
static void crash_check(void)
{
    if (!atomic_clear(&s_accel_int_flag)) return;

    uint8_t src = 0;
    accel_read_wake_src(&src);

    struct accel_impact imp;
    char msg[120];
    if (accel_fifo_drain_impact(&imp) == 0 && imp.samples > 0) {
        snprintf(msg, sizeof(msg),
                 "impact %d.%02dg x=%d y=%d z=%d gyr=%d.%ddps dur=%dms spd=%.1f",
                 imp.peak_mg / 1000, (imp.peak_mg % 1000) / 10,
                 imp.pax, imp.pay, imp.paz,
                 imp.peak_gyro_dps10 / 10, imp.peak_gyro_dps10 % 10,
                 imp.over_ms, (double)g_gnss.speed_kmh);
    } else {
        int ax, ay, az;
        accel_read(&ax, &ay, &az);
        snprintf(msg, sizeof(msg),
                 "impact: >%d.%dg (src=0x%02x) now=%d/%d/%dmg spd=%.1f",
                 CRASH_THRESHOLD_MG / 1000, (CRASH_THRESHOLD_MG % 1000) / 100,
                 src, ax, ay, az, (double)g_gnss.speed_kmh);
    }
    LOG_WRN("%s", msg);
    data_impact_note();
    alert_enqueue(msg, accel_alert_priority());
    alert_send();
}

#if IS_ENABLED(CONFIG_APP_DEAD_RECKONING)
/* The FIFO into the dead reckoning.  Not with an impact waiting for
 * crash_check(): its profile is in the FIFO, and the FIFO gives each sample
 * once.  The impact drain feeds the dead reckoning as well, so waiting for
 * it loses nothing.  Not with the key off either: no drive to fill in. */
void dr_fifo_service(void)
{
    if (ignition == 0 && !atomic_get(&s_accel_int_flag)) {
        (void)accel_fifo_service();
    }
}
#endif

#if IS_ENABLED(CONFIG_APP_KLINE_TELEMETRY) || \
    IS_ENABLED(CONFIG_APP_DEAD_RECKONING)
/* gnss_collect()'s tick: about once a second while it waits for a fix. */
static void fix_wait_tick(void)
{
#if IS_ENABLED(CONFIG_APP_KLINE_TELEMETRY)
    obd_sample_tick();
#endif
    dr_fifo_service();
}
#endif

/* -- coast-to-stop --------------------------------------------------------- */
static bool s_coasting;
static int  s_coast_iters;

/* -- drive stream (APP_DRIVE_STREAM) -----------------------------------------
 *
 * The built-in receiver shares its antenna with LTE, which is why a drive is
 * batched and every send is released at once.  The external one has an
 * antenna of its own, so while the engine runs each record is sent as it is
 * built, as fast as it can (or one every APP_DRIVE_STREAM_INTERVAL_S seconds
 * if that is set), over a connection held up
 * between them (the modem is told more is coming) and still held until the
 * server answers for it.  A connection that is never idle for the network's
 * active time never reaches power saving mode, and that is how the modem is
 * kept out of it: PSM is negotiated at attach and cannot be switched off under
 * a registration (modem.c, apply_link_settings), but it is entered only after
 * the active time with nothing to send.  A fix that does not come inside
 * APP_DRIVE_STREAM_FIX_WAIT_S gets a record from the last position all the
 * same, so a tunnel does not make the stream go quiet.
 *
 * What it changes in the ordinary cycle, all of it keyed on s_ds_on:
 *   - batch_size() is 1;
 *   - the fix wait is short and a record without a fix is built from the
 *     last position (collect_fix_wait_ms, force_record);
 *   - the send does not wait for a reply, nor sleep 200 ms, and the K wire
 *     is polled right after it (obd_sample_now), about once a second, so the
 *     next record finds the figures a fraction of a second old and needs no
 *     bus time; under a limit the poll fills the time before the next fix
 *     and gives way to it;
 *   - a fix that came while a record was built and sent is kept for the next
 *     (no gnss_resume()), so a cycle a little over the period costs a little
 *     lag and not a whole period;
 *   - with no interval the receiver is asked for DS_FAST_HZ fixes a second;
 *     with one it stays at 1 Hz.
 * With an interval the cycle waits out the rest of it after each send
 * (drive_stream_pace), then takes the latest fix, so at most one record goes
 * every N seconds.  An interval of DS_HOLD_MAX_S or more does not hold the
 * connection: it is released between sends as in normal driving, so the
 * modem can reach PSM and no data is spent keeping the link up.  With none
 * the receiver is faster than a cycle, a fix is always waiting, and the rate
 * is the cycle's: a build, a send and the K wire's share. */
#if IS_ENABLED(CONFIG_APP_DRIVE_STREAM)
#define DS_INTERVAL_S   s_ds_iv     /* 0: no limit; tun_drive_stream_interval_s() latched at stream start */
#define DS_HOLD_MAX_S   30          /* an interval this long or more does not hold the connection */
#define DS_FAST_HZ      10          /* what the receiver is asked for with none */
#define DS_RX_HZ        (DS_INTERVAL_S > 0 ? 1 : DS_FAST_HZ)
#define DS_FIX_WAIT_MS  (CONFIG_APP_DRIVE_STREAM_FIX_WAIT_S * 1000)
#define DS_LOG_MS       30000
#define DS_OBD_EVERY_MS 900         /* the K wire is polled about once a second at most */

static int     s_ds_iv;             /* the interval (s) this stream runs under, 0 none */
static int64_t s_ds_next_ms;        /* earliest start of the next record under an interval */
static bool    s_ds_on;             /* the engine is running: records go as a stream */
static int64_t s_ds_t0_ms;          /* start of the log window (0: no record yet) */
static int     s_ds_records;        /* built in it */
static int     s_ds_stale;          /* ... from the last position, no fix */
static int64_t s_ds_obd_ms;         /* when the K wire was last polled here */
static int64_t s_ds_rec_ms;         /* when the last record was built (0: none yet) */
static struct stream_period s_ds_pe;    /* how long the records take lately (stream_batch.h) */
static int64_t s_ds_sent_ms;        /* when the last send was decided on (0: none yet) */

static bool drive_stream_wanted(void)
{
    return ignition == 0 && engine_running && !s_coasting && tun_drive_stream();
}

/* Said over the last window only if records had to be built from the last
 * position, for want of a fix.  A stream that is working has nothing to
 * report: the records are the evidence, and a rate under the limit is not a
 * shortfall. */
static void drive_stream_window(void)
{
    if (s_ds_t0_ms == 0) {
        return;                     /* no record yet, as when waiting for a first fix */
    }
    if (s_ds_stale > 0) {
        LOG_INF("drive stream: %d of %d records in %lld s from the last position",
                s_ds_stale, s_ds_records, (k_uptime_get() - s_ds_t0_ms) / 1000);
    }
    s_ds_t0_ms = k_uptime_get();
    s_ds_records = 0;
    s_ds_stale = 0;
}

/* Once per pass of the main loop: follow the engine in and out, and hold the
 * connection exactly while there is a registration to hold. */
static void drive_stream_sync(void)
{
    bool on = drive_stream_wanted();
    bool hold = on && network_ready && s_ds_iv < DS_HOLD_MAX_S;

    if (on != s_ds_on) {
        s_ds_on = on;
        if (on) {
            s_ds_iv = tun_drive_stream_interval_s();    /* kept until it stops */
        }
#if IS_ENABLED(CONFIG_APP_KLINE_OBD)
        obd_stream_mode(on, DS_INTERVAL_S > 0);
#endif
        databuf_stream(on);
        if (on) {
            s_ds_t0_ms = 0;             /* the window opens with the first record */
            s_ds_records = s_ds_stale = 0;
            s_ds_obd_ms = 0;
            s_ds_rec_ms = s_ds_sent_ms = 0;
            memset(&s_ds_pe, 0, sizeof(s_ds_pe));
            s_ds_next_ms = 0;
            data_set_lean(DS_RX_HZ > 1);
            if (DS_RX_HZ > 1) {
                int err = gnss_set_rate_hz(DS_RX_HZ);

                if (err) {
                    LOG_WRN("receiver not asked for %d fixes a second: %d",
                            DS_RX_HZ, err);
                }
            }
        } else {
            drive_stream_window();
            data_set_lean(false);
            if (DS_RX_HZ > 1) {
                (void)gnss_set_rate_hz(1);
            }
        }
    }
    /* Compared with the transport's own flag, not a copy. */
    if (transport_is_streaming() != hold) {
        transport_set_streaming(hold);
        stream_keeps_records = hold;
        /* Only this stream can hold a record a send gave up on. */
        transport_set_short_send(hold);
    }
}

static void drive_stream_note_record(void)
{
    int64_t now = k_uptime_get();

    if (s_ds_rec_ms) {
        stream_period_note(&s_ds_pe, now, now - s_ds_rec_ms);
    }
    s_ds_rec_ms = now;
    s_ds_next_ms = k_uptime_get() + (int64_t)DS_INTERVAL_S * 1000;
    if (s_ds_t0_ms == 0) {
        s_ds_t0_ms = k_uptime_get();
    }
    if (last_record_stale) {
        s_ds_stale++;
    }
    s_ds_records++;
    if (k_uptime_get() - s_ds_t0_ms >= DS_LOG_MS) {
        drive_stream_window();
    }
}

/* Under an interval: sit out the rest of it before the next record, in short
 * slices so a key change or the engine stopping is not kept waiting.  The
 * receiver runs at 1 Hz meanwhile, so the fix taken afterwards is the latest;
 * the wait ends half a second early since taking it can wait for the next fix. */
static void drive_stream_pace(void)
{
    if (DS_INTERVAL_S <= 0) {
        return;
    }
    while (s_ds_on && k_uptime_get() + 500 < s_ds_next_ms) {
        if ((char)ignition_read() != ignition || !drive_stream_wanted()) {
            return;
        }
        k_msleep(100);
    }
}
#endif /* CONFIG_APP_DRIVE_STREAM */

/* Records to buffer before a send: while streaming one, or with no interval limit
 * up to APP_DRIVE_STREAM_BATCH (a batch is sent early enough to keep the live
 * view moving, see stream_batch.h); otherwise the configured batch. */
static int batch_size(void)
{
#if IS_ENABLED(CONFIG_APP_DRIVE_STREAM)
    if (s_ds_on) {
        return stream_batch_max(DS_INTERVAL_S, CONFIG_APP_DRIVE_STREAM_BATCH);
    }
#endif
    return BATCH_SIZE;
}

/* -- movement alert state -------------------------------------------------- */
static const int s_move_cooldowns[] = {300, 900, 1800, 3600};
static int  s_move_alert_level;
static int  s_move_cooldown_secs;
static int  s_move_idle_secs;
static bool s_move_needs_gps;
static int  s_saved_loop_interval = -1;
/* Ignition state baked into the record currently buffered for sending.
 * previous_ignition means "what the server has been told", so it is latched
 * from this rather than from a fresh read — see STATE_SEND. */
static char s_record_ignition;
/* An ignition change was recorded while the modem had no registration.  The
 * record is in the send buffer; when the network returns it goes straight
 * out rather than being collected again with a later time and position. */
static bool s_transition_buffered;
static bool s_wait_logged;
/* When registration was first missed while awake, 0 while registered.  The
 * idle poll waits for the modem to sort itself out, but it cannot wait
 * forever: a modem that has been reinitialised after a fault comes back at
 * CFUN=0 and nothing else awake would ever bring it up again. */
static int64_t s_unregistered_ms;

/* The radio has been up without a registration for longer than a parked unit
 * is allowed to wait — see APP_NETWORK_SEARCH_TIMEOUT.  0 disables the cap,
 * and a modem that is registered or powered off is never "expired". */
static bool network_search_expired(void)
{
    return NETWORK_SEARCH_TIMEOUT > 0 &&
           modem_unregistered_s() >= NETWORK_SEARCH_TIMEOUT;
}

/* A parked search on LTE-M alone has run its course: try again with NB-IoT
 * allowed (APP_NBIOT_PARKED_FALLBACK), on a fresh search window.  True if
 * the radio is searching again, so the caller still owes its report; false
 * if the fallback is off, already in use, or could not be switched on. */
static bool nbiot_fallback_start(void)
{
    if (!IS_ENABLED(CONFIG_APP_NBIOT_PARKED_FALLBACK) ||
        modem_nbiot_fallback_on()) {
        return false;
    }
    LOG_WRN("no LTE-M registration %d s after bringing the radio up — "
            "searching with NB-IoT as well", modem_unregistered_s());
    return modem_nbiot_fallback(true) == 0;
}

/* Key-on: back to LTE-M only before the drive's connect, so a drive never
 * runs on NB-IoT.  Costs 3-5 s if the modem is up, nothing if it is off. */
static void nbiot_fallback_end(void)
{
    if (modem_nbiot_fallback_on()) {
        (void)modem_nbiot_fallback(false);
    }
}

/* Bring the radio up again every retry interval while there is no
 * registration.  The only thing that brings it back after a modem fault:
 * the reset thread reinitialises the library but leaves the modem offline
 * with none of the app's settings.  A modem that is already up and
 * searching is left alone (modem_radio_up checks), since reapplying +COPS=0
 * to it restarts the PLMN search it is in the middle of.  Not a blocking
 * connect — the caller's loop is already the wait, and it keeps servicing
 * the ignition line and the K-wire keep-alive while the network is away.
 * Called from STATE_IDLE's poll, and from STATE_SEND for a drive recording
 * through the outage, which never passes that poll. */
static void network_retry_tick(void)
{
    int64_t now = k_uptime_get();

    if (s_unregistered_ms == 0) {
        s_unregistered_ms = now;
    } else if (NETWORK_RETRY_INTERVAL > 0 &&
               now - s_unregistered_ms >=
                   (int64_t)NETWORK_RETRY_INTERVAL * 1000) {
        LOG_WRN("no registration for %ds — bringing the "
                "radio up again", NETWORK_RETRY_INTERVAL);
        modem_radio_up();
        s_unregistered_ms = now;
    }
}

/* Consecutive timed wakes that found no network.  Each one doubles the wait
 * until the next, up to NO_SIGNAL_MAX_INTERVAL — see the note there for why a
 * unit with no coverage should not keep waking on its usual cadence. */
static int s_nosignal_wakes;

/* The timed-report interval in force: while the inline backup module is
 * carrying the rail it is the backup interval, if the server has set one,
 * and otherwise the engine-off interval.  s_backup_seen is the sleep loop's
 * own verdict on the module (see do_sleep) and is never true without
 * CONFIG_APP_BACKUP_SUPPLY, so a unit without the module only ever has the
 * engine-off interval.  0 = no timed reports. */
static int report_interval(void)
{
    if (s_backup_seen && g_settings.backup_interval > 0) {
        return g_settings.backup_interval;
    }
    return g_settings.loop_interval;
}

/* Back to the configured cadence.  Called wherever the unit learns there is
 * signal again, and on movement: the likeliest reason coverage returns is
 * that the vehicle has been moved into it. */
static void network_backoff_reset(void)
{
    if (s_nosignal_wakes > 0) {
        LOG_INF("network back after %d wake%s without it — timed reports "
                "every %ds again", s_nosignal_wakes,
                s_nosignal_wakes == 1 ? "" : "s", report_interval());
        s_nosignal_wakes = 0;
    }
}

/* The interval in force (report_interval) with that backoff applied.
 * g_settings is left alone on purpose: the backoff is local, and by the time
 * a record reaches the server there is signal and the count is already
 * cleared, so the int= the device reports back stays the interval it was
 * given. */
static int telemetry_interval(void)
{
    int iv = report_interval();

    if (iv <= 0 || NO_SIGNAL_MAX_INTERVAL <= 0) {
        return iv;
    }
    for (int n = s_nosignal_wakes; n > 0 && iv < NO_SIGNAL_MAX_INTERVAL; n--) {
        iv *= 2;
    }
    return MIN(iv, NO_SIGNAL_MAX_INTERVAL);
}

/* sleep=<s>: the next wait is this long, once (0 = none pending).  Taken
 * where a wait starts, not where the interval is merely compared. */
static int s_sleep_once_s;

void sleep_once_request(int secs) { s_sleep_once_s = secs; }

static int telemetry_interval_once(void)
{
    if (s_sleep_once_s > 0) {
        int v = s_sleep_once_s;

        s_sleep_once_s = 0;
        return v;
    }
    return telemetry_interval();
}

/* Whether a pass of the sleep loop may power the modem off at its end.
 * Something must have brought it up (or it is registered), and no timed
 * report may be owed on a search that is still inside its window: that
 * report goes out the moment the modem registers, and the alert paths that
 * raise the radio for their own send must not take it down under it.
 *
 * A modem the modem itself says is asleep in PSM, with nothing on this pass
 * having raised it, has nothing to release.  Registered counts as "brought
 * up" above, and in PSM it is registered for good, so every tilt poll used
 * to come through here: woke the console, and had modem_sleep() log that it
 * was leaving the modem registered — ~9 ms of UART and HF clock every 30 s,
 * as much as the pass's own work.  A modem that is registered but awake
 * (just used, back on its own, or not entering PSM) still gets released. */
static bool sleep_modem_release(bool raised, bool owed)
{
    if (!raised && !network_ready) {
        return false;
    }
    if (!raised && modem_psm_asleep()) {
        return false;
    }
    if (owed && (modem_is_registered() || !network_search_expired())) {
        return false;
    }
    return true;
}

/* How long the sleep may last, in seconds, with a modem up and not in PSM; 0
 * for no limit.  Only a pass releases such a modem, or finds that the PSM it
 * was granted never came, and nothing else brings one round before the next
 * report: until the deadline of the PSM check at the foot of the loop, or soon
 * where there is no grant to wait for. */
#define MODEM_AWAKE_RECHECK_S 30
static int modem_awake_check_s(void)
{
    if (!network_ready || modem_psm_asleep()) {
        return 0;
    }
    if (IS_ENABLED(CONFIG_APP_PSM_SLEEP) && modem_psm_granted()) {
        int64_t left_ms = (int64_t)(CONFIG_APP_PSM_ACTIVE_S +
                                    CONFIG_APP_PSM_SLEEP_GRACE_S) * 1000 -
                          modem_radio_quiet_ms();

        return left_ms > 0 ? (int)((left_ms + 999) / 1000) : 1;
    }
    return MODEM_AWAKE_RECHECK_S;
}

/* A fix someone asked for (gpsfix, or the backup supply turned on) is
 * answered with its position once the search is done. */
static bool s_fix_answer_due;

void request_gps_fix(void)
{
    s_move_needs_gps = true;
    s_fix_answer_due = true;
}

void movement_reset(void)
{
    s_move_alert_level = 0;
    s_move_cooldown_secs = 0;
    s_move_idle_secs = 0;
    s_move_needs_gps = false;
    if (s_saved_loop_interval >= 0) {
        g_settings.loop_interval = s_saved_loop_interval;
        s_saved_loop_interval = -1;
    }
}

/* -- helpers --------------------------------------------------------------- */
static void handle_ignition_state(void)
{
    ignition = (char)ignition_read();
    fota_key_note(ignition == 0);       /* driver cancel gesture */
    if (ignition == 0) {                /* 0 = on (active low) */
        hw_gnss_backup_hold_clear();
    }
}

static bool should_send_data(void)
{
    int64_t elapsed = k_uptime_get() - s_last_send_ms;

    if (previous_ignition == -1)                 return true;
    if (ignition == 0 && previous_ignition != 0) return true;
    if (ignition != 0 && previous_ignition == 0) return true;
    if (ignition == 0 && engine_running &&
        elapsed >= 1000)                         return true;
    if (ignition == 0 && !engine_running &&
        elapsed >= IGNITION_ON_SLEEP_INTERVAL * 1000)
                                                 return true;
    if (send_int_to_server)                      return true;
    if (!last_send_ok && ignition == 0)          return true;
    if (g_settings.loop_interval > 0 &&
        elapsed >= (int64_t)g_settings.loop_interval * 1000)
                                                 return true;
    return false;
}

/* -- intelligent power saving (smart_power.h) ------------------------------ */

/* Whether the stored signal (the last report's, or one measured since) still
 * speaks for where the unit stands. */
static bool parked_signal_known(void)
{
    return s_smart.have_ref && !s_smart.moved && accel_available();
}

/* Everything that must not wait for a later report.  v is the rail.  Log
 * lines held for a better signal can wait. */
static uint32_t smart_pending(float v)
{
    uint32_t p = 0;

    if (alert_count > 0 || alert_unanswered() > 0 || data_alert_due(v)) {
        p |= SMART_PENDING_ALERT;
    }
    if (data_index > 0 || databuf_count() > 0 || databuf_unacked() > 0) {
        p |= SMART_PENDING_RECORDS;
    }
    if (data_log_due(parked_signal_known(), s_smart.rsrp_dbm) > 0) {
        p |= SMART_PENDING_LOG;
    }
    if (data_fields_waiting()) {
        p |= SMART_PENDING_FIELDS;
    }
    if (!last_send_ok || modem_unregistered_s() >= 0 ||
        pending_server_cmd[0] != '\0' || jobs_pending() || power_reboot ||
        fota_check_requested() || fota_report_pending() ||
        s_move_needs_gps || s_fix_answer_due) {
        p |= SMART_PENDING_WORK;
    }
    return p;
}

/* The longest a parked wake waits for a neighbour-cell measurement (about 1 s
 * on the bench), and the weakest RSRP there is, to ask whether any reading
 * would hold the waiting log lines. */
#define SMART_NCELL_TIMEOUT_MS 5000
#define SMART_RSRP_WEAKEST_DBM (-157)

/* Further down: the key or the accelerometer wants the sleep loop. */
static bool drain_woken(void);

enum smart_wake {
    SMART_WAKE_REPORT,      /* send it */
    SMART_WAKE_DEFER,       /* put it off */
    SMART_WAKE_INTERRUPTED, /* another wake came: see to that first */
};

/* What to do with this wake's report.  The modem is asked for the signal only
 * when the answer could matter: an AT%XMONITOR, and where a modem asleep has
 * nothing for that and the stored reading alone would put the report off, one
 * neighbour-cell measurement. */
static enum smart_wake smart_defer(float v, bool timed_only)
{
    if (!tun_smart_power()) {
        return SMART_WAKE_REPORT;
    }

    struct smart_power_in in = {
        .enabled = true,
        .timed_only = timed_only,
        .pending = smart_pending(v),
        .imu_ok = accel_available(),
        .on_backup = battery_on_backup(v),
        .batt_mv = (int)(v * 1000.0f + 0.5f),
        .now_ms = k_uptime_get(),
        .next_interval_s = telemetry_interval(),
        .rsrp_thr_dbm = tun_smart_power_rsrp_dbm(),
        .batt_thr_mv = tun_smart_power_battery_mv(),
        .batt_drop_mv = tun_smart_power_battery_drop_mv(),
        .max_defer_s = tun_smart_power_max_defer_s(),
    };
    enum smart_power_why why = smart_power_decide(&s_smart, &in);

    /* A modem that does answer AT%XMONITOR is believed, either way, also on
     * whether the log lines are held. */
    if ((why == SMART_DEFER || why == SMART_SEND_SIGNAL ||
         (why == SMART_SEND_PENDING && in.pending == SMART_PENDING_LOG)) &&
        modem_is_registered()) {
        int rsrp = 0;

        if (modem_read_signal() == 0) {
            in.fresh_valid = true;
            rsrp = g_cell.rsrp_dbm;
        } else if (IS_ENABLED(CONFIG_APP_SMART_POWER_NCELL) &&
                   smart_power_hangs_on_signal(&s_smart, &in) &&
                   (!(in.pending & SMART_PENDING_LOG) ||
                    data_log_due(true, SMART_RSRP_WEAKEST_DBM) == 0)) {
            int err = modem_measure_rsrp(&rsrp, SMART_NCELL_TIMEOUT_MS,
                                         drain_woken);

            if (err == -ECANCELED) {
                return SMART_WAKE_INTERRUPTED;
            }
            if (err) {
                LOG_DBG("smart power: no measurement (%d)", err);
            }
            in.fresh_valid = (err == 0);
        }
        if (in.fresh_valid) {
            in.fresh_rsrp_dbm = rsrp;
            smart_power_measured(&s_smart, rsrp);
            in.pending = smart_pending(v);
            why = smart_power_decide(&s_smart, &in);
        }
    }
    if (why != SMART_DEFER) {
        return SMART_WAKE_REPORT;
    }
    data_report_deferred();
    LOG_INF("smart power: report deferred (rsrp %d dBm %s, %.2fV, last sent "
            "%lld min ago)",
            in.fresh_valid ? in.fresh_rsrp_dbm : s_smart.rsrp_dbm,
            in.fresh_valid ? "now" : "stored", (double)v,
            (in.now_ms - s_smart.sent_ms) / 60000);
    return SMART_WAKE_DEFER;
}

/* ========================================================================= */
/*  STATE_SLEEP — low-power loop with timer / accel / ignition wake          */
/* ========================================================================= */
/* Vehicle speed for the tracker's own movement decisions.
 *
 * The ECU's figure comes from the wheel speed sensors and reads exactly zero
 * at a standstill.  GNSS speed is Doppler-derived and does not: across 106
 * stationary records it averaged 0.66 mph and peaked at 5.11 mph, which is
 * enough to look like creeping motion.  So prefer the ECU when it is
 * answering and fall back to GNSS when it is not.
 *
 * The ECU figure is not better in every respect — vehicle speed sensors
 * typically over-read by a couple of percent and are affected by tyre size —
 * but for "are we moving or not" the zero is what matters.
 *
 * Only a recent fix's speed counts.  g_gnss keeps the last fix for as long
 * as no other comes, and on 2026-10-10 at 17:28 the car drove into an
 * underground car park at 5.3 km/h by GNSS.  Switched off six minutes later,
 * the ECU unpowered and so silent, that speed started coast-to-stop: a
 * collection that never got a fix, so never a send to end the coast, and
 * the unit stayed awake with GNSS running, its ignition-off record held,
 * until the key came back on.  SPEED_FIX_MAX_AGE_MS is the same limit the
 * records' own speed field keeps to. */
static float vehicle_speed_kmh(void)
{
#if IS_ENABLED(CONFIG_APP_KLINE_OBD)
    int obd = obd_speed_kmh();

    if (obd >= 0) {
        return (float)obd;
    }
#endif
    if (!g_gnss.valid ||
        k_uptime_get() - g_gnss.fix_uptime_ms > SPEED_FIX_MAX_AGE_MS) {
        return 0.0f;
    }
    return g_gnss.speed_kmh;
}

/* obd_rpm() for the log lines, without needing the guard at every call site:
 * -1 on a build with no K wire, which prints as "-1 rpm" and reads correctly
 * as "no ECU figure". */
static int engine_rpm_or_na(void)
{
#if IS_ENABLED(CONFIG_APP_KLINE_OBD)
    return obd_rpm();
#else
    return -1;
#endif
}

#if IS_ENABLED(CONFIG_APP_KLINE_DTC_REPORT)
/* Ignition as the fault-code reader last saw it, so the ignition-on read
 * fires exactly once per key turn.  -1 until the first observation. */
static int8_t s_dtc_last_ign = -1;

/* Read the ECU's stored fault codes and send them to the server, which diffs
 * the set against what it holds and alerts on codes appearing and clearing.
 * Sent as its own "D," line rather than folded into a telemetry record,
 * because the server treats it as the device's complete current set and must
 * not infer one from a record that happens to lack the field.
 *
 * A failed read sends nothing at all: an empty report means "no codes
 * stored", so reporting one after a timeout would clear faults that are
 * still there. */
static void kline_report_dtcs(const char *when)
{
    char line[128];
    int len = obd_dtc_report(line, sizeof(line));

    if (len < 0) {
        LOG_WRN("DTC read at %s failed (%d) — reporting nothing", when, len);
        return;
    }
    LOG_INF("DTC read at %s: %s", when, line);
    data_send_line(line);
}
#endif

#if IS_ENABLED(CONFIG_APP_KLINE_OBD)
/* Everything the K-wire runtime needs done regularly, independent of which
 * state the tracker is in.  Called from every loop that can run for a while:
 * the main one and the ignition-sleep one.
 *
 * It must not live inside a single state.  With BATCH_SIZE 1 a drive cycles
 * STATE_GPS_COLLECT and STATE_SEND and never reaches STATE_IDLE, so anything
 * hung off idle would not run at all between key-on and key-off — which is
 * the entire window the fault-code watch exists to cover. */
static void obd_service(void)
{
    obd_keepalive();
#if IS_ENABLED(CONFIG_APP_KLINE_DTC_REPORT)
    if (obd_dtc_pending()) {
        kline_report_dtcs("code count changed");
    }
#endif
}
#endif

/* A last known position exists once there has been a fix since boot; without
 * one collect_data() cannot build a record. */
static bool have_position(void)
{
    return g_gnss.lat_str[0] != '\0' && g_gnss.lon_str[0] != '\0';
}

/* Key on and no record yet: when the wait for a fix began (0 = not waiting).
 * With APP_KEYON_NOFIX_SEND_S set, the wait ends in a record without a fresh
 * position instead of going on silently. */
static int64_t s_keyon_nofix_since_ms;
static bool s_keyon_nofix_flush;    /* that record is not left to a batch */

/* The boot check-in (APP_BOOT_CHECKIN): one record at once, with no position
 * if there is none, so the server hears the unit is back before it has a fix.
 * Built and handed to send_data(), which puts it in the backlog if there is no
 * registration, so it goes out on connect and never holds the boot up.  It
 * carries fw=, bd=, hw= and rst= as the first record after a boot does, and
 * they ride the next one too until a reply says they landed. */
static void boot_checkin(void)
{
    if (!IS_ENABLED(CONFIG_APP_BOOT_CHECKIN)) {
        return;
    }
    ignition = (char)ignition_read();
    read_udp_response = true;
    record_no_position = true;
    if (collect_data(ignition) > 0) {
        send_data();
        data_reset();
    }
    record_no_position = false;
}

/* Timed wakes that go looking for a first fix: the 1st, 2nd, 4th, 8th and
 * 16th, then every 16th.  At the 3600 s boot interval that is 1, 2, 4, 8 and
 * 16 hours, then every 16 hours. */
static unsigned s_nofix_wakes;

static bool nofix_search_due(void)
{
    unsigned n = ++s_nofix_wakes;

    if (n <= 16) {
        return (n & (n - 1)) == 0;
    }
    return (n % 16) == 0;
}

/* After a wake on the ignition line, watch it to tell a key from a pulse.
 * True if it is still on window_ms after `since` (the interrupt, or the poll
 * that noticed the change).  False once it has read off for
 * IGN_OFF_CONFIRM_MS, with *on_ms how long after `since` it was last seen on,
 * or -1 if it was already off at the first look: a pulse latched while the
 * loop was busy, over before anything looked at it. */
static bool ign_line_held(uint32_t since, int window_ms, int *on_ms)
{
    int last_on = -1;

    for (;;) {
        int age = (int)(k_uptime_get_32() - since);

        if (ignition_read() == 0) {
            last_on = age;
            if (age >= window_ms) {
                *on_ms = age;
                return true;
            }
        } else if (last_on < 0 || age - last_on >= IGN_OFF_CONFIRM_MS) {
            *on_ms = last_on;
            return false;
        }
        k_msleep(5);
    }
}

/* For a sleep pass past its ignition check: has the key come on since?  The
 * line reading on, or the edge the interrupt latched, which also covers a
 * key whose line is out for the crank at the moment of looking.  A driver
 * who gets in, starts up and pulls away does all of that inside one pass's
 * tilt debounce or movement confirm, and the pass then finds the car being
 * driven.  The caller drops its alert and ends the pass; the next one, which
 * checks the ignition first, takes the key. */
static bool ign_on_since_check(void)
{
    return ignition_read() == 0 || atomic_get(&s_ign_int_flag) != 0;
}

/* databuf_deliver()'s stop tests: no further backlog round once the key is
 * on or the car moves, so the main loop gets the radio and the thread back
 * within a round.  Entering sleep has neither interrupt armed yet, so only
 * the ignition level can be read there. */
static bool drain_key_on(void)
{
    return ignition_read() == 0;
}

/* In a parked wake the sleep-side interrupts are armed, and this pass took
 * the flags they had latched before it got here, so one set now is new.  Also
 * what abandons smart_defer()'s signal measurement. */
static bool drain_woken(void)
{
    return ign_on_since_check() || atomic_get(&s_accel_int_flag) != 0;
}

/* After a key-on, the line reading off can be the starter turning rather
 * than the key going off — see IGN_CRANK_MAX_MS.  Either inside the wake's
 * own window, with the key turned straight through, or by the time IDLE
 * first looks.  True once it is back on, false if it stays off throughout. */
static bool ign_back_from_crank(void)
{
    int64_t start = k_uptime_get();

    while (k_uptime_get() - start < IGN_CRANK_MAX_MS) {
        if (ignition_read() == 0) {
            return true;
        }
        k_msleep(20);
    }
    return false;
}

/* After a pulse on the ignition line with the backup module fitted, or
 * BACKUP_PWR going high: is the backup supply taking over the rail?  Watched
 * rather than read once, because the pulse comes before the rail has fallen to
 * the module's level (see BACKUP_SETTLE_MS), and BACKUP_PWR does too.  A cut
 * is the rail falling into the band and staying
 * there with the line off.  The watch ends early when the line comes back on
 * (a key, or a crank finishing) or the rail holds steady above the band (the
 * car is still connected).  *v comes in as the reading just taken and goes
 * out as the last one.  Never true without CONFIG_APP_BACKUP_SUPPLY, since
 * battery_on_backup() is not. */
static bool backup_cut_confirm(float *v)
{
    int64_t start = k_uptime_get();
    int64_t ref_ms = start;
    int64_t in_band_ms = -1;
    float   ref_v = *v;

    for (;;) {
        int64_t now = k_uptime_get();
        int     t = (int)(now - start);

        if (*v < 0) {
            LOG_WRN("wake: no rail reading - cannot tell whether the car "
                    "supply was cut");
            return false;
        }
        if (backup_pwr_read() == 0) {
            LOG_INF("wake: BACKUP_PWR low again %d ms into the rail watch "
                    "(%.2fV) — not a cut", t, (double)*v);
            return false;
        }
        if (ignition_read() == 0) {
            LOG_INF("wake: ignition back on %d ms into the rail watch "
                    "(%.2fV) — not a cut", t, (double)*v);
            return false;
        }
        if (battery_on_backup(*v)) {
            if (in_band_ms < 0) {
                in_band_ms = now;
            }
            if (now - in_band_ms >= BACKUP_CONFIRM_MS) {
                LOG_WRN("wake: rail in the backup band at %.2fV, %d ms after "
                        "%s - on the backup supply, reporting the cut",
                        (double)*v, (int)(in_band_ms - start), BACKUP_CUE);
                return true;
            }
        } else {
            in_band_ms = -1;
            if (now - ref_ms >= 1000) {
                if (*v > BACKUP_SUPPLY_MAX && ref_v - *v < BACKUP_FALL_MIN_V) {
                    LOG_INF("wake: rail holding at %.2fV (%.2fV a second "
                            "earlier) — car supply present, not a cut",
                            (double)*v, (double)ref_v);
                    return false;
                }
                ref_v = *v;
                ref_ms = now;
            }
        }
        if (t >= BACKUP_SETTLE_MS) {
            LOG_INF("wake: rail still %.2fV %d s after %s — not a cut",
                    (double)*v, BACKUP_SETTLE_MS / 1000, BACKUP_CUE);
            return false;
        }
        watchdog_kick();
        k_msleep(BACKUP_POLL_MS);
        *v = battery_read_voltage();
    }
}

#if PIN_BACKUP_PWR >= 0
/* Acts on a change of BACKUP_PWR: what the rail says happened, if anything the
 * loop did not know. */
static enum bkp_pwr_look bkp_service(void)
{
    bool level = backup_pwr_read() == 1;
    int64_t now = k_uptime_get();

    if (!bkp_pwr_pending(&s_bkp, level, now)) {
        return BKP_PWR_LOOK_NONE;
    }
    console_resume();
    if (bkp_pwr_take(&s_bkp, level, now)) {
        LOG_WRN("BACKUP_PWR changed %d times in under %d s — not watched for "
                "%d s", BKP_PWR_BURST, BKP_PWR_BURST_MS / 1000,
                BKP_PWR_HOLD_MS / 1000);
    }

    enum bkp_pwr_look look = bkp_pwr_look_for(level, s_backup_seen);

    if (look == BKP_PWR_LOOK_NONE) {
        return look;
    }
    watchdog_kick();
    if (look == BKP_PWR_LOOK_RESTORE) {
        k_msleep(BACKUP_CONFIRM_MS);    /* as a returning supply settles */
    }
    hw_power_wake();

    float v = battery_read_voltage();
    bool confirmed;

    LOG_INF("wake: BACKUP_PWR %s, rail %.2fV", level ? "high" : "low",
            (double)v);
    if (look == BKP_PWR_LOOK_CUT) {
        confirmed = backup_cut_confirm(&v);
    } else {
        confirmed = backup_pwr_read() == 0 && v > BACKUP_SUPPLY_MAX;
        if (confirmed) {
            LOG_WRN("wake: rail %.2fV - car supply back, reporting it",
                    (double)v);
        }
    }
    battery_v = v;
    hw_power_shutdown();    /* the report wakes it again */
    return confirmed ? look : BKP_PWR_LOOK_NONE;
}
#endif

/* The 6D orientation tamper check in the sleep loop, and the flag it
 * keeps across wakes.  TODO: re-enable once the unit is permanently
 * mounted.  One switch for both, so they cannot drift apart. */
#define SLEEP_D6D_TAMPER 0

/* The sleep loop's way out on a key: the radio, the receiver and the rails
 * come up and the main loop takes over in IDLE. */
static void sleep_key_on(void)
{
    LOG_INF("wake: ignition ON");
    atomic_set(&s_report_owed, 0);
    ignition = 0;
    s_key_wake = true;
    movement_reset();
    ign_irq_disable();
    bkp_irq_disable();
    accel_irq_disable();
    LOG_INF("wake: INA228 wake");
    hw_power_wake();
    LOG_INF("wake: aux power on");
    hw_aux_power_on();
    led_on();
    nbiot_fallback_end();
    LOG_INF("wake: modem connect");
    modem_connect();
    LOG_INF("wake: GNSS start");
    gnss_start();
    s_state = STATE_IDLE;
}

/* One reading of the rail: a car battery (never the backup module) under the
 * power-off level. */
static bool rail_low(void)
{
    hw_power_wake();
    float v = battery_read_voltage();
    hw_power_shutdown();
    return v > 0.0f && v < BATTERY_POWEROFF_LEVEL && !battery_on_backup(v);
}

/* A key wake can land on the crank: the starter pulls the rail to 8-10 V for
 * a second or two, and a lockout then would drop the modem and the GNSS
 * backup supply just as the drive starts.  Low on a key wake means low for
 * all of KEY_RAIL_SETTLE_MS; a flat battery stays low, a crank does not. */
#define KEY_RAIL_SETTLE_MS 3000
#define KEY_RAIL_POLL_MS 500

static bool rail_low_after_crank(void)
{
    for (int waited = 0; waited < KEY_RAIL_SETTLE_MS; waited += KEY_RAIL_POLL_MS) {
        k_msleep(KEY_RAIL_POLL_MS);
        watchdog_kick();
        if (!rail_low()) {
            return false;
        }
    }
    return true;
}

/* Low-voltage lockout.  A car battery (not the backup module: on_backup never
 * gets here) that has fallen under the power-off level is not asked for
 * anything more.  Every rail goes off, the modem is powered down, the
 * accelerometer and gyro go into power-down and the only interrupt left
 * armed is the ignition's.  The unit then sleeps with no movement wake, only
 * a rail look every LOCKOUT_RECHECK_S, until the rail is back or the key is on.
 *
 * On that wake it does nothing but read the rail: while the line holds on
 * (and for the crank window after it drops, since the starter pulls the line
 * out) it reads once every LOCKOUT_POLL_MS, and the moment the rail reads at
 * or above the power-off level the unit carries on as a key-on.  The line
 * off for good with the rail still low puts it back to sleep.  Returns true
 * for a key-on with the rail recovered (the caller takes the key), false
 * when the rail recovered without one, or is on the backup module (the
 * caller carries on sleeping normally). */
#define LOCKOUT_POLL_MS 2000
#define LOCKOUT_RECHECK_S 40

static bool low_battery_lockout(void)
{
    transport_teardown();
    modem_power_off();
    hw_can_power_off();
    hw_aux_power_off();
    hw_gnss_backup_drop();
    led_all_off();
    accel_irq_disable();    /* INT1 off, routing cleared ... */
    accel_power_down();     /* ... and both sensors in power-down */
    bkp_irq_disable();      /* the rail look below finds the backup supply */
    hw_power_shutdown();

    for (;;) {
        k_sem_reset(&s_wake_sem);
        ign_irq_enable();
        if (atomic_get(&s_ign_int_flag)) {
            k_sem_give(&s_wake_sem);
        }
        io_exp_int_clear();
        console_suspend();
        /* The ignition ends the wait at once; failing that, the rail is
         * looked at every LOCKOUT_RECHECK_S, so a battery that comes back on
         * its own (a charger, a supply put right) ends the lockout without
         * the key. */
        for (int waited = 0; waited < LOCKOUT_RECHECK_S;
             waited += WATCHDOG_SLEEP_SLICE_S) {
            if (k_sem_take(&s_wake_sem,
                           K_SECONDS(WATCHDOG_SLEEP_SLICE_S)) == 0) {
                break;
            }
            watchdog_kick();
            io_exp_int_clear();
        }
        bool by_key = atomic_clear(&s_ign_int_flag) != 0;

        hw_power_wake();
        /* A look on the timer with the line off needs no crank wait. */
        int64_t off_since = (!by_key && ignition_read() != 0)
                                ? k_uptime_get() - IGN_CRANK_MAX_MS - 1 : -1;
        float   v;

        for (;;) {
            watchdog_kick();
            v = battery_read_voltage();
            if (v <= 0.0f || v >= BATTERY_POWEROFF_LEVEL ||
                battery_on_backup(v)) {
                break;
            }
            if (ignition_read() == 0) {
                off_since = -1;
            } else if (off_since < 0) {
                off_since = k_uptime_get();
            } else if (k_uptime_get() - off_since > IGN_CRANK_MAX_MS) {
                break;
            }
            k_msleep(LOCKOUT_POLL_MS);
        }
        if (v > 0.0f && v < BATTERY_POWEROFF_LEVEL && !battery_on_backup(v)) {
            hw_power_shutdown();    /* still low, the line is off: back to sleep */
            continue;
        }
        console_resume();
        LOG_INF("battery %.2fV: lockout over", (double)v);
        return ignition_read() == 0;
    }
}

static void do_sleep(void)
{
    LOG_INF("entering sleep");
    lastpos_settle();
    engine_verdict_reset();
    log_stack_check();
    data_gap_reset();
    /* No fault-code read here: sleep is only ever entered with the ignition
     * off, and the engine ECU is unpowered then, so the read would time out
     * and an empty report would wrongly clear live faults.  Codes raised
     * during a drive are caught while it is still running, by the stored-code
     * count in mode 01 PID 01 (see obd_dtc_pending). */
    crash_irq_disable();
    led_sleep_enter();
    LOG_INF("sleep: GNSS stop");
    gnss_stop();
    /* Replies to the last sends may still be on their way — the ignition-off
     * record's among them — and once the socket is closed they have nowhere
     * to land.  So collect them first, then send what the backlog holds
     * while the radio is still up rather than an hour from now.  Whatever
     * goes unanswered stays in the backlog for the next report. */
    LOG_INF("sleep: delivering what is still owed");
    databuf_deliver(RESPONSE_TIMEOUT_MS, DRAIN_PARKED_MS, drain_key_on);
    LOG_INF("sleep: transport close");
    transport_close();
    transport_teardown();   /* the connection does not survive the modem going off */

    /* A timed report that could not go out because the modem had not
     * registered.  modem_connect() leaves the radio searching when it gives
     * up, so registration often arrives a minute or two later — and the next
     * pass used to power the modem straight off, leaving the record in the
     * backlog until the following timed wake an hour on.  Owed until the
     * modem registers, the search window closes (APP_NETWORK_SEARCH_TIMEOUT)
     * or the next timed report runs. */
    bool    resend_owed;
    int64_t resend_owed_ms = 0;

    report_owed_set(&resend_owed, false);

    /* The retry of an unanswered parked delivery (parked_retry_core.h). */
    struct parked_retry park_retry = { .active = false };
    /* ...and the attempts after that window, with the modem down between. */
    struct parked_backoff park_bo = { .active = false };

    /* A modem that is up, unregistered and still inside its search window
     * is left to it, with the report owed, rather than powered off: the
     * boot that could not register with the key off comes in this way, and
     * the poll below gives it the rest of the window and sends the first
     * record — and runs the power-on update check — if it registers in
     * time.  A search that has already run its course is ended here. */
    if (modem_unregistered_s() >= 0 && !network_search_expired()) {
        report_owed_set(&resend_owed, true);
        resend_owed_ms = k_uptime_get();
        LOG_INF("sleep: modem left searching (%d s so far, report owed)",
                modem_unregistered_s());
    } else if (modem_unregistered_s() >= 0 && nbiot_fallback_start()) {
        /* Parked after a search that had already run out on LTE-M: the
         * car went in somewhere it does not reach, an underground car park
         * typically, and the ignition-off record is in the backlog. */
        report_owed_set(&resend_owed, true);
        resend_owed_ms = k_uptime_get();
    } else if (PARKED_RETRY_S > 0 && modem_is_registered() &&
               databuf_count() > 0 && !disable_requested && !install_pending()) {
        /* Registered, but what was sent went unanswered (a weak cell): keep
         * the radio up and send the backlog again from the loop below. */
        parked_retry_start(&park_retry, k_uptime_get(), PARKED_RETRY_S,
                           PARKED_RETRY_SPACING_S);
    } else {
        LOG_INF("sleep: modem down");
        modem_sleep();
    }
    LOG_INF("sleep: CAN power off");
    hw_can_power_off();
    LOG_INF("sleep: K-line power off");
#if IS_ENABLED(CONFIG_APP_KLINE_OBD)
    obd_close();        /* StopCommunication before the rails go */
#endif
    proge_mode_off();
    LOG_INF("sleep: aux power off");
    hw_aux_power_off();
    LOG_INF("sleep: INA228 shutdown");
    hw_power_shutdown();
    led_all_off();
    LOG_INF("sleep: all peripherals off");

    s_tow_alerted = false;
    sleep_accel_start();
    smart_power_reset(&s_smart);    /* nothing sent from this stay yet */

#if SLEEP_D6D_TAMPER
    bool tamper_alerted = false;
#endif
    int  tow_last_tilt = -1;      /* tenths, for the "still" test */
    int  tow_stable_secs = 0;

    if (s_saved_loop_interval < 0) {
        s_saved_loop_interval = g_settings.loop_interval;
    }

    /* The stay's start, which the later parked attempts are timed from. */
    const int64_t stay_anchor_ms = k_uptime_get();
    int telemetry_remaining = telemetry_interval_once();

    /* Uptime at which the timed report now in progress woke the unit, 0 when
     * none is.  The wake is not over when the send is: one that could not
     * register keeps the modem up and the loop polling for it every
     * RESEND_POLL_S, and that is where the power goes — so this spans those
     * passes too and closes only when nothing is owed any more. */
    int64_t wake_at = 0;
    /* The rid= of the record that wake produced, so the figure can name it
     * rather than leaving the server to guess from arrival order.  Taken
     * from the last record the report actually built: a resend builds a
     * fresh one, and it is that record the wake ends up delivering. */
    uint32_t wake_rec_id = 0;
    /* How much of the wake went on the attach.  -1 until one is measured;
     * a wake that found the modem already registered paid none. */
    int32_t  wake_attach_ms = -1;
    /* The serving cell as that wake left it, when its record went out
     * without a reading of its own — see wake_report.signal. */
    bool     wake_signal = false;
    int16_t  wake_rsrp_dbm = 0;
    int16_t  wake_snr_db = 0;
    uint8_t  wake_band = 0;

    /* A report owed on the module taking over the rail (the pulse or the
     * rail poll found it), or on the car supply coming back.  Kept across
     * passes until the report runs: a cut that also jolts the car can land
     * in a pass the movement check ends early. */
    bool backup_wake = false;
    bool restore_wake = false;

    bkp_sleep_start();
    ign_irq_enable();
    atomic_clear(&s_ign_int_flag);
    int ign_before = ignition_read();
    g_cell.dirty = true;

    for (;;) {
        watchdog_kick();

        /* Installation mode asked for by a reply during the last pass: the
         * main loop takes it up. */
        if (install_pending() || disable_requested) {
            console_resume();
            atomic_set(&s_report_owed, 0);
            s_state = STATE_IDLE;
            return;
        }

        /* pick shortest wake interval (accel uses interrupt, not polling) */
        int sleep_secs = 3600;
        if (telemetry_remaining > 0 && telemetry_remaining < sleep_secs)
            sleep_secs = telemetry_remaining;
        if (s_move_cooldown_secs > 0 && s_move_cooldown_secs < sleep_secs)
            sleep_secs = s_move_cooldown_secs;
        if (TOW_TILT_DEG > 0 && !s_tow_abs && sleep_secs > TOW_POLL_S)
            sleep_secs = TOW_POLL_S;   /* slow-tilt poll cadence */
        if (resend_owed && sleep_secs > RESEND_POLL_S)
            sleep_secs = RESEND_POLL_S;   /* notice the registration */
        int retry_wait_s = parked_retry_wait_s(&park_retry, k_uptime_get());
        if (retry_wait_s > 0 && sleep_secs > retry_wait_s)
            sleep_secs = retry_wait_s;    /* the next retry, or the window's end */
        int bo_wait_s = parked_backoff_wait_s(&park_bo, k_uptime_get());
        if (bo_wait_s > 0 && sleep_secs > bo_wait_s)
            sleep_secs = bo_wait_s;       /* the next later attempt */
        int modem_check_s = modem_awake_check_s();
        if (modem_check_s > 0 && sleep_secs > modem_check_s)
            sleep_secs = modem_check_s;
        sleep_secs = bkp_sleep_s(sleep_secs);
        if (sleep_secs < 1) sleep_secs = 1;
        hw_gnss_backup_cutoff(sleep_secs, s_backup_seen);

        k_sem_reset(&s_wake_sem);
        /* Re-arm the ignition wake after the reset, never before it: the
         * ISR disarms itself, and a level already present when the sense is
         * re-enabled fires immediately, which the reset would swallow. */
        ign_irq_enable();
        /* Likewise BACKUP_PWR, which fires at once if it changed meanwhile. */
        bkp_irq_arm();
        /* A pulse that landed while this pass was busy (a report, the tilt
         * debounce) is latched but its semaphore was just reset: give it
         * back so the wait returns at once instead of at the next timer. */
        if (atomic_get(&s_ign_int_flag)) {
            k_sem_give(&s_wake_sem);
        }
        /* And a movement wake that came in between the re-arm and here. */
        if (atomic_get(&s_accel_int_flag)) {
            k_sem_give(&s_wake_sem);
        }
        /* Likewise a report owed on a registration that has already
         * arrived: the LTE handler signals it only as it lands, and a pass
         * that ends early — an accelerometer wake that came to nothing —
         * never reaches the check below. */
        if (resend_owed && modem_is_registered()) {
            k_sem_give(&s_wake_sem);
        }
        /* The rails this pass switched have changed what the expander reads:
         * release its interrupt, or it draws through its pull-up all sleep.
         * And again each slice, for a rail that is slow to fall. */
        io_exp_int_clear();
        int64_t t0 = k_uptime_get();
        console_suspend();
        /* Waited out in slices so the watchdog keeps being fed: a sleep
         * runs up to an hour and the window is 32 s.  A slice that expires
         * does not take the semaphore, so a wake still ends the wait at the
         * first slice boundary after it arrives — and the wake sources are
         * interrupts, which give the semaphore immediately either way. */
        bool woke = false;
        for (int left = sleep_secs; left > 0; left -= WATCHDOG_SLEEP_SLICE_S) {
            int slice = MIN(left, WATCHDOG_SLEEP_SLICE_S);

            if (k_sem_take(&s_wake_sem, K_SECONDS(slice)) == 0) {
                woke = true;
                break;
            }
            watchdog_kick();
            io_exp_int_clear();
        }
        int64_t woke_ms = k_uptime_get();
        int elapsed = (int)((woke_ms - t0) / 1000);
        if (elapsed < 1) elapsed = 1;

        /* A quiet pass — the timer ran out, no wake interrupt is latched and
         * no report is due, which is every tow poll while one runs — is a few
         * accel reads, an ignition read, a rail conversion or two and the
         * re-arm, none of which log.  Leave the console
         * suspended for it rather than hold the HF clock for nothing.  Every
         * branch a quiet pass can still fall into (tilt over threshold, a
         * polled ignition change, INT1 still high, the tow re-arm, the modem
         * off, the wake-cost line, key-on) resumes it first.  A LOG added to the quiet path without a
         * console_resume() in front of it is silently dropped. */
        bool quiet = !woke &&
                     !atomic_get(&s_ign_int_flag) &&
                     !atomic_get(&s_accel_int_flag) &&
                     !resend_owed && !backup_wake && !restore_wake &&
                     !park_retry.active && !bkp_changed() &&
                     !(park_bo.active &&
                       k_uptime_get() >= park_bo.at_ms[park_bo.next]) &&
                     !(report_interval() > 0 &&
                       telemetry_remaining - elapsed <= 0);
        if (!quiet) {
            console_resume();
        }

        /* Set by every path below that brings the radio up.  network_ready is
         * not enough on its own: modem_connect() sets it only on success, but
         * it has already taken the modem out of offline mode by the time it
         * gives up waiting, so a failed connect leaves the radio powered and
         * searching with the flag still false. */
        bool modem_raised = false;

        /* update timers */
        if (telemetry_remaining > 0) telemetry_remaining -= elapsed;
        if (s_move_cooldown_secs > 0) s_move_cooldown_secs -= elapsed;
        s_move_idle_secs += elapsed;
        if (s_move_idle_secs >= MOVEMENT_INACTIVITY_RESET)
            s_move_alert_level = 0;

        /* --- ignition check --- */
        /* A wake on the ignition line is a key-on if the line stays on.
         * The inline backup module lifts it to ~12 V for a fraction of a
         * second as its boost takes over the rail, so a power cut wakes the
         * unit instead of waiting for the timer.  What tells that pulse from
         * a key is the rail afterwards: it falls into the backup band and
         * stays there, where a car with its key turned never sits.  Not the
         * rail at the pulse, which is still at the car's level then (see
         * BACKUP_SETTLE_MS).  Every pulse that is not a key is logged, so one
         * that is ignored still shows on the console.
         *
         * First in the pass, ahead of the tilt and movement checks: with the
         * key on, what they measure is the car being started and driven off.
         * On 2026-10-03 the tilt check ran first, read the car pulling away
         * at 21 km/h as 24.5 deg off its parked attitude and raised a
         * tow/jack alert, and only then did this check find the key.  The
         * same order sent "movement: 17.6deg tilt" as the car set off at
         * 23:37 on 2026-10-01.  A key that comes on later in the pass is
         * caught by ign_on_since_check() before either of them alerts. */
        bool key_wake = false;
        bool ign_int = atomic_clear(&s_ign_int_flag) != 0;
        int ign_now = ignition_read();
        if (ign_int || ign_now != ign_before) {
            uint32_t since = ign_int ? (uint32_t)atomic_get(&s_ign_int_ms)
                                     : k_uptime_get_32();
            /* Only the inline module pulses this line.  Where BACKUP_PWR
             * says it instead, a key is debounced as with no module. */
            bool module_pulses = IS_ENABLED(CONFIG_APP_BACKUP_SUPPLY) &&
                                 !HAS_BACKUP_PWR;
            int window = module_pulses ? BACKUP_PULSE_MAX_MS
                                       : IGN_WAKE_DEBOUNCE_MS;
            int on_ms;

            console_resume();
            if (ign_line_held(since, window, &on_ms)) {
                key_wake = true;
            } else {
                hw_power_wake();
                float v = battery_read_voltage();

                if (on_ms >= 0) {
                    LOG_INF("wake: ignition pulse, on for %d ms, rail %.2fV",
                            on_ms, (double)v);
                } else {
                    LOG_INF("wake: ignition pulse, over within %d ms, "
                            "rail %.2fV",
                            (int)(k_uptime_get_32() - since), (double)v);
                }
                if (module_pulses && !s_backup_seen &&
                    backup_cut_confirm(&v)) {
                    backup_wake = true;
                    backup_woke = true;
                    s_backup_seen = true;
                    hw_gnss_backup_on_battery(true);
                    telemetry_remaining = 0;
                } else if (on_ms >= IGN_WAKE_DEBOUNCE_MS) {
                    /* Long enough for a key: a short key cycle, which IDLE
                     * reports once — the same as before the module. */
                    LOG_INF("wake: long enough for a key — reporting it");
                    key_wake = true;
                } else if (ign_back_from_crank()) {
                    /* A key turned straight through to the starter: the
                     * line dropped out for the crank inside the window. */
                    LOG_INF("wake: line back on — a key, cranking at once");
                    key_wake = true;
                } else {
                    LOG_INF("wake: too short for a key — ignored");
                }
                battery_v = v;
                hw_power_shutdown();    /* the report wakes it again */
            }
            ign_before = ignition_read();
        }
#if PIN_BACKUP_PWR >= 0
        /* Ahead of the rail check below: on a cut the rail passes through
         * what that would take for a flat battery. */
        if (!key_wake && !backup_wake && !restore_wake) {
            enum bkp_pwr_look change = bkp_service();

            if (change == BKP_PWR_LOOK_CUT) {
                backup_wake = true;
                backup_woke = true;
                s_backup_seen = true;
                hw_gnss_backup_on_battery(true);
                telemetry_remaining = 0;
            } else if (change == BKP_PWR_LOOK_RESTORE) {
                s_backup_seen = false;
                hw_gnss_backup_on_battery(false);
                restore_wake = true;
            }
        }
#endif
        /* The rail, every pass and on every key: a car battery under the
         * power-off level locks the unit out before anything else starts.
         * (A BACKUP_PWR change that came in since the look above waits for
         * the next pass, which is at once.) */
        if ((key_wake || !bkp_changed()) && rail_low() &&
            (!key_wake || rail_low_after_crank())) {
            console_resume();
            LOG_WRN("battery under %.2fV - lockout until the key is on and "
                    "the rail is back", (double)BATTERY_POWEROFF_LEVEL);
            if (low_battery_lockout()) {
                sleep_key_on();
                return;
            }
            sleep_accel_start();
            smart_power_reset(&s_smart);    /* the accel was off */
            ign_before = ignition_read();
            telemetry_remaining = telemetry_interval_once();
            continue;
        }
        if (key_wake) {
            sleep_key_on();
            return;
        }

        /* --- a wake from the absolute comparator: what was it? --- */
        /* Drained ahead of the tilt check, whose alert can take longer than
         * the ring holds.  Short of a knock it is a tilt, or something the
         * high-pass wake would have slept through: no movement confirm, and
         * off centre until a later pass, with the tilt check below and the
         * poll taking it from here.  The high-pass wake is armed at once, so
         * a knock during the rest of this pass is still caught. */
        struct accel_impact imp;
        bool drained = false, have_imp = false;
        if (IS_ENABLED(CONFIG_APP_TOW_IMU_WAKE) && s_tow_abs &&
            (atomic_get(&s_accel_int_flag) ||
             gpio_pin_get(hw_gpio0, PIN_ACC_INT1) == 1)) {
            console_resume();
            gpio_pin_interrupt_configure(hw_gpio0, PIN_ACC_INT1,
                                         GPIO_INT_DISABLE);
            smart_power_moved(&s_smart);
            drained = true;
            /* The comparator trips low on a knock's rise: let the rest of it
             * reach the ring before judging it. */
            k_msleep(TOW_WAKE_RING_MS);
            have_imp = (accel_fifo_drain_impact(&imp) == 0 && imp.samples > 0);
            if (have_imp &&
                !tow_wake_knock(imp.peak_delta_mg, imp.swing_mg)) {
                LOG_DBG("accel wake: no knock (swing %d mg), polling the tilt",
                        imp.swing_mg);
                drained = false;
                tow_wake_trip(&s_tow);
                accel_irq_enable();
                tow_wake_trip(&s_tow);  /* and at this pass's own re-arm */
            }
        }

        /* --- slow-tilt check (tow / jack) --- */
        if (TOW_TILT_DEG > 0 && accel_available()) {
            int tilt = accel_tilt_from_ref_tenths();

            /* How long the attitude has held still.  The re-arm below leans
             * on this: re-snapping the reference while the angle is still
             * creeping would swallow the rest of a slow lift. */
            if (tilt >= 0) {
                int drift = (tow_last_tilt < 0) ? -1
                          : (tilt > tow_last_tilt ? tilt - tow_last_tilt
                                                  : tow_last_tilt - tilt);
                if (drift >= 0 && drift <= TOW_STABLE_TENTHS) {
                    tow_stable_secs += elapsed;
                } else {
                    tow_stable_secs = 0;
                }
                tow_last_tilt = tilt;
            }

            if (tilt >= TOW_TILT_DEG * 10) {
                smart_power_moved(&s_smart);
                console_resume();
                k_msleep(2000);                       /* debounce */
                tilt = accel_tilt_from_ref_tenths();
                if (ign_on_since_check()) {
                    LOG_INF("tilt %d.%ddeg with the key on — not a tow",
                            tilt / 10, tilt % 10);
                    continue;           /* the next pass takes the key */
                }
                if (tilt >= TOW_TILT_DEG * 10 && !s_tow_alerted) {
                    s_tow_alerted = true;
                    tow_stable_secs = 0;
                    LOG_WRN("sustained tilt %d.%ddeg - possible tow/jack",
                            tilt / 10, tilt % 10);
                    led_accel_movement();
                    char msg[56];
                    snprintf(msg, sizeof(msg),
                             "tilt %d.%ddeg - possible tow/jack",
                             tilt / 10, tilt % 10);
                    alert_enqueue(msg, accel_alert_priority());
                    watchdog_kick();
                    int reg = modem_get_network_status();
                    if (reg != 1 && reg != 5) {
                        modem_connect();
                        modem_raised = true;
                    }
                    alert_send_standalone();
                }
            } else if (tilt >= 0 && tilt < TOW_TILT_DEG * 5) {
                s_tow_alerted = false;   /* re-arm once back near level */
            }

            /* Latched at an attitude it is not coming back from: once that
             * attitude has held still long enough, adopt it as the new
             * normal so a *further* tilt can alert again.  Without the
             * re-snap, clearing the latch would just re-alert on the lift
             * that is already reported. */
            if (s_tow_alerted && TOW_REARM_S > 0 &&
                tow_stable_secs >= TOW_REARM_S) {
                console_resume();
                accel_snapshot_tilt_ref();
                s_tow_alerted = false;
                tow_stable_secs = 0;
                tow_last_tilt = -1;
                LOG_INF("tow tilt re-armed at the new resting attitude");
            }
        }

        /* --- 6D orientation tamper (unit flipped / off its mount) --- */
#if SLEEP_D6D_TAMPER
        /* Checked on every wake, not gated on the INT pin: the wake pulse
         * de-asserts before the loop runs, but the zone bits persist. */
        if (accel_available()) {
            uint8_t d6d = 0;
            int changed = accel_d6d_tamper(&d6d);
            if (changed && !tamper_alerted) {
                console_resume();
                tamper_alerted = true;
                LOG_WRN("tamper: orientation changed (D6D_SRC=0x%02x)", d6d);
                alert_enqueue("tamper: orientation changed",
                              accel_alert_priority());
                watchdog_kick();
                int reg = modem_get_network_status();
                if (reg != 1 && reg != 5) {
                    modem_connect();
                    modem_raised = true;
                }
                alert_send_standalone();
            } else if (!changed) {
                tamper_alerted = false;   /* re-arm once back to armed face */
            }
        }
#endif

        /* --- backup rail check --- */
        /* The module's wake pulse is how a cut is found.  The read here is
         * the fallback, for a pulse that something on the ignition wire held
         * down: one INA conversion on whatever pass runs (a report, a wake,
         * at the least once an hour), silent unless it finds something.  It
         * is also what notices the car supply coming back.  Settled in the
         * band (confirmed a moment later) is the module carrying the
         * tracker, reported once; back above it is the car supply returning,
         * reported once, which also re-arms the check for the next cut. */
        if (IS_ENABLED(CONFIG_APP_BACKUP_SUPPLY) && !backup_wake &&
            !restore_wake) {
            float v = battery_poll_voltage();

            if (!s_backup_seen && battery_on_backup(v)) {
                k_msleep(BACKUP_CONFIRM_MS);
                v = battery_poll_voltage();
                if (battery_on_backup(v)) {
                    console_resume();
                    LOG_WRN("sleep: rail %.2fV - backup module carrying the "
                            "tracker, reporting the cut", (double)v);
                    backup_wake = true;
                    backup_woke = true;
                    s_backup_seen = true;
                    hw_gnss_backup_on_battery(true);
                    telemetry_remaining = 0;
                }
            } else if (s_backup_seen && v > BACKUP_SUPPLY_MAX) {
                console_resume();
                LOG_WRN("sleep: rail %.2fV - car supply back, reporting it",
                        (double)v);
                s_backup_seen = false;
                hw_gnss_backup_on_battery(false);
                restore_wake = true;
            }
        }

        /* --- movement check (interrupt woke us, confirm sustained) --- */
        /* Take the edge the ISR latched, not the pin level.  The wake-up
         * interrupt is not latched in hardware (LIR clear in TAP_CFG0), so
         * INT1 de-asserts a sample or two after the acceleration falls back
         * under threshold — ~19-40 ms at 52 Hz.  The tilt and ignition
         * checks above outlast that (the tilt debounce alone sleeps 2 s), so
         * a level read here misses every short event: the loop wakes, sees a
         * pin that has already dropped, and silently sleeps again.  That is
         * why an impact was never reported and movement only registered
         * while it was still being moved. */
        bool accel_int = atomic_clear(&s_accel_int_flag) != 0;
        if (accel_available() &&
            (accel_int || drained ||
             gpio_pin_get(hw_gpio0, PIN_ACC_INT1) == 1)) {
            console_resume();
            LOG_INF("accel wake");
            smart_power_moved(&s_smart);
            gpio_pin_interrupt_configure(hw_gpio0, PIN_ACC_INT1,
                                         GPIO_INT_DISABLE);

            /* Drain the ring before confirming, not after.  The chip saw the
             * whole transient; the 100 ms confirm polls only ever see the
             * residual.  Draining afterwards also means the window includes
             * up to MOVEMENT_CONFIRM_MS of whatever happened during the
             * confirm, so a hit followed by handling reports the larger of
             * the two rather than the hit.  (The ring itself is safe either
             * way in sleep: accel-only at 26 Hz batching is ~438 samples,
             * about 16 s, so a 10 s confirm does not wrap it.) */
            if (!drained) {
                have_imp = (accel_fifo_drain_impact(&imp) == 0 &&
                            imp.samples > 0);
            }
            int peak = have_imp ? imp.peak_delta_mg : 0;
            bool impact_sent = false;

            /* An unambiguous impact is reported straight away rather than
             * waiting out the confirm.  Qualified by duration as well as
             * peak: +/-2 g in sleep clips the deviation at ~1000 mg, so
             * amplitude alone cannot tell a hit from a firm grab, but a hit
             * is a spike where movement is sustained. */
            if (have_imp && IMPACT_IMMEDIATE_MG > 0 &&
                peak >= IMPACT_IMMEDIATE_MG &&
                imp.over_ms <= IMPACT_IMMEDIATE_MAX_MS) {
                LOG_WRN("impact: %d mg over %d ms — reporting now",
                        peak, imp.over_ms);
                led_accel_impact();
                char msg[64];
                snprintf(msg, sizeof(msg), "parked impact %d.%02dg (%dms)",
                         peak / 1000, (peak % 1000) / 10, imp.over_ms);
                alert_enqueue(msg, accel_alert_priority());
                watchdog_kick();
                int reg = modem_get_network_status();
                if (reg != 1 && reg != 5) {
                    modem_connect();
                    modem_raised = true;
                }
                alert_send_standalone();
                impact_sent = true;
                /* Modem deliberately left registered: the confirm below may
                 * have a movement alert to send on the same session. */
            }

            /* The confirm stops as the key comes on.  Then the movement was
             * the driver getting in and setting off, and so was any peak the
             * fallback below would report: no alert, and the next pass takes
             * the key.  The accel is re-armed as after a bump, in case the
             * line was the backup module's pulse rather than a key. */
            int moved = accel_confirm_movement(ign_on_since_check);
            if (ign_on_since_check()) {
                LOG_INF("key on during the movement confirm — not an alarm");
                accel_read_baseline();
                accel_irq_enable();
                continue;
            }
            if (!moved) {
                /* Only fall back to the polled peak if the drain came up
                 * empty — it is the weaker measurement. */
                if (!have_imp) peak = accel_confirm_peak_mg();
                if (!impact_sent) {
                    if (peak >= PARKED_IMPACT_MG) {
                        LOG_WRN("parked impact: %d mg", peak);
                        led_accel_impact();
                        char msg[48];
                        snprintf(msg, sizeof(msg), "parked impact %d.%02dg",
                                 peak / 1000, (peak % 1000) / 10);
                        alert_enqueue(msg, accel_alert_priority());
                        watchdog_kick();
                        int reg = modem_get_network_status();
                        if (reg != 1 && reg != 5) {
                            modem_connect();
                            modem_raised = true;
                        }
                        alert_send_standalone();
                    } else {
                        LOG_INF("transient bump — ignoring (peak %d mg)",
                                peak);
                    }
                }
                /* This branch continues past the bottom-of-loop power-off,
                 * so drop the modem here if anything above raised it —
                 * whether or not the connect actually registered — unless
                 * a timed report is still owed on it, which the next pass
                 * sends first. */
                if (sleep_modem_release(modem_raised, resend_owed || park_retry.active)) {
                    transport_teardown();
                    modem_sleep();
                }
                accel_read_baseline();
                accel_irq_enable();
                continue;
            }
            /* Read before accel_irq_disable(), at the ±2 g the confirm ran
             * at.  It sets ±8 g, and a read straight after it comes before the
             * IMU has a valid sample at the new setting: every movement alert
             * from the car said ~3000 mg (3010 on 2026-10-01, 3225-3484
             * before), and on the bench 5 such reads in 8 gave 11-14 g from a
             * unit at rest, against 1-18 mg read at ±2 g first. */
            int mv_tilt, mv_delta;
            accel_get_movement_info(&mv_tilt, &mv_delta);
            accel_irq_disable();
            LOG_INF("movement confirmed");
            /* The unit may have been carried into coverage, so the next
             * timed report goes back to the full cadence rather than
             * whatever a run of dead wakes had stretched it to. */
            network_backoff_reset();
            led_accel_movement();
            s_move_idle_secs = 0;
            s_move_needs_gps = true;

            if (s_move_cooldown_secs <= 0) {
                char msg[80];
                snprintf(msg, sizeof(msg),
                         "movement: %d.%ddeg tilt, %dmg",
                         mv_tilt / 10, mv_tilt % 10, mv_delta);
                alert_enqueue(msg, accel_alert_priority());

                watchdog_kick();
                int reg = modem_get_network_status();
                if (reg != 1 && reg != 5) {
                    modem_connect();
                    modem_raised = true;
                }
                alert_send_standalone();

                s_move_cooldown_secs =
                    s_move_cooldowns[s_move_alert_level];
                if (s_move_alert_level < 3) s_move_alert_level++;

                if (s_backup_seen && g_settings.backup_interval > 0) {
                    /* On the module the countdown is the backup interval's,
                     * and a car moved with its power cut is the case the
                     * four-hour ceiling below is for.  The setting is not
                     * lowered, so there is nothing to put back; only this
                     * countdown is cut, and never lengthened. */
                    if (telemetry_remaining >
                        MOVEMENT_TEMPORARY_ENGINE_OFF_INTERVAL) {
                        telemetry_remaining =
                            MOVEMENT_TEMPORARY_ENGINE_OFF_INTERVAL;
                    }
                } else if (g_settings.loop_interval == 0 ||
                           g_settings.loop_interval >
                               MOVEMENT_TEMPORARY_ENGINE_OFF_INTERVAL) {
                    if (s_saved_loop_interval < 0)
                        s_saved_loop_interval = g_settings.loop_interval;
                    g_settings.loop_interval =
                        MOVEMENT_TEMPORARY_ENGINE_OFF_INTERVAL;
                    telemetry_remaining =
                        MOVEMENT_TEMPORARY_ENGINE_OFF_INTERVAL;
                }
            } else if (alert_count > 0) {
                watchdog_kick();
                int reg = modem_get_network_status();
                if (reg != 1 && reg != 5) {
                    modem_connect();
                    modem_raised = true;
                }
                alert_send();
            }

            accel_read_baseline();
        }

        /* --- parked delivery retry --- */
        switch (parked_retry_poll(&park_retry, k_uptime_get(),
                                  modem_is_registered(), databuf_count(),
                                  PARKED_RETRY_SPACING_S)) {
        case PARKED_RETRY_SEND: {
            int64_t p0 = k_uptime_get();

            databuf_deliver(RESPONSE_TIMEOUT_MS, DRAIN_PARKED_MS, drain_woken);
            transport_close();
            /* Time spent here is not in `elapsed`: take it off the timed
             * countdown so the report stays where the key-off put it. */
            if (telemetry_remaining > 0) {
                telemetry_remaining -= (int)((k_uptime_get() - p0) / 1000);
            }
            break;
        }
        case PARKED_RETRY_LOST:
            /* Registration gone: the unregistered handling takes it from
             * here, and sends on the registration. */
            report_owed_set(&resend_owed, true);
            resend_owed_ms = k_uptime_get();
            break;
        case PARKED_RETRY_EXPIRED: {
            int gaps[PARKED_BACKOFF_MAX];
            int ng = parked_backoff_parse(PARKED_BACKOFF_MIN, gaps,
                                          PARKED_BACKOFF_MAX);

            parked_backoff_start(&park_bo, stay_anchor_ms, PARKED_RETRY_S,
                                 gaps, ng);
            if (!park_bo.active) {
                LOG_WRN("%d record%s still unanswered after %d s of retries — "
                        "modem off until the next timed report", databuf_count(),
                        databuf_count() == 1 ? "" : "s", PARKED_RETRY_S);
            }
            break;
        }
        default:
            break;
        }

        /* --- later parked attempts: the modem is down, so each brings it
         * up for one registration try, delivers the backlog (no new record)
         * and goes down again below.  Failing to register counts as a failed
         * attempt; nothing is owed on it, so the timed report is not pulled
         * forward by a late registration. */
        enum parked_backoff_act bo_act =
            parked_backoff_poll(&park_bo, k_uptime_get(), databuf_count(),
                                report_interval() > 0 ? telemetry_remaining
                                                      : INT_MAX,
                                PARKED_BACKOFF_SKIP_S);

        if (bo_act == PARKED_BACKOFF_ATTEMPT || bo_act == PARKED_BACKOFF_LAST) {
            int64_t p0 = k_uptime_get();
            int reg = modem_get_network_status();

            watchdog_kick();
            if (reg != 1 && reg != 5) {
                modem_connect();
            }
            modem_raised = true;
            if (modem_is_registered()) {
                databuf_deliver(RESPONSE_TIMEOUT_MS, DRAIN_PARKED_MS,
                                drain_woken);
                transport_close();
            }
            if (bo_act == PARKED_BACKOFF_LAST && databuf_count() > 0) {
                LOG_WRN("%d record%s still unanswered after the last parked "
                        "attempt — modem off until the next timed report",
                        databuf_count(), databuf_count() == 1 ? "" : "s");
            }
            if (telemetry_remaining > 0) {
                telemetry_remaining -= (int)((k_uptime_get() - p0) / 1000);
            }
        } else if (bo_act == PARKED_BACKOFF_EXHAUSTED) {
            LOG_WRN("%d record%s still unanswered, later parked attempts "
                    "dropped — modem off until the next timed report",
                    databuf_count(), databuf_count() == 1 ? "" : "s");
        }

        /* --- owed timed report --- */
        bool owed_now = false;      /* this pass's report is one that was owed */

        if (resend_owed && modem_is_registered()) {
            report_owed_set(&resend_owed, false);
            owed_now = true;
            if (report_interval() > 0) {
                LOG_WRN("registered — sending the timed report owed for "
                        "%lld s",
                        (k_uptime_get() - resend_owed_ms) / 1000);
#if IS_ENABLED(CONFIG_APP_DEBUG_NBIOT_TEST)
                if (modem_nbiot_fallback_on() && !g_debug_key_on_ms) {
                    g_debug_key_on_ms = k_uptime_get() + 90000;
                    LOG_WRN("NB-IoT test: key-on in 90 s");
                }
#endif
                telemetry_remaining = 0;
            } else if (alert_count > 0) {
                /* Timed reports are off, so no report would carry them. */
                LOG_WRN("registered — sending the %d alert%s owed",
                        alert_count, alert_count == 1 ? "" : "s");
                alert_send_standalone();
            }
        } else if (resend_owed && network_search_expired() &&
                   nbiot_fallback_start()) {
            /* Still owed: the same report, over NB-IoT if it gets through
             * before this second window runs out. */
        } else if (resend_owed && network_search_expired()) {
            /* The modem has had its APP_NETWORK_SEARCH_TIMEOUT and is still
             * not registered.  Whatever record there was is in the backlog
             * for the next report that gets through; nothing else keeps
             * the radio up, so it goes off until the next timed wake.  With
             * the NB-IoT fallback this is the second window running out,
             * and the fallback stays on for the timed wakes to come. */
            report_owed_set(&resend_owed, false);
            LOG_WRN("no registration %d s after bringing the radio up — "
                    "modem off until the next timed report",
                    modem_unregistered_s());
            transport_teardown();
            modem_power_off();
        }

        /* BACKUP_PWR changed while this pass was busy: the rail may be on its
         * way down, which the gates below would take for a flat battery.  The
         * next pass, at once, looks at that before it reports. */
        if (telemetry_remaining <= 0 && report_interval() > 0 &&
            !backup_wake && !restore_wake && bkp_changed()) {
            telemetry_remaining = 1;
            goto pass_end;
        }

        /* --- timer telemetry (and the report a backup or restore owes) --- */
        if ((telemetry_remaining <= 0 && report_interval() > 0) ||
            backup_wake || restore_wake) {
            /* The restore report goes out whatever the rail reads: it is one
             * record, and the only way the server hears the car supply is
             * back before the next timed wake. */
            bool forced = restore_wake;
            /* Only the interval's own report may be put off. */
            bool timed_only = !backup_wake && !restore_wake && !owed_now &&
                              !resend_owed && wake_at == 0;

            bool cut_report = backup_wake;

            backup_wake = false;
            restore_wake = false;
            report_owed_set(&resend_owed, false);
            /* The INA stays shut down: each read below and the record's
             * own in data.c start it for their ~25 ms of conversions. */
            float v = battery_read_voltage();
            battery_v = v;

            /* On the backup module the rail reads ~9 V, under both gates
             * below.  Those exist to spare a weak car battery; the pack is
             * there to be spent, and a unit that went quiet the moment its
             * power was cut would defeat it.  data.c raises the alert. */
            bool on_backup = battery_on_backup(v);
            if (on_backup) {
                LOG_INF("battery %.2fV: backup power, reporting", (double)v);
            }
            if (!on_backup && !forced && v > 0 && v < BATTERY_POWEROFF_LEVEL) {
                LOG_WRN("battery %.2fV < poweroff - lockout until the key is "
                        "on and the rail is back", (double)v);
                if (low_battery_lockout()) {
                    sleep_key_on();
                    return;
                }
                /* Recovered without a key: sleep as before. */
                sleep_accel_start();
                smart_power_reset(&s_smart);
                ign_before = ignition_read();
                telemetry_remaining = telemetry_interval_once();
                continue;
            }
            if (!on_backup && !forced && v > 0 && v < SLEEP_SAFETY_VOLTAGE) {
                LOG_WRN("battery %.2fV, skipping send", (double)v);
                hw_power_shutdown();
                /* A movement in this pass leaves the wake disarmed, and the
                 * next pass may be a long way off. */
                accel_read_baseline();
                accel_irq_enable();
                telemetry_remaining = telemetry_interval_once();
                continue;
            }

            enum smart_wake smart = smart_defer(v, timed_only);

            if (smart == SMART_WAKE_INTERRUPTED) {
                /* Straight to the next pass, which takes the wake and comes
                 * back to the report a second on.  Not by way of pass_end,
                 * whose re-arm would drop a latched movement wake.  The
                 * parked line reads off, so a key now on is seen there as a
                 * change even without its interrupt. */
                hw_power_shutdown();
                telemetry_remaining = 1;
                ign_before = 1;
                continue;
            }
            if (smart == SMART_WAKE_DEFER) {
                hw_power_shutdown();
                telemetry_remaining = telemetry_interval_once();
                goto pass_end;
            }

            /* Past the battery gates, so a wake that skipped the send
             * never starts a measurement.  Only the first pass of a report
             * sets it — a resend keeps the original wake's start. */
            if (wake_at == 0) {
                wake_at = woke_ms;
            }

            watchdog_kick();
            int reg = modem_get_network_status();
            if (reg != 1 && reg != 5) {
                modem_connect();
                /* Whatever the attach cost, or -1 if it never registered.
                 * Read straight after, before anything else can start a
                 * fresh search under it. */
                wake_attach_ms = modem_attach_ms();
            } else {
                /* Already registered — the search was paid for on an
                 * earlier pass of this same wake, so leave what it
                 * measured rather than calling this one free. */
                if (wake_attach_ms < 0) {
                    wake_attach_ms = 0;
                }
            }
            modem_update_cell_info();

            /* No position since boot means no record can be built, so a unit
             * restarted somewhere GNSS cannot reach would stay silent until
             * something moved it.  Search on timed wakes too, backing off so
             * one parked underground does not spend its battery on it.
             *
             * Only with a network to send the fix over.  A wake that could
             * not register used to run the receiver anyway — up to the cold
             * timeout, five minutes — for a record that could only go to
             * the backlog.  The search is left to the next wake that has a
             * network: the backoff counter only advances on those, so the
             * first of them searches, and a movement fix stays wanted. */
            bool registered = modem_is_registered();
            struct fix_search_in fix_in = {
                .on_backup = s_backup_seen || on_backup,
                .cut_report = cut_report,
                .registered = registered,
                .own_receiver = IS_ENABLED(CONFIG_APP_BOARD_HAS_EXT_GNSS),
                .wanted = s_move_needs_gps,
            };
            /* The back-off counts only the wakes it decides. */
            fix_in.first_fix_due = registered && !fix_in.on_backup &&
                                   !fix_in.wanted && !have_position() &&
                                   nofix_search_due();
            enum fix_search search = fix_search_for(&fix_in);
            bool search_gps = search != FIX_SEARCH_NONE;

            if (!registered && !search_gps) {
                LOG_INF("no registration — %s",
                        have_position()
                            ? "recording from the stored position for the backlog"
                            : "no position and no network to search for one");
            }

            /* An alert still waiting does not wait for the search too. */
            if (search == FIX_SEARCH_BACKUP && registered && alert_count > 0) {
                alert_send();
            }

            int64_t search_started_ms = k_uptime_get();

            if (search_gps) {
                /* the GPS antenna bias tee lives on the AUX domain */
                hw_domain_request(HW_DOMAIN_AUX, HW_DOMAIN_USER_GNSS);
                gnss_start();
                use_cached_gps = false;
            } else {
                use_cached_gps = true;
            }

            ignition = (char)ignition_read();
            read_udp_response = true;
            /* Before report_start() forgets it. */
            data_log_signal_ref(parked_signal_known(), s_smart.rsrp_dbm);
            smart_power_report_start(&s_smart);
            if (search == FIX_SEARCH_BACKUP) {
                /* No fix in the time allowed: the stored position goes. */
                force_record = true;
                collect_fix_wait_ms = BACKUP_FIX_WAIT_MS;
            }
            int record_len = collect_data(ignition);
            force_record = false;
            collect_fix_wait_ms = 0;
            if (record_len > 0) {
                wake_rec_id = data_last_rec_id();
                send_data();
                /* A wake that found the modem in PSM built this record before
                 * the radio was up, and a sleeping modem has no measurement to
                 * give, so the record went out without a signal reading.  The
                 * send has woken the radio: read it now, while the connection
                 * that carried the reply is still up, for the wake figure to
                 * carry to the server as ws=, filed against this record. */
                if (last_send_ok && !g_cell.signal_valid &&
                    modem_read_signal() == 0) {
                    wake_signal = true;
                    wake_rsrp_dbm = g_cell.rsrp_dbm;
                    wake_snr_db = g_cell.snr_db;
                    wake_band = g_cell.band;
                }
                if (last_send_ok && g_cell.signal_valid &&
                    g_cell.signal_ms >= woke_ms) {
                    /* The wake's reading, taken before the radio's load
                     * like the ones it will be compared with. */
                    smart_power_report_sent(&s_smart, k_uptime_get(),
                                            g_cell.rsrp_dbm,
                                            (int)(v * 1000.0f + 0.5f));
                }
                if (pending_server_cmd[0] != '\0') {
                    cmd_run(pending_server_cmd);
                    pending_server_cmd[0] = '\0';
                    if (alert_count > 0) alert_send();
                }
                /* Commands that answer with a report, and a reboot, ran
                 * nowhere on a parked wake: do_sleep() loops from wake to
                 * wake without passing the main loop's safe points.  The
                 * link that carried the reply is still up for the answer. */
                jobs_service();
                if (power_reboot) {
                    reboot_now();
                }
                if (!last_send_ok) {
                    modem_recover();
                }
            }
            /* Owed whether or not a record could be built.  A unit with no
             * stored position builds none, and used to leave the modem
             * searching with nothing polling for the registration that
             * would let it search for a fix: this is what makes the loop
             * look, every RESEND_POLL_S, for as long as the window allows. */
            if (!modem_is_registered()) {
                report_owed_set(&resend_owed, true);
                resend_owed_ms = k_uptime_get();
                /* Stop counting at the ceiling; the interval is capped
                 * there anyway and the count has nowhere useful to go. */
                if (NO_SIGNAL_MAX_INTERVAL > 0 &&
                    telemetry_interval() < NO_SIGNAL_MAX_INTERVAL) {
                    s_nosignal_wakes++;
                }
            } else {
                network_backoff_reset();
            }
            data_reset();
            data_log_signal_ref(false, 0);

            if (search_gps) {
                lastpos_settle();   /* a first fix after a boot, or a moved one */
                gnss_stop();
                hw_domain_release(HW_DOMAIN_AUX, HW_DOMAIN_USER_GNSS);
                s_move_needs_gps = false;
                if (s_fix_answer_due) {
                    /* Answer a requested fix with where it is, while the
                     * radio is still up to carry it. */
                    s_fix_answer_due = false;
                    if (g_gnss.valid &&
                        g_gnss.fix_uptime_ms >= search_started_ms) {
                        char msg[80];

                        snprintf(msg, sizeof(msg), "apple: %s,%s",
                                 g_gnss.lat_str, g_gnss.lon_str);
                        alert_enqueue(msg, 0);
                    } else {
                        alert_enqueue("gps fix: none found", 0);
                    }
                    if (alert_count > 0 && modem_is_registered()) {
                        alert_send();
                    }
                }
            }
            use_cached_gps = false;
            /* What the wake still has to deliver goes while the radio is up
             * for it — the replies to its sends, and any backlog — and what
             * goes unanswered is kept for the next one. */
            databuf_deliver(RESPONSE_TIMEOUT_MS, DRAIN_PARKED_MS, drain_woken);
            transport_close();

            /* An alert that went with the registration — the reject that
             * loses a datagram usually loses the registration too — is owed
             * like a report: the loop keeps the modem searching and sends it
             * the moment the network is back, not an hour on with the next
             * timed report.  On 2026-09-30 the bench's cut alert went at
             * 19:55:19 into exactly that and was never seen again.  One
             * unanswered with the network still up (a reply that never
             * came) waits for the next send, so a server that is not
             * answering is not asked again every RESEND_POLL_S.
             *
             * The same goes for records.  The check above runs before the
             * replies are waited for, so a registration lost while waiting
             * left the requeued record for the next timed wake: on
             * 2026-10-09 the parked car's 23:14 report went into a cause-9
             * reject 6 s after the send and reached the server at 00:15. */
            if ((alert_count > 0 || databuf_count() > 0) &&
                !resend_owed && !modem_is_registered()) {
                if (alert_count > 0) {
                    LOG_WRN("%d alert%s unsent with the network gone — owed "
                            "until it is back", alert_count,
                            alert_count == 1 ? "" : "s");
                } else {
                    LOG_WRN("%d record%s unanswered with the network gone — "
                            "owed until it is back", databuf_count(),
                            databuf_count() == 1 ? "" : "s");
                }
                report_owed_set(&resend_owed, true);
                resend_owed_ms = k_uptime_get();
            }

            /* Tell the server about a reverted update before asking it
             * for another one: a unit that goes straight back to sleep
             * after a revert would otherwise never get the report out. */
            fota_report_flush();
            install_report_flush();

            /* Run a server-indicated update now, while the modem is still
             * registered and GNSS is already stopped: the response that was
             * just processed (cmd_run above) may have advertised a newer
             * version via fota=<ver>.  No-op otherwise — no extra traffic on
             * an ordinary wake. */
            fota_check(FOTA_CTX_ASLEEP);

            hw_power_shutdown();
            telemetry_remaining = telemetry_interval_once();
            if (s_nosignal_wakes > 0) {
                LOG_WRN("no network on %d consecutive wake%s — next timed "
                        "report in %ds", s_nosignal_wakes,
                        s_nosignal_wakes == 1 ? "" : "s", telemetry_remaining);
            }
            if (s_backup_seen && g_settings.backup_interval > 0) {
                LOG_INF("on backup power: next timed report in %ds",
                        telemetry_remaining);
            }
        }

pass_end:
        /* A timed report that got the backlog through ends the retry. */
        if (park_retry.active && databuf_count() == 0) {
            park_retry.active = false;
        }
        /* power modem back off if any alert or telemetry path woke it —
         * except with a timed report owed on a search still inside its
         * window, or on a registration that has just arrived: the next
         * pass, at most RESEND_POLL_S away, sends it first */
        if (sleep_modem_release(modem_raised, resend_owed || park_retry.active)) {
            console_resume();
            transport_teardown();
            modem_sleep();
        }

        /* The report is done with — sent, or given up on — and the modem is
         * down, so this is the whole cost of the wake.  Held for the next
         * record to carry, tagged with the record this one produced; see
         * wake_pending.  A wake that built no record at all (no position
         * since boot, nothing to send) has nothing to attribute the figure
         * to, so it is logged and dropped rather than filed against some
         * other record. */
        if (wake_at != 0 && !resend_owed) {
            int64_t awake_ms = k_uptime_get() - wake_at;

            console_resume();
            if (wake_rec_id != 0) {
                wake_pending.rec_id = wake_rec_id;
                wake_pending.ms = awake_ms;
                wake_pending.attach_ms = wake_attach_ms;
                wake_pending.signal = wake_signal;
                wake_pending.rsrp_dbm = wake_rsrp_dbm;
                wake_pending.snr_db = wake_snr_db;
                wake_pending.band = wake_band;
                LOG_INF("timed wake done: %lld ms awake, %d ms of it "
                        "attaching (record %u)",
                        awake_ms, wake_attach_ms, wake_rec_id);
            } else {
                LOG_INF("timed wake done: %lld ms awake, no record to "
                        "attribute it to", awake_ms);
            }
            wake_at = 0;
            wake_rec_id = 0;
            wake_attach_ms = -1;
            wake_signal = false;
        }

        /* Did the modem we left registered actually go to sleep?  One that
         * stays registered without entering PSM is indistinguishable from a
         * working one in telemetry — same fast wake, same absent attach — and
         * draws milliamps rather than microamps out of a parked vehicle
         * battery.  So it is checked rather than assumed, and the failure
         * falls back to the CFUN=0 this replaced.
         *
         * The window is the active timer the modem has to run down plus a
         * grace period, and it runs from the radio's last activity as
         * modem.c records it, never from an earlier pass: a deadline set
         * while the modem slept used to fall due on the pass of the next
         * timed report, a second after the send had woken it, and so
         * powered off a modem that PSM was working on.  Nothing here infers
         * PSM from being registered — that is exactly the pair this cannot
         * tell apart from outside. */
        if (IS_ENABLED(CONFIG_APP_PSM_SLEEP) && network_ready &&
            modem_psm_granted() && !modem_psm_asleep() &&
            modem_radio_quiet_ms() >=
                (int64_t)(CONFIG_APP_PSM_ACTIVE_S +
                          CONFIG_APP_PSM_SLEEP_GRACE_S) * 1000) {
            console_resume();
            LOG_WRN("PSM granted but the modem is still awake %ds after its "
                    "last radio activity — powering it off instead",
                    CONFIG_APP_PSM_ACTIVE_S + CONFIG_APP_PSM_SLEEP_GRACE_S);
            transport_teardown();
            modem_power_off();
        }

        /* re-read baseline and re-arm accel interrupt before next sleep cycle.
         * The re-arm sleeps ~0.5 s and logs nothing that works: the console
         * goes down first rather than at the wait. */
        console_suspend();
        accel_read_baseline();
        accel_irq_enable();

        /* re-check ignition before going back to sleep.  A backup wake only
         * counts once the line has been off for BACKUP_CONFIRM_MS, so a line
         * on here is a key, whatever woke this pass. */
        ign_now = ignition_read();
        if (ign_now == 0) {
            console_resume();
            LOG_INF("wake: ignition ON");
            atomic_set(&s_report_owed, 0);
            ignition = 0;
            s_key_wake = true;
            movement_reset();
            ign_irq_disable();
            bkp_irq_disable();
            accel_irq_disable();
            LOG_INF("wake: INA228 wake");
            hw_power_wake();
            LOG_INF("wake: aux power on");
            hw_aux_power_on();
            led_on();
            nbiot_fallback_end();
            LOG_INF("wake: modem connect");
            modem_connect();
            LOG_INF("wake: GNSS start");
            gnss_start();
            s_state = STATE_IDLE;
            return;
        }
        ign_before = ign_now;
    }
}

/* ========================================================================= */
/*  STATE_IGNITION_SLEEP — ignition ON, engine OFF, watching for engine      */
/* ========================================================================= */
/* Between reports everything is down but the modem (left registered, in PSM
 * where the network grants it), the GNSS backup supply and the interrupts:
 * the key going off, and an impact.  The rail is looked at every
 * VOLTAGE_POLL_INTERVAL for the engine starting.
 *
 * Each report takes a fresh fix, a hot start while the backup supply is up.  One
 * that finds none halves the searching, down to every 16th report, and those
 * in between go from the last position. */
#define IGN_SLEEP_FIX_STEP_MS  5000
#define IGN_SLEEP_FIX_STEPS    3
/* Shorter intervals than this leave no room to sleep in. */
#define IGN_SLEEP_MIN_S        30
/* Awake this long after the key-on record, for the engine to be started. */
#define IGN_SLEEP_GRACE_MS     15000

/* The key off wakes it, where a parked unit's wait is for the key on.  Armed
 * for that level only: the key-on level holds here, and would fire at once. */
static void ign_off_irq_enable(void)
{
    if (IS_ENABLED(CONFIG_APP_IGN_PULSED_PULLUP)) {
        /* A pull-up held against the on FET costs ~250 uA: leave the pin
         * released and let the wait's 5 s rail poll find the key off. */
        gpio_pin_interrupt_configure(hw_gpio0, PIN_IGN_SENSE, GPIO_INT_DISABLE);
        ignition_sense_hold(false);
        return;
    }
    ign_irq_arm(GPIO_INT_LEVEL_HIGH);
}

/* databuf_deliver()'s stop test. */
static bool drain_ign_sleep(void)
{
    return ignition_read() != 0 ||
           battery_read_voltage() >= ENGINE_RUNNING_VOLTAGE;
}

/* The receiver and the other rails go down.  Any reply still owed is waited
 * for first, with the receiver's rail up: one that turns the backup supply off
 * would otherwise drop it for a moment and lose what it keeps. */
static void ign_sleep_down(bool *accel_low)
{
    lastpos_settle();
    gnss_stop();
    databuf_deliver(RESPONSE_TIMEOUT_MS, DRAIN_PARKED_MS, drain_ign_sleep);
    transport_close();
    if (pending_server_cmd[0] != '\0') {
        cmd_run(pending_server_cmd);
        pending_server_cmd[0] = '\0';
        if (alert_count > 0) alert_send();
    }
    hw_can_power_off();
#if IS_ENABLED(CONFIG_APP_KLINE_OBD)
    obd_close();
#endif
    proge_mode_off();
    hw_gnss_backup_key_on();
    hw_aux_power_off();
    hw_power_shutdown();
    led_all_off();

    if (!*accel_low && accel_available()) {
        crash_irq_disable();
        accel_crash_low_power();
        accel_crash_int_enable(CRASH_THRESHOLD_MG);
        atomic_clear(&s_accel_int_flag);
        *accel_low = true;
    }
}

/* Until the next report, rail look, key-off or impact.  The level interrupts
 * disarm themselves, so they are armed here every time. */
static void ign_sleep_wait(int64_t ms, bool accel_low)
{
    k_sem_reset(&s_wake_sem);
    atomic_clear(&s_ign_int_flag);
    ign_off_irq_enable();
    if (accel_low) {
        atomic_set(&s_accel_level_armed, 1);
        gpio_pin_interrupt_configure(hw_gpio0, PIN_ACC_INT1,
                                     GPIO_INT_LEVEL_HIGH);
        if (atomic_get(&s_accel_int_flag)) {
            k_sem_give(&s_wake_sem);
        }
    }
    io_exp_int_clear();     /* see do_sleep */
    console_suspend();
    (void)k_sem_take(&s_wake_sem, K_MSEC(CLAMP(ms, 1, WATCHDOG_SLEEP_SLICE_S * 1000)));
    watchdog_kick();
}

static void ign_sleep_up(void)
{
    console_resume();
    hw_power_wake();
    hw_aux_power_on();
    gnss_start();
}

/* Back to what the main loop, or do_sleep(), expects. */
static void ign_sleep_leave(bool down, bool accel_low)
{
    ign_irq_disable();
    atomic_clear(&s_ign_int_flag);
    if (down) {
        ign_sleep_up();
    }
    if (accel_low) {
        atomic_clear(&s_accel_level_armed);
        gpio_pin_interrupt_configure(hw_gpio0, PIN_ACC_INT1, GPIO_INT_DISABLE);
        accel_disable_wake_int();
        crash_irq_enable();
    }
    led_on();
}

static void do_ignition_sleep(void)
{
    LOG_INF("ignition sleep (ign=ON, engine=OFF)");
    data_gap_reset();
    led_all_off();
    int64_t last_voltage_ms = k_uptime_get();
    int64_t last_send_ms    = k_uptime_get();
    bool    down = false;           /* rails and receiver down */
    bool    accel_low = false;
    unsigned fix_every = 1;         /* reports per search */
    unsigned fix_in = 0;            /* reports until the next */

    for (;;) {
        watchdog_kick();
        if (atomic_get(&s_accel_int_flag)) {
            console_resume();
            crash_check();
        }
        if (disable_requested) {
            console_resume();
            ign_sleep_leave(down, accel_low);
            s_state = STATE_IDLE;       /* the main loop shuts down */
            return;
        }
#if IS_ENABLED(CONFIG_APP_KLINE_OBD)
        /* While awake only: the session is closed for the wait, and each
         * report opens one of its own. */
        if (!down) {
            obd_service();
        }
#endif

        ignition = (char)ignition_read();
        if (ignition != 0) {
            console_resume();
            /* The sense drops out while the starter turns. */
            if (ign_back_from_crank()) {
                continue;
            }
            LOG_INF("ignition OFF — sending final position");
            if (down) {
                hw_power_wake();
            }
            use_cached_gps = true;
            read_udp_response = false;
            /* Report even with no cached fix — the point of this record is
             * the ignition state, not the position. */
            force_record = true;
            int have_record = collect_data(ignition);
            force_record = false;
            gnss_stop();
            if (have_record > 0) {
                /* The socket stays: do_sleep() collects the reply, which
                 * is what says this record arrived. */
                send_data();
                data_reset();
            }
            previous_ignition = ignition;
            ign_irq_disable();
            atomic_clear(&s_ign_int_flag);
            if (accel_low) {
                atomic_clear(&s_accel_level_armed);
                gpio_pin_interrupt_configure(hw_gpio0, PIN_ACC_INT1,
                                             GPIO_INT_DISABLE);
            }
            s_state = STATE_SLEEP;
            return;
        }

        int64_t now = k_uptime_get();
        if (now - last_voltage_ms >= VOLTAGE_POLL_INTERVAL * 1000) {
            bool look = true;

            last_voltage_ms = now;
            if (down) {
                /* One conversion; the averaged reading only to confirm. */
                look = battery_poll_voltage() >= ENGINE_RUNNING_VOLTAGE;
                if (look) {
                    hw_power_wake();
                }
            }
            if (look) {
                battery_v = battery_read_voltage();
                if (engine_is_running()) {
                    console_resume();
                    engine_running = true;
                    LOG_INF("engine started (%d rpm, %.2fV)",
                            engine_rpm_or_na(), (double)battery_v);
                    ign_sleep_leave(down, accel_low);
                    s_state = STATE_IDLE;
                    return;
                }
                if (down) {
                    hw_power_shutdown();
                }
            }
        }

        now = k_uptime_get();
        if (now - last_send_ms >= IGNITION_ON_SLEEP_INTERVAL * 1000) {
            bool search = !have_position() || fix_in == 0;
            bool got = false;
            bool was_down = down;

            last_send_ms = now;     /* the search is part of the interval */
            if (down) {
                console_resume();
                hw_power_wake();
                if (search) {
                    ign_sleep_up();
                    down = false;
                }
            }
            for (int i = 0; search && !got && i < IGN_SLEEP_FIX_STEPS; i++) {
                struct gnss_fix fix = {0};

                got = gnss_collect(was_down ? IGN_SLEEP_FIX_STEP_MS : 2000,
                                   &fix) == 0 && fix.valid;
                if (got) {
                    g_gnss = fix;
                }
                if (!was_down || drain_ign_sleep()) {
                    break;      /* it was running anyway, or something wants us */
                }
            }
            if (ignition_read() != 0) {
                down = false;
                continue;
            }
            if (!search) {
                fix_in--;
            } else {
                fix_every = got ? 1 : MIN(fix_every * 2, 16u);
                fix_in = fix_every - 1;
            }
            use_cached_gps = true;
            read_udp_response = true;
            /* A failed fix leaves the last position to report from, or, with
             * none yet, a record without one: the wait for a fix does not
             * keep the unit silent. */
            force_record = have_position();
            record_no_position = !have_position() &&
                                 CONFIG_APP_KEYON_NOFIX_SEND_S > 0;
            int have_record = collect_data(ignition);

            force_record = false;
            record_no_position = false;
            if (have_record > 0) {
                gnss_stop();
                /* The socket stays open for the replies — see send_data(). */
                send_data();
                data_reset();
                if (pending_server_cmd[0] != '\0') {
                    cmd_run(pending_server_cmd);
                    pending_server_cmd[0] = '\0';
                    if (alert_count > 0) alert_send();
                }
                if (!last_send_ok) modem_recover();
                if (!down) {
                    gnss_resume();
                }
#if IS_ENABLED(CONFIG_APP_KLINE_OBD)
                obd_service();
#endif

                /* The response just processed may have advertised a newer
                 * firmware (fota=<ver>); no-op otherwise.  It hands the
                 * receiver back running, so its rail has to be up. */
                if (down && fota_check_requested()) {
                    ign_sleep_up();
                    down = false;
                }
                fota_check(FOTA_CTX_AWAKE);

                /* Or asked for installation mode: the main loop takes it up.
                 * The same way out for an engine the record found running. */
                if (install_pending() || disable_requested || engine_running) {
                    ign_sleep_leave(down, accel_low);
                    s_state = STATE_IDLE;
                    return;
                }
            }
            if (down) {
                /* Reported from the last position, its rail never up. */
                ign_sleep_down(&accel_low);
            }
        }

        /* Without a position yet the receiver stays up to find one. */
        if (have_position() && IGNITION_ON_SLEEP_INTERVAL >= IGN_SLEEP_MIN_S) {
            if (!down) {
                ign_sleep_down(&accel_low);
                down = true;
                continue;       /* the key or the rail may have moved meanwhile */
            }
            int64_t t = k_uptime_get();

            ign_sleep_wait(MIN(last_send_ms + IGNITION_ON_SLEEP_INTERVAL * 1000 - t,
                               last_voltage_ms + VOLTAGE_POLL_INTERVAL * 1000 - t),
                           accel_low);
        } else {
            if (down) {
                ign_sleep_up();
                down = false;
            }
            status_delay(1000);
        }
    }
}

/* ========================================================================= */
/*  main                                                                     */
/* ========================================================================= */
#if IS_ENABLED(CONFIG_APP_KLINE_DISCOVER)
static int kline_boot_res = -ENODATA;
static struct kline_discovery kline_boot_disc;
#endif

#if IS_ENABLED(CONFIG_APP_KLINE_DTC_REPORT)
/* Read the ECU's stored fault codes and queue them for the server, which
 * diffs the set against what it holds and alerts on codes appearing and
 * clearing.  Sent as its own "D," line rather than folded into a telemetry
 * record, because the server treats it as the device's complete current set
 * and must not infer one from a record that happens to lack the field.
 *
 * A failed read sends nothing at all: an empty report means "no codes
 * stored", so reporting one after a timeout would wrongly clear faults that
 * are still there. */
#endif

/* Every datagram and the update check carry the IMEI.  Reading it needs no
 * network. */
static void read_imei(void)
{
    char imei[32] = {0};

    if (modem_get_imei(imei, sizeof(imei)) == 0) {
        strncpy(g_settings.imei, imei, sizeof(g_settings.imei) - 1);
        LOG_INF("imei=%s", g_settings.imei);
    }
}

/* Every part of the board into its off state and every interrupt off, for
 * installation mode and for a disabled unit.  Safe on hardware already off. */
static void park_board_off(void)
{
    atomic_set(&s_report_owed, 0);
    crash_irq_disable();
    accel_irq_disable();        /* INT1 off, routing cleared ... */
    accel_power_down();         /* ... and both sensors in power-down */
    bkp_irq_disable();
    ign_irq_disable();
    hw_can_power_off();
#if IS_ENABLED(CONFIG_APP_KLINE_OBD)
    obd_close();                /* StopCommunication before the rails go */
#endif
    proge_mode_off();
    hw_aux_power_off();
    hw_domain_all_off();
    hw_gnss_backup_drop();
#if IS_ENABLED(CONFIG_APP_BOARD_HAS_EXTIO)
    extio_set(1, false);
    extio_set(2, false);
#endif
    led_all_off();
    led_enable(false);
#if IS_ENABLED(CONFIG_APP_BOARD_HAS_EXT_FLASH)
    extflash_park();
#endif
    hw_power_shutdown();
    io_exp_int_clear();
}

#if IS_ENABLED(CONFIG_APP_INSTALL_MODE)
/* Installation mode's parking of a board that has had no bring-up: a reset that
 * was not a power-on, during the mode's hour.  The board under the module is
 * still this image's own, and the reset left its enables undriven. */
static void install_park_after_reset(void)
{
    if (hw_gpio_init()) {
        return;
    }
    hw_domain_init();
    hw_gnss_backup_drop();
#if IS_ENABLED(CONFIG_APP_BOARD_HAS_EXTIO)
    extio_init();
#endif
#if IS_ENABLED(CONFIG_APP_BOARD_HAS_EXT_FLASH)
    extflash_init();            /* into deep power-down */
#endif
    if (hw_power_init() == 0) {
        hw_power_shutdown();
    }
    if (hw_accel_init() == 0) {
        accel_power_down();
    }
    io_exp_int_clear();
}

/* A request for installation mode, taken up while the tracker is running: say
 * what is still owed, put every part of the board into its off state, and hand
 * over to install_run(), which leaves only by restarting.  Everything here is
 * safe to do to hardware already off, since the request can come in from the
 * sleep loop. */
static void install_start(void)
{
    console_resume();
    if (!install_accept()) {
        return;
    }
    /* While the modem is up and the flash backlog can still be read.  The
     * sleep loop may have powered it off since the reply that asked. */
    gnss_stop();
    if (!modem_is_registered()) {
        (void)modem_connect();
    }
    (void)alert_send_standalone();
    databuf_deliver(RESPONSE_TIMEOUT_MS, DRAIN_PARKED_MS, NULL);

    park_board_off();
    install_run(true);
}
#endif

/* -- disable unit ---------------------------------------------------------- */

static bool disable_exchange(const char *line)
{
    static char resp[256];      /* static: see s_reply in transport.c */

    watchdog_kick();
    if (!modem_is_registered()) {
        (void)modem_connect();
    }
    if (transport_send((const uint8_t *)line, strlen(line)) != 0) {
        k_msleep(2000);
        return false;
    }
    int n = transport_recv_response(resp, sizeof(resp), RESPONSE_TIMEOUT_MS);

    watchdog_kick();
    return n > 0;
}

/* The reply said du=1: tell the server, switch everything off and enter nRF
 * System OFF with no wake source.  Only a reset brings the unit back.  The
 * watchdog stops with the rest of the chip in System OFF. */
static FUNC_NORETURN void disable_shutdown(void)
{
    console_resume();
    LOG_INF("disabled by the server: shutting down until reset");
    gnss_stop();
    transport_set_streaming(false);
    if (!modem_is_registered()) {
        (void)modem_connect();
    }
    databuf_deliver(RESPONSE_TIMEOUT_MS, DRAIN_PARKED_MS, NULL);
    alert_enqueue("unit disabled: shutting down", 0);
    (void)alert_send_standalone();
    (void)disable_confirm(disable_exchange);

    watchdog_kick();
    transport_close();
    transport_teardown();
    modem_power_off();
    (void)nrf_modem_lib_shutdown();
    watchdog_kick();

    park_board_off();
    hw_gnss_backup_drop();
    /* No pull on the ignition sense, and nothing left that can wake. */
    ignition_sense_hold(false);
    gpio_pin_configure(hw_gpio0, PIN_IGN_SENSE, GPIO_DISCONNECTED);
    for (uint32_t pin = 0; pin < 32; pin++) {
        nrf_gpio_cfg_sense_set(pin, NRF_GPIO_PIN_NOSENSE);
    }
    console_suspend();
    sys_poweroff();
}

int main(void)
{
    LOG_INF("=== l0destar firmware boot (v%s, board %s) ===",
            fota_version(), fota_board_id());

    /* Why this boot happened, on the console, now.  It also rides out with
     * the first record as rst=, but a unit that resets during bring-up
     * never gets that far — which is exactly when the answer matters, and
     * is how a reset loop hides what is resetting it.  Reading it here does
     * not consume it: both accessors cache, so the record still carries it.
     *
     * "on probation" means MCUboot swapped this image in as a test and will
     * take it back out unless the bring-up below completes. */
    {
        const char *rst = dbglog_reset_cause();

        LOG_INF("reset cause: %s%s", rst ? rst : "(none reported)",
                fota_image_on_probation() ? " — image on probation" : "");
    }

    /* Before anything that can take time, and long before the radio.
     *
     * It used to be armed at the end of bring-up, after the modem connect
     * and the A-GNSS fetch, some eleven seconds in.  That is too late in
     * both directions.  The nRF watchdog cannot be stopped once started and
     * survives a soft reset, so a unit that reboots for any reason — a FOTA
     * swap, a fatal error — comes up with the previous image's watchdog
     * still counting down its 12 s window and nothing feeding it until the
     * app takes ownership.  Bring-up is longer than the window, so the boot
     * dies at the same point every time, which is a reset loop that no
     * amount of reflashing over the air can break: the new image never
     * lives long enough to confirm itself and MCUboot reverts it.
     *
     * Taking ownership here instead feeds the stale watchdog within a
     * couple of hundred milliseconds (task_wdt allocates the same hardware
     * channel the previous image did, so the reload lands on the running
     * one), and everything slow below already kicks as it waits. */
    if (!APP_HARNESS_BUILD) {
        watchdog_init();
    }

    /* Before anything tries to update again: work out whether the update
     * staged before the last reboot is the one now running.  It queues an
     * alert and a line for the server if MCUboot reverted it, which is what
     * stops a bad image being downloaded over and over with the engine
     * off — the one failure mode of this that flattens a car battery. */
    fota_verdict_on_boot();

#if defined(CONFIG_APP_PROVISION_MODE)
    /* Provisioning build (prov.conf): bring up the modem library so the AT
     * Host library can bridge nrfcloud-utils <-> modem (AT%KEYGEN, cert
     * install) for nRF Cloud onboarding, then idle.  No LTE needed.  After
     * onboarding, reflash the normal build — the device key/cert persist in
     * modem NVM at CONFIG_NRF_CLOUD_SEC_TAG. */
    printk("\n*** PROVISIONING MODE — AT host ready; run nrfcloud-utils ***\n");
    (void)modem_init();
    for (;;) {
        k_sleep(K_FOREVER);
    }
#endif

    if (crypto_init()) {
        LOG_ERR("crypto init failed — halting");
        return 0;
    }
    settings_load();
    lastpos_init();

#if IS_ENABLED(CONFIG_APP_INSTALL_MODE)
    /* Restarted in installation mode.  After a power cycle the carrier board
     * may have been changed, and this image was built for the old one, so
     * nothing below here runs -- no GPIO set up, no rail, expander, flash chip
     * or sensor (led.c held back the LEDs).  After any other reset the board is
     * the same one, and is only parked again.  Never returns. */
    if (install_held_boot()) {
        if (!install_swapped()) {
            install_park_after_reset();
        }
        install_run(false);
    }
#endif

    if (hw_gpio_init()) {
        LOG_ERR("gpio init failed — halting");
        return 0;
    }

    hw_domain_init();
#if IS_ENABLED(CONFIG_APP_BOARD_HAS_EXTIO)
    extio_init();           /* off until the server's first reply says */
#endif
#if IS_ENABLED(CONFIG_APP_BOARD_HAS_EXT_FLASH)
    /* The flash into deep power-down, where it stays until the backlog needs
     * it: in standby it would draw 5 to 24 uA for as long as the unit is up.
     * Done whether or not the backlog is built, so a chip nobody uses is not
     * left awake.  Its ID is read on the way, once; databuf_flash_report()
     * below says what it found. */
    extflash_init();
#endif
    hw_aux_power_on();
    k_msleep(10);

#if IS_ENABLED(CONFIG_APP_LTE_POWER_TEST)
    /* LTE TX power / brown-out rig: idles with LED1 on, blasts uplink
     * traffic on ENTER.  Skips the self-test and every peripheral the
     * radio doesn't need.  Never returns. */
    lte_power_test_run();
#endif

    /* Tests 1 and 2 of the board test walk the same rails interactively, so
     * at boot the self-test would only cycle them a second time and bury the
     * operator's prompt under its own log. */
    if (!IS_ENABLED(CONFIG_APP_BOARD_TEST)) {
        hw_selftest();
    }

    /* A part on the I2C bus that did not answer.
     *
     * The warnings already reach the captured log, but a log line is
     * something you find after going to look, and these are silent losses of
     * what the device is for: with no accelerometer there is no movement,
     * impact or tow detection, and with no INA228 there is no battery
     * voltage — which the low-battery alert, the sleep safety gate and the
     * engine-running fallback all read.  The unit carries on reporting
     * position exactly as though it were whole, so without an alert nothing
     * would ever say otherwise.  Seen on a new bench build on 2026-09-24,
     * where the INA228 did not ACK while the accelerometer on the same bus
     * was fine.
     *
     * Queued, not sent: the radio is not up yet, so these ride out with the
     * first record.  Once per boot — there is no persistent store to
     * remember having said it, so a board with a dead part reports again
     * after every restart, FOTA reboots included. */
    if (hw_power_init()) {
        LOG_WRN("INA2x8 init failed — voltage unavailable");
        alert_enqueue("INA2x8 not responding (I2C): no battery voltage",
                      CONFIG_APP_HW_FAULT_PRIORITY);
    }
    if (hw_accel_init()) {
        LOG_WRN("accel init failed — readings unavailable");
        alert_enqueue("accelerometer not responding (I2C): no movement, "
                      "impact or tow detection",
                      CONFIG_APP_HW_FAULT_PRIORITY);
    }
    if (hw_can_init())    LOG_WRN("CAN controller init failed");
    /* The flash chip, the same way: its ID was read by extflash_init() above
     * or, on a bus shared with the CAN controller, when that rail first came
     * up (the self-test and the CAN init above).  One line if it answered; if
     * not, the warning and the queued alert the parts above get.  Nothing on a
     * build without the flash tier. */
    databuf_flash_report();
    if (IS_ENABLED(CONFIG_APP_BOARD_HAS_L_SENSE) && kline_l_sense_init()) {
        LOG_WRN("L sense init failed — no L-line short detection");
    }

#if IS_ENABLED(CONFIG_APP_BOARD_TEST)
    /* Interactive bring-up rig (board_test.sh): walks the operator through
     * every fitted subsystem over the console, then parks.  Never returns. */
    board_test_run();
#endif

#if IS_ENABLED(CONFIG_APP_ACCEL_TEST)
    if (accel_available()) {
        printk("\n*** ACCEL TEST — streaming at 10 Hz ***\n");
        printk("ax,ay,az,gx,gy,gz,temp\n");
        for (;;) {
            int ax, ay, az, gx = 0, gy = 0, gz = 0;
            float temp = 0;
            accel_read(&ax, &ay, &az);
            accel_read_gyro(&gx, &gy, &gz);
            accel_read_temp(&temp);
            printk("%d,%d,%d,%d,%d,%d,%.1f\n",
                   ax, ay, az, gx, gy, gz, (double)temp);
            k_msleep(100);
        }
    }
#endif

#if IS_ENABLED(CONFIG_APP_L_SENSE_TEST)
    kline_l_sense_test();   /* streams the L-line sense; never returns */
#endif

#if IS_ENABLED(CONFIG_APP_CAN_BENCH)
    can_bench_run();   /* host-driven CAN test target; never returns */
#endif

#if IS_ENABLED(CONFIG_APP_CAN_TEST)
    hw_can_test();
    printk("CAN test complete — halting.\n");
    for (;;) { k_msleep(10000); }
#endif

#if IS_ENABLED(CONFIG_APP_VOLTAGE_TEST)
    printk("\n*** VOLTAGE TEST — streaming INA228 VBUS at 2 Hz ***\n");
    if (!hw_power_available()) {
        printk("INA2x8 not available — nothing to read.\n");
    }
    for (;;) {
        float v = battery_read_voltage();
        if (v < 0.0f) {
            printk("read failed\n");
        } else {
            printk("VBUS=%.3f V\n", (double)v);
        }
        k_msleep(500);
    }
#endif

#if IS_ENABLED(CONFIG_APP_IGN_TEST)
    printk("\n*** IGNITION TEST — ignition state at 2 Hz (%s pull-up) ***\n",
           IS_ENABLED(CONFIG_APP_BOARD_IGN_EXT_PULLUP) ? "external" :
           IS_ENABLED(CONFIG_APP_IGN_PULSED_PULLUP) ? "pulsed internal" :
           "internal");
    for (int prev = -1;;) {
        int v = ignition_read();    /* 0 = ON (active low) */

        printk("%8lld ms  ign=%s%s\n", k_uptime_get(), v == 0 ? "ON" : "OFF",
               prev >= 0 && v != prev ? "  <-- changed" : "");
        prev = v;
        k_msleep(500);
    }
#endif

#if IS_ENABLED(CONFIG_APP_KLINE_TEST)
    kline_test();
    printk("K-line test complete — halting.\n");
    for (;;) { k_msleep(10000); }
#endif

#if IS_ENABLED(CONFIG_APP_KLINE_DISCOVER)
    /* One-shot investigation of an unknown vehicle: hunt the protocol,
     * rate and ECU addresses, ask each responder what it supports, and
     * finish with a summary and a suggested local.conf.  Slow and noisy by
     * design — run it once per vehicle, then configure the runtime path
     * from what it prints.  Parks afterwards so the console log survives:
     * going on to the modem would let the power-on FOTA check swap this
     * image out mid-investigation. */
    kline_boot_res = kline_discover(&kline_boot_disc);

    while (1) {
        status_delay(1000);
    }
#endif

    LOG_INF("ignition=%s battery=%.2fV",
            ignition_read() == 0 ? "ON" : "OFF",
            (double)battery_read_voltage());

    if (modem_init()) {
        LOG_ERR("modem init failed");
        return 0;
    }
    modem_on_registered(on_registered);
    /* Before connecting: a modem that registers after the start-up wait would
     * otherwise leave the IMEI unset, and every send dropped, for the whole
     * boot. */
    read_imei();
    if (modem_provision_tls()) {
        LOG_ERR("TLS provisioning failed");
        return 0;
    }
    if (gnss_init()) {
        LOG_ERR("gnss init failed");
        return 0;
    }
    /* The external receiver (v4.0) has no assistance to fetch. */
    if (!IS_ENABLED(CONFIG_APP_BOARD_HAS_EXT_GNSS) && agnss_init()) {
        LOG_WRN("A-GNSS init failed — will run without assistance");
    }

    led_boot_animation();
    if (modem_connect() == 0) {
        if (g_settings.imei[0] == '\0') {
            read_imei();   /* the read above failed */
        }
        transport_open();
        transport_teardown();
    }

    /* Fetch assistance while the radio is entirely LTE's.  GNSS and LTE
     * share one RF front-end, so doing this during a cold search — which is
     * where it used to happen, from inside gnss_collect() — starves the TLS
     * handshake and times out.  Full assistance rather than a targeted
     * request, because the receiver has not started yet and so has not asked
     * for anything specific. */
    if (modem_is_registered()) {
        if (!IS_ENABLED(CONFIG_APP_BOARD_HAS_EXT_GNSS) && agnss_fetch(NULL)) {
            LOG_WRN("A-GNSS fetch failed — first fix will take longer");
        }
        /* And the cell context, in the same window and for the same reason.
         * Left to STATE_GPS_COLLECT, where it would otherwise first run, it
         * happens with the receiver already started — which is the "radio
         * busy" a connection evaluation refuses outright and a neighbour
         * scan has to compete with.  So the one reading a boot takes, which
         * after an update is the first thing the server hears, would be the
         * worst of the run.  Costs a few AT commands on an ordinary build;
         * only the diagnostics make it slow, and only where asked for. */
        modem_update_cell_info();
    } else if (ignition_read() != 0) {
        /* Key off and no network: a fix could not be sent, so the receiver
         * is not started and the unit goes to sleep with the modem left
         * searching for what remains of APP_NETWORK_SEARCH_TIMEOUT.  The
         * sleep loop sends the first record, and runs the power-on update
         * check, if the modem registers in that time; otherwise the timed
         * wakes take over, and the first of those with a network searches
         * for the fix.  Before this the main loop idled below with GNSS
         * and the modem both searching until the network came, however
         * long that took. */
        LOG_WRN("no network with the ignition off — sleeping, GNSS not started");
        s_state = STATE_SLEEP;
    } else {
        LOG_INF("no network yet — skipping A-GNSS, GNSS will ask later");
    }

    /* Before the receiver starts, while the radio is entirely LTE's. */
    boot_checkin();

    if (s_state != STATE_SLEEP) {
        gnss_start();
    }

#if IS_ENABLED(CONFIG_APP_KLINE_TELEMETRY) || \
    IS_ENABLED(CONFIG_APP_DEAD_RECKONING)
    /* Poll the ECU about once a second while waiting for a fix, which is
     * where most of a cycle goes: the record built after the fix then
     * costs no bus time, and engine RPM is sampled across the cycle rather
     * than once per record.  And drain the IMU FIFO into the dead
     * reckoning, which a wait as long as LTE can make it would otherwise
     * overrun.  And look for a hold, which is a wait with no fixes in it. */
    gnss_set_tick(fix_wait_tick);
#endif
#if IS_ENABLED(CONFIG_APP_KLINE_TELEMETRY)
    obd_alert_init();
#endif

    crash_irq_enable();

    s_last_send_ms = k_uptime_get();

    /* Everything above got through without hanging or faulting, so a freshly
     * swapped image has proved itself enough to keep.  Until this runs, an
     * update is still on probation and MCUboot reverts it on the next boot. */
    fota_confirm_image();
    /* An installation that brought this image here is over, now that it will
     * not be reverted. */
    install_boot_complete();

    /* The one unconditional update check: power-on.  Later checks only run
     * when a telemetry response advertises a newer version (fota=<ver>).
     * GNSS is up, so fota_check restores it if a download fails; on success
     * it reboots and never returns.  With the key on it does nothing and stays
     * pending: a unit that reset on the road would start a download there
     * (fota_check; the first call after key-off makes the check). */
    fota_check(FOTA_CTX_AWAKE);

    LOG_INF("entering main loop");

    //do_sleep();

    for (;;) {
        watchdog_kick();
        /* Likewise du=1, from any state. */
        if (disable_requested) {
            disable_shutdown();
        }
#if IS_ENABLED(CONFIG_APP_INSTALL_MODE)
        /* Asked for by a reply (install.c): taken up here, between states.
         * Returns only if it was refused. */
        if (install_pending()) {
            install_start();
        }
#endif
        crash_check();
        handle_ignition_state();
#if IS_ENABLED(CONFIG_APP_DRIVE_STREAM)
        drive_stream_sync();
#endif
        /* The fix wait drains the IMU FIFO into the dead reckoning; this is
         * the rest of a cycle — the send, which can take seconds — so the
         * ring never holds more than a few. */
        dr_fifo_service();

        /* A failed-update report waiting for a link.  No-op with nothing
         * pending, which is every iteration but the ones after a revert. */
        if (network_ready) {
            fota_report_flush();
            install_report_flush();
        }
#if IS_ENABLED(CONFIG_APP_KLINE_OBD)
        /* The RPM sampler covers the GPS fix wait; this covers everything
         * else in a cycle — the send and the idle — so the diagnostic
         * session is not dropped and re-initialised every time round, and it
         * is where a fault code raised mid-drive gets reported. */
        obd_service();
#endif

        jobs_service();
        if (power_reboot) {
            reboot_now();
        }

        switch (s_state) {
        case STATE_IDLE: {
            /* The key is on and there is no registration: carry on below,
             * recording into the backlog, instead of waiting here. */
            bool offline = false;

            if (network_ready) {
                /* Registered — whether the poll below saw it or the LTE
                 * handler flipped the flag back on its own, which is what
                 * happens after every routine blip and skips the reset in
                 * the poll.  The retry timer has to measure the *current*
                 * outage: carried over from an earlier one it declared
                 * "no registration for 300s" five seconds into a cell
                 * change on 2026-09-19 (10:43 and 11:20), and the bring-up
                 * that followed turned each blip into a minute without
                 * the network. */
                s_unregistered_ms = 0;
                /* Also the drive that ends parked somewhere with coverage
                 * after a spell without it: the count is a run of dead
                 * wakes, and this is proof the run is over. */
                network_backoff_reset();
            } else {
                int reg = modem_get_network_status();
                if (reg == 1 || reg == 5) {
                    network_ready = true;
                    s_unregistered_ms = 0;
                    LOG_INF("network ready");
                    fota_report_flush();
                    install_report_flush();
                } else if (ignition == 0) {
                    network_retry_tick();

                    /* The key is on: the vehicle is being driven, or is
                     * about to be.  Nothing can be sent, but everything can
                     * be recorded — the backlog holds it and delivers it
                     * once the network is back (send_data() puts it there
                     * rather than hand it to a modem with no registration).
                     * This used to wait here instead, recording nothing: on
                     * 2026-09-27 at 10:57 the receiver kept fixing through
                     * a 16 s outage in the middle of a drive, and a single
                     * record was built. */
                    if (!s_wait_logged) {
                        s_wait_logged = true;
                        LOG_INF("no registration — recording into the "
                                "backlog");
                    }
                    offline = true;
                } else {
                    network_retry_tick();

                    /* Nothing can be sent, but the key turning still has
                     * to be captured now: the modem can spend a quarter of
                     * an hour searching, and building the ignition-off
                     * record only once it is back put the end of a drive
                     * at the wrong time.  GNSS is still running, so take
                     * whatever fix it has and build the record from that
                     * (or from the last known position if it has none).
                     * It waits in the send buffer with the rest of the
                     * batch. */
                    char told = s_buffered_records > 0 ? s_record_ignition
                                                       : previous_ignition;

                    if (previous_ignition != -1 && ignition != told) {
                        LOG_WRN("ignition %s with no registration — "
                                "recording now, sending when it returns",
                                ignition == 0 ? "ON" : "OFF");
                        struct gnss_fix fix = {0};
                        if (gnss_collect(2000, &fix) == 0 && fix.valid) {
                            g_gnss = fix;
                        }
                        use_cached_gps = true;
                        force_record = true;
                        s_record_ignition = ignition;
                        if (collect_data(ignition) > 0) {
                            s_buffered_records++;
                            s_transition_buffered = true;
                        }
                        force_record = false;
                        use_cached_gps = false;
                    }
                    /* With the key off there is nothing to stay awake for
                     * but the network, and that wait is bounded — see
                     * APP_NETWORK_SEARCH_TIMEOUT.  A boot with the key on,
                     * or a key-on wake, that never registered and has had
                     * its key turned off again ends up here, as does a
                     * drive that lost the network and parked; each used to
                     * idle with GNSS running and the modem searching until
                     * the network came.  Anything recorded meanwhile goes
                     * to the backlog for the next send that gets through,
                     * and since that is how the server will hear of the
                     * ignition state it carried, that state is latched as
                     * if sent — the next key-on is then a fresh transition
                     * rather than a repeat of this one. */
                    if (ignition != 0 && !s_coasting &&
                        network_search_expired()) {
                        LOG_WRN("no registration %d s after bringing the "
                                "radio up, ignition off — sleeping",
                                modem_unregistered_s());
                        if (s_buffered_records > 0) {
                            databuf_push_lines(data_current,
                                               (size_t)data_index);
                            data_reset();
                            s_buffered_records = 0;
                            s_transition_buffered = false;
                            previous_ignition = s_record_ignition;
                        }
                        s_wait_logged = false;
                        s_state = STATE_SLEEP;
                        break;
                    }
                    if (!s_wait_logged) {
                        s_wait_logged = true;
                        LOG_INF("waiting for network registration...");
                    }
                    /* One second, not five: the K-line keep-alive runs from
                     * the top of this loop and the ECU drops the session
                     * after P3max (5 s) of silence. */
                    status_delay(1000);
                    break;
                }
            }
            if (!offline) {
                s_wait_logged = false;
            }

            /* The registration handler can flip network_ready on its own,
             * so this is outside the poll above.  Send what was recorded
             * during the outage instead of collecting it again. */
            if (s_transition_buffered) {
                s_transition_buffered = false;
                s_state = STATE_SEND;
                break;
            }

            battery_v = battery_read_voltage();

            bool running_now = engine_is_running();

            if (ignition == 0 && !engine_running && running_now) {
                engine_running = true;
                LOG_INF("engine started (%d rpm, %.2fV)",
                        engine_rpm_or_na(), (double)battery_v);
            } else if (engine_running && !running_now) {
                engine_running = false;
                LOG_INF("engine stopped (%d rpm, %.2fV)",
                        engine_rpm_or_na(), (double)battery_v);
            }

            if (ignition == 0) s_key_wake = false;

            if (ignition == 0 && previous_ignition != 0 &&
                g_gnss.valid) {
                LOG_INF("ignition on — sending cached position");
                use_cached_gps = true;
                read_udp_response = false;
                if (g_cell.mcc == 0) modem_update_cell_info();
                if (collect_data(ignition) > 0) {
                    send_data();
                    data_reset();
                }
                s_last_send_ms = k_uptime_get();
                previous_ignition = ignition;
            }

#if IS_ENABLED(CONFIG_APP_KLINE_DTC_REPORT)
            /* Ignition-on: read what the ECU has persisted from earlier
             * drives.  Deliberately after the cached-position send above,
             * not before it: this costs the ECU's boot delay plus a session
             * open, and the position is the time-sensitive part.
             *
             * Latched on its own state, not previous_ignition, which is only
             * advanced when a position actually goes out — keying off it
             * would repeat the read every second until a fix appeared.
             *
             * And only with a registration: the report goes out at once as
             * its own datagram, and with no network the send would fail and
             * the read be lost.  A key-on without one records into the
             * backlog meanwhile, and reads the codes once the network is
             * back. */
            if (ignition == 0 && s_dtc_last_ign != 0 && network_ready) {
                s_dtc_last_ign = 0;
                k_msleep(CONFIG_APP_KLINE_DTC_ON_DELAY_MS);
                watchdog_kick();
                kline_report_dtcs("ignition on");
            } else if (ignition != 0) {
                s_dtc_last_ign = ignition;
            }
#endif

            /* Server-indicated update (fota=<ver> in a response), manual
             * `fota` command, or a power-on check that hit a dead link and
             * is still pending.  Serviced here so the download happens
             * between sends rather than mid-collection; a no-op (single
             * flag test) when nothing is pending.  Not while the engine runs:
             * a download stops GNSS and telemetry for minutes and ends in a
             * reboot, so a drive keeps its tracking and the update waits for
             * the engine to stop, key-off (STATE_SEND) or a timed wake.
             * Nor without a registration, which it could not download over. */
            if (!engine_running && network_ready) {
                fota_check(FOTA_CTX_AWAKE);
            }

            if (should_send_data()) {
                LOG_INF("collecting GPS fix (%d/%d)",
                        s_buffered_records + 1, batch_size());
                use_cached_gps = false;
                s_state = STATE_GPS_COLLECT;
                break;
            }

            /* Key on, engine off, and the server told: there is nothing to
             * stay awake for once the driver has had time to start it. */
            if (ignition == 0 && previous_ignition == 0 && !engine_running &&
                last_send_ok && network_ready && have_position() &&
                s_buffered_records == 0 &&
                k_uptime_get() - s_last_send_ms >= IGN_SLEEP_GRACE_MS) {
                s_state = STATE_IGNITION_SLEEP;
                break;
            }

            /* Ignition off and the server already told: nothing keeps the
             * unit awake, yet sleep is otherwise only entered from
             * STATE_SEND, so this idled with GNSS running until the next
             * timed record.  Reached when a key-on wake's key is off again
             * before the first poll here — the wake needs the line on for
             * 200 ms, but modem_connect() runs for seconds before IDLE
             * looks — and after a routine collection that found no fix.
             * A short key cycle is still an event someone caused, so it
             * gets one record from the cached position before sleeping. */
            if (ignition != 0 && previous_ignition != -1 && !s_coasting &&
                s_buffered_records == 0) {
                /* Off at the first look after a key-on wake is usually the
                 * starter turning, since the car's sense drops out for the
                 * crank (IGN_CRANK_MAX_MS) and the wake gets here a second
                 * or two after the key.  On 2026-10-03 at 10:16 this
                 * reported that as a short key cycle: a record built at the
                 * bottom of the sag, 9.82 V with the ignition "off", which
                 * also went out as "low battery", then a sleep the same key
                 * woke again four seconds later. */
                if (s_key_wake && ign_back_from_crank()) {
                    LOG_INF("ignition back on — that was the crank, not a "
                            "key cycle");
                    break;              /* re-read at the top of the loop */
                }
                if (s_key_wake) {
                    s_key_wake = false;
                    LOG_INF("ignition off again since the wake — reporting "
                            "once");
                    use_cached_gps = true;
                    read_udp_response = false;
                    force_record = true;
                    if (g_cell.mcc == 0) modem_update_cell_info();
                    s_record_ignition = ignition;
                    if (collect_data(ignition) > 0) {
                        send_data();
                        data_reset();
                    }
                    force_record = false;
                    use_cached_gps = false;
                    s_last_send_ms = k_uptime_get();
                    previous_ignition = ignition;
                }
                LOG_INF("ignition off with nothing to send — sleeping");
                s_state = STATE_SLEEP;
                break;
            }
            status_delay(1000);
            break;
        }

        case STATE_GPS_COLLECT: {
            led_gps_searching();
            if (g_cell.mcc == 0) modem_update_cell_info();

            /* An ignition change is the one thing that must not wait for a
             * fix.  Without this the no-fix path below dropped the record and
             * still advanced previous_ignition, so the transition was gone:
             * should_send_data() no longer saw it, nothing retried, and the
             * final ignition-off point never arrived — the common case being
             * switching off indoors, where a fix is least likely. */
            force_record = (previous_ignition != -1 &&
                            ignition != previous_ignition);
#if IS_ENABLED(CONFIG_APP_DRIVE_STREAM)
            /* A streamed record does not sit out a long fix timeout: after
             * APP_DRIVE_STREAM_FIX_WAIT_S it is built from the last position
             * (flagged as such) and the stream carries on.  An ignition
             * change keeps its own, longer, wait.  Until there is a position
             * there is nothing to fall back on and no record to build, so the
             * wait for the first fix is an ordinary collection's. */
            if (s_ds_on && !force_record && have_position()) {
                force_record = true;
                collect_fix_wait_ms = DS_FIX_WAIT_MS;
            }
#endif

            s_record_ignition = ignition;
            if (ignition != 0) {
                s_keyon_nofix_since_ms = 0;
            } else if (s_keyon_nofix_since_ms == 0) {
                s_keyon_nofix_since_ms = k_uptime_get();
            }
            int have_record = collect_data(ignition);
            force_record = false;
            collect_fix_wait_ms = 0;

            /* Key on and no fix for APP_KEYON_NOFIX_SEND_S (a restart under
             * cover, a drive that cannot see the sky): report without one,
             * from the last position if there is one, and carry on as if a
             * fix had come — the engine-off case reaches ignition sleep. */
            if (!have_record && ignition == 0 &&
                CONFIG_APP_KEYON_NOFIX_SEND_S > 0 &&
                k_uptime_get() - s_keyon_nofix_since_ms >=
                    (int64_t)CONFIG_APP_KEYON_NOFIX_SEND_S * 1000) {
                record_no_position = true;
                have_record = collect_data(ignition);
                record_no_position = false;
                if (have_record) {
                    s_keyon_nofix_flush = true;
                    LOG_INF("no fix for %d s with the key on — reporting "
                            "without one", CONFIG_APP_KEYON_NOFIX_SEND_S);
                }
            }
            if (have_record) {
                s_keyon_nofix_since_ms = 0;
            }

            if (have_record && !last_record_stale) led_gps_fixed();
            if (!have_record) {
                LOG_WRN("no fix, skipping send");
                led_idle();
                data_reset();
                s_last_send_ms = k_uptime_get();
                /* Coast-to-stop only ends in STATE_SEND, which a collection
                 * with no fix never reaches, and while it lasts nothing lets
                 * the unit sleep.  Without a fix there is no motion to
                 * follow anyway. */
                if (s_coasting) {
                    LOG_INF("coast-to-stop ended: no fix");
                    s_coasting = false;
                }
                /* With a transition pending, force_record gets a record
                 * built from the last known position, so this branch is
                 * normally a routine no-fix collection and the assignment is
                 * a no-op.  It is still reached in two cases, and both want
                 * the assignment: the very first collection (leaving
                 * previous_ignition at -1 would make should_send_data() spin
                 * on 60 s GNSS attempts), and a unit with no last known
                 * position at all, where no valid record can be produced no
                 * matter how often it retries. */
                previous_ignition = ignition;
                /* With the ignition off and no position since boot there is
                 * nothing to send, and sleep is only entered from STATE_SEND,
                 * so idling here would keep the unit awake, GNSS searching,
                 * until a fix turned up.  Sleep instead: do_sleep() searches
                 * again on timed wakes. */
                if (ignition != 0 && !have_position()) {
                    s_state = STATE_SLEEP;
                } else {
                    s_state = STATE_IDLE;
                }
                break;
            }
            s_buffered_records++;
#if IS_ENABLED(CONFIG_APP_DRIVE_STREAM)
            if (s_ds_on) {
                drive_stream_note_record();
            }
#endif
            /* Not counting the motion through gaps (mv=) up to about a
             * minute's worth: it is for the fixes the radio cost, and must
             * not cost more of them by making the batch go early.  A longer
             * one is counted (data_motion_bytes()), since it would not fit
             * beside a full batch, and send_data() leaves motion off a
             * batch that would not fit the datagram. */
            bool flush = s_buffered_records >= batch_size()
                         || ignition != 0
                         || previous_ignition == -1
                         || send_int_to_server
                         || !last_send_ok
                         || s_keyon_nofix_flush
                         /* key on, engine off: nothing to wait for, and
                          * sleep is entered from the send */
                         || (!engine_running && !s_coasting)
                         || data_index - data_motion_bytes() >= BATCH_FLUSH_BYTES;
#if IS_ENABLED(CONFIG_APP_DRIVE_STREAM)
            if (s_ds_on && !flush) {
                /* A batch of the stream with no interval limit.  The server has
                 * not been told this ignition state yet, or waiting for another
                 * record would stretch the gap between datagrams past what keeps
                 * the live view moving: send now.  Otherwise on to the next
                 * record, which is what the stream does after a send too. */
                flush = s_record_ignition != previous_ignition ||
                        stream_batch_flush(s_buffered_records, batch_size(),
                                           k_uptime_get() - s_ds_sent_ms, stream_period_est(&s_ds_pe),
                                           CONFIG_APP_DRIVE_STREAM_BATCH_GAP_MS);
#if IS_ENABLED(CONFIG_APP_KLINE_TELEMETRY)
                /* The K wire's poll takes half a second and runs right after a
                 * send (below).  Due now, the records held go first rather than
                 * waiting it out. */
                flush = flush || k_uptime_get() - s_ds_obd_ms >= DS_OBD_EVERY_MS;
#endif
            }
#endif
            s_keyon_nofix_flush = false;
            if (flush) {
                s_state = STATE_SEND;
            }
#if IS_ENABLED(CONFIG_APP_DRIVE_STREAM)
            else if (s_ds_on) {
                s_state = STATE_GPS_COLLECT;
            }
#endif
            else {
                s_state = STATE_IDLE;
            }
            break;
        }

        case STATE_SEND:
#if IS_ENABLED(CONFIG_APP_DRIVE_STREAM)
            if (s_ds_on) {
                /* The gap that matters is from one datagram to the next, and
                 * that is from one decision to send to the next: it holds the
                 * send, what comes before it and whatever follows it. */
                s_ds_sent_ms = k_uptime_get();
            }
#endif
            read_udp_response =
                (previous_ignition == -1
                 || previous_ignition != ignition
                 || ignition != 0
                 || vehicle_speed_kmh() < 0.005f
                 || (tun_resp_poll_s() > 0 &&
                     k_uptime_get() - s_last_resp_ms >=
                         (int64_t)tun_resp_poll_s() * 1000));

#if IS_ENABLED(CONFIG_APP_DRIVE_STREAM)
            if (s_ds_on && transport_is_streaming()) {
                /* Replies are read as they come (send_data polls for them,
                 * and every one is a receipt carrying the settings and
                 * commands); a send that stands waiting for one costs the
                 * next fix.  Only a change of ignition state is waited for. */
                read_udp_response = (previous_ignition == -1 ||
                                     previous_ignition != ignition);
            }
#endif

            if (!transport_is_streaming()) {
                LOG_INF("sending %d records", s_buffered_records);
            }
            led_sending();
            gnss_stop();
            /* The socket is kept after the send, not closed: the server's
             * reply is what says the records arrived, and it lands on it.
             * The release hint set on the send is what frees the radio. */
            send_data_live(previous_ignition == -1 || previous_ignition != ignition);
            if (!transport_is_streaming()) {
                k_msleep(200);
            }
            led_sent();
            s_last_send_ms = k_uptime_get();
            s_buffered_records = 0;
            s_transition_buffered = false;
            data_reset();

            if (read_udp_response && last_send_ok) {
                s_last_resp_ms = k_uptime_get();
            }
            /* From any reply, not only one this send waited for: every
             * reply is read now, and the server deletes a command once it
             * has put it in one. */
            if (pending_server_cmd[0] != '\0') {
                cmd_run(pending_server_cmd);
                pending_server_cmd[0] = '\0';
                if (alert_count > 0) alert_send();
            }

            /* A drive recording through an outage cycles between here and
             * STATE_GPS_COLLECT without passing STATE_IDLE's poll, so the
             * radio's retry timer is kept from here too — and reset here,
             * so a later outage is not measured from an earlier one. */
            if (modem_is_registered()) {
                s_unregistered_ms = 0;
            } else {
                network_retry_tick();
            }

            /* network error recovery */
            if (!last_send_ok) {
                modem_recover();
                s_coasting = false;
            }

            /* coast-to-stop: keep sending after ignition off while moving */
            if (!s_coasting &&
                previous_ignition == 0 && ignition != 0 &&
                g_gnss.valid &&
                vehicle_speed_kmh() > COAST_STOP_SPEED_KMH) {
                s_coasting = true;
                s_coast_iters = 0;
                LOG_INF("coast-to-stop started");
            }
            if (s_coasting) {
                s_coast_iters++;
                if (vehicle_speed_kmh() <= COAST_STOP_SPEED_KMH ||
                    s_coast_iters >= COAST_MAX_ITERATIONS) {
                    LOG_INF("coast-to-stop ended (spd=%.1f iter=%d)",
                            (double)vehicle_speed_kmh(), s_coast_iters);
                    s_coasting = false;
                }
            }

            /* previous_ignition is "what the server has been told", so it
             * takes the state the record carried — not a fresh reading.
             *
             * The two differ far more often than it looks.  collect_data()
             * blocks up to GPS_FIX_TIMEOUT_MS waiting for a fix, and
             * handle_ignition_state() re-reads the line at the top of every
             * loop iteration, so with BATCH_SIZE 1 the key routinely turns
             * between the record being built and this line running.  Taking
             * the fresh value here marked the server as having been told
             * "off" when the record it actually received said "on": the
             * transition was consumed without ever being sent, the state
             * machine slept, and the drive ended on an ignition-on point at
             * the parking spot.
             *
             * A send that failed is likewise still owed, so it isn't latched
             * either. */
            if (last_send_ok) {
                previous_ignition = s_record_ignition;
            }
            led_idle();

            /* The key can also turn during send_data() itself. */
            ignition = (char)ignition_read();

#if IS_ENABLED(CONFIG_APP_DRIVE_STREAM) && IS_ENABLED(CONFIG_APP_KLINE_TELEMETRY)
            /* The K wire, now: the record built next takes the figures from
             * this poll and costs no bus time of its own.  At most about once
             * a second, whatever the rate, counted from the start of one poll
             * to the start of the next: under a limit the poll runs up to the
             * next fix, so counting from its end would skip every other one. */
            if (s_ds_on && k_uptime_get() - s_ds_obd_ms >= DS_OBD_EVERY_MS) {
                s_ds_obd_ms = k_uptime_get();
                obd_sample_now();
            }
#endif

            /* state transition */
            if (ignition != 0 && s_record_ignition != 0 && !s_coasting &&
                !last_send_ok && modem_is_registered()) {
                /* Key off, and the record that says so failed to send with
                 * the network up: a dead socket, a data connection gone
                 * under a live registration, a lookup that failed.  Going
                 * round again would only fail the same way, and each pass
                 * pushed another copy of the record into the backlog, with
                 * nothing to stop it short of the modem recovery's restart.
                 * The record is in the backlog already, so the server is as
                 * told as it can be for now: sleep, and let do_sleep()'s
                 * delivery and the timed wakes after it carry the backlog. */
                LOG_WRN("ignition-off record failed to send with the "
                        "network up — held for the next delivery, sleeping");
                previous_ignition = s_record_ignition;
                s_state = STATE_SLEEP;
            } else if (previous_ignition != ignition && ignition != 0 &&
                !s_coasting && !last_send_ok && !modem_is_registered()) {
                /* Key off, and no network to take the record that says so.
                 * The collect-and-send round below is right for a drive
                 * that loses the network — it is what records the drive
                 * into the backlog — but with the key off it repeated with
                 * the same result, once a second, for as long as the outage
                 * lasted, each pass pushing another copy of the ignition-off
                 * record into the backlog and thinning the drive's own
                 * records out of it.  IDLE already knows how to wait out an
                 * outage with the key off: it records the change once,
                 * holds it for the send that follows registration, and
                 * gives up at APP_NETWORK_SEARCH_TIMEOUT. */
                LOG_INF("ignition OFF with no network — waiting in idle");
                gnss_resume();
                s_state = STATE_IDLE;
            } else if (previous_ignition != ignition) {
                /* Ignition changed while that record was being built or sent,
                 * so the server has not been told.  Go round once more to
                 * report it before sleeping; force_record in
                 * STATE_GPS_COLLECT guarantees that pass yields a record even
                 * if GNSS cannot reacquire indoors. */
                LOG_INF("ignition changed during send — reporting %s",
                        ignition == 0 ? "ON" : "OFF");
                gnss_resume();
                s_state = STATE_GPS_COLLECT;
            } else if (ignition != 0 && !s_coasting) {
                /* Key off is where an update gets installed.  The device
                 * already knows whether one is waiting — every response
                 * carries fota=<version> and the last one was the reply to
                 * the ignition-off record just sent — and this is the best
                 * moment to act on it: the radio is still registered, the
                 * battery has just come off the alternator, and the vehicle
                 * is not about to be driven.  Left to the telemetry wake it
                 * would happen an hour later on a colder battery, and only
                 * if the unit still had an engine-off interval to wake on.
                 * A no-op with nothing pending — no traffic on an ordinary
                 * key off.  Not at once: a stop in traffic reads the same, so
                 * with an update pending this waits out
                 * APP_FOTA_KEYOFF_SETTLE_S, and drives on if the key returns. */
                if (fota_keyoff_service()) {
                    gnss_resume();
                    s_state = STATE_IDLE;
                } else {
                    s_state = STATE_SLEEP;
                }
            } else if (!engine_running && !s_coasting) {
                s_state = STATE_IGNITION_SLEEP;
            } else {
#if IS_ENABLED(CONFIG_APP_DRIVE_STREAM)
                /* The stream does not throw away the fix that came while the
                 * record was built and sent: it is the next record's, at most
                 * a period old.  Dropping it cost a whole period whenever the
                 * cycle ran a little over one. */
                if (!s_ds_on)
#endif
                {
                    gnss_resume();
                }
#if IS_ENABLED(CONFIG_APP_DRIVE_STREAM)
                else {
                    drive_stream_pace();
                }
#endif
                s_state = STATE_GPS_COLLECT;
            }
            break;

        case STATE_IGNITION_SLEEP:
            do_ignition_sleep();
            break;

        case STATE_SLEEP:
            do_sleep();
            crash_irq_enable();   /* re-arm impact detection for awake */
            break;
        }
    }
    return 0;
}
