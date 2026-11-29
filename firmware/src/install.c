/*
 * Installation mode: for changing a unit's carrier board.
 *
 * The server sends im=<seq>:<board>, the board configured for this unit.  The
 * unit stores that in TF-M's internal trusted storage, parks the board
 * hardware (main.c), says `wait`, switches the modem off and sleeps for an hour
 * with no wake source: no ignition, no accelerometer, no timed report.
 *
 *  - The hour runs out: the unit leaves the mode, restarts into normal
 *    operation and reports `expired`.
 *  - Any reset but a power-on during the hour (watchdog, software, pin,
 *    debugger): the same board is under the module, so it is parked again and
 *    the hour starts over.  There is no clock to carry it across.
 *  - A power-on reset, whenever the unit is next powered: changing the carrier
 *    means unplugging the module, so this is taken to be the swap.  From then
 *    on, whatever resets it, no board GPIO is touched (main.c and led.c ask
 *    before configuring anything): only the modem, on the module itself, is
 *    brought up.  The unit stays attached and looks every minute for the
 *    configured board's firmware (fota.c), installs it and restarts into it.
 *    A download that fails is tried again after 1, 2, 4, 8, 16, then every 30
 *    minutes (the looks go on); another version offered is tried at once.
 *    The first look that cannot install raises one alert.  im=0 in an answer
 *    cancels: the unit restarts into normal operation on the image it has.
 *
 * A brown-out reads like a power-on, so one during the hour starts the second
 * part on the old board.
 *
 * The modem refuses attaches after about 30 in an hour, so nothing here attaches
 * for each look.  Only an hour's silence from the server would be worse than
 * one more search: INSTALL_RESCAN_MS bounds that to two an hour.
 *
 * The pure parts are in install_core.h, checked on the host
 * (tests/test_install.py).
 */

#include <stdio.h>
#include <string.h>
#include <zephyr/kernel.h>
#include <zephyr/drivers/hwinfo.h>
#include <zephyr/init.h>
#include <zephyr/logging/log.h>
#include <zephyr/logging/log_ctrl.h>
#include <zephyr/sys/reboot.h>
#include <psa/internal_trusted_storage.h>

#include "app.h"
#include "io_exp.h"
#include "install.h"

LOG_MODULE_REGISTER(install, CONFIG_APP_LOG_LEVEL);

#define ITS_UID             ((psa_storage_uid_t)0x1E570001u)
#define TELL_TRIES          3
#define RESCAN_TIMEOUT_S    60

static struct install_rec s_rec;
static bool s_loaded, s_have;           /* storage read; s_rec is from it */
static bool s_unsaved;                  /* s_rec holds what storage does not */

static struct install_token s_req;      /* the request waiting to be taken up */
static bool s_pending;
static uint32_t s_refused_seq;          /* could not be: not asked again */

static bool s_resend;                   /* the server still asks for a request */
static int64_t s_report_ms = -1;        /* that expired; when last answered */

static bool s_running;
static bool s_por_boot;                 /* this boot is a power-on reset */

/* The swapped unit's loop. */
static bool s_modem_up;                 /* the modem library is initialised */
static bool s_tls_ok;
static bool s_searching;                /* the radio has been brought up */
static int64_t s_heard_ms;              /* the server's last answer */
static char s_told[12];                 /* the status the server was last told */
static char s_failed_ver[INSTALL_VER_MAX];  /* a download of it failed */
static struct install_backoff s_backoff;    /* ... and when to try again */
static bool s_alert_queued;

/* Read before anything clears the register (dbglog.c does, from main). */
static int reset_cause_read(void)
{
    uint32_t cause = 0;
    int err = hwinfo_get_reset_cause(&cause);

    s_por_boot = install_is_por(err, cause);
    return 0;
}

SYS_INIT(reset_cause_read, PRE_KERNEL_1, 0);

/* -- the stored record ----------------------------------------------------- */

static void load(void)
{
    if (s_loaded) {
        return;
    }
    s_loaded = true;

    size_t len = 0;
    psa_status_t st = psa_its_get(ITS_UID, 0, sizeof(s_rec), &s_rec, &len);

    if (st == PSA_SUCCESS && install_rec_valid(&s_rec, len)) {
        s_have = true;
        return;
    }
    memset(&s_rec, 0, sizeof(s_rec));
    if (st != PSA_ERROR_DOES_NOT_EXIST) {
        LOG_ERR("installation record unreadable (%d, %u bytes)", (int)st,
                (unsigned)len);
    }
}

static bool save(const struct install_rec *r)
{
    psa_status_t st = psa_its_set(ITS_UID, sizeof(*r), r, PSA_STORAGE_FLAG_NONE);

    if (st != PSA_SUCCESS) {
        LOG_ERR("installation record not stored: %d", (int)st);
        return false;
    }
    s_rec = *r;
    s_have = true;
    s_unsaved = false;
    return true;
}

/* A change that stands for this boot even if it cannot be stored. */
static void keep(const struct install_rec *r)
{
    if (!save(r)) {
        s_rec = *r;
        s_unsaved = true;
    }
}

static enum install_boot boot_kind(void)
{
    load();
    return install_boot_decide(s_have ? &s_rec : NULL, fota_version_code(),
                               fota_board_id());
}

bool install_held_boot(void)
{
    /* Decided once, at the first call (led.c's, before main): a request taken
     * up later in this boot is not a boot into the mode. */
    static int held = -1;

    if (held < 0) {
        held = !APP_HARNESS_BUILD && boot_kind() == INSTALL_BOOT_HOLD;
        if (held) {
            struct install_rec r = s_rec;

            /* Stored at once: the next reset will not say it was a power-on. */
            if (install_note_por(&r, s_por_boot)) {
                keep(&r);
            }
        }
    }
    return held;
}

bool install_swapped(void)
{
    return install_held_boot() && s_rec.swapped;
}

void install_boot_complete(void)
{
    /* Not while MCUboot could still revert the image: the one it would put
     * back must find itself still in the mode. */
    if (s_running || boot_kind() != INSTALL_BOOT_INSTALLED ||
        fota_image_on_probation()) {
        return;
    }

    struct install_rec r = s_rec;

    r.active = 0;
    if (save(&r)) {
        LOG_INF("installation complete: running %s on %s", fota_version(),
                fota_board_id());
    }
}

/* -- requests -------------------------------------------------------------- */

void install_take_token(char *cmd)
{
    struct install_token t;

    if (!install_take_im(cmd, &t) || s_running) {
        return;
    }
    load();

    const struct install_rec *r = s_have ? &s_rec : NULL;

    if (install_idle_enter(r, &t)) {
        if (t.seq != s_refused_seq) {
            s_req = t;
            s_pending = true;
        }
    } else if (!t.on) {
        s_pending = false;
    } else if (install_idle_expired(r, &t) &&
               (s_report_ms < 0 ||
                k_uptime_get() - s_report_ms >= INSTALL_REPORT_MS)) {
        s_resend = true;
    }
}

void install_report_flush(void)
{
    if (s_running) {
        return;
    }
    load();
    if (!s_have || s_rec.active || !s_rec.expired ||
        !(s_rec.unsent || s_resend) || !modem_is_registered()) {
        return;
    }

    char line[40];

    snprintf(line, sizeof(line), "F,im,%u,expired", (unsigned)s_rec.seq);
    if (data_send_line(line) != 0) {
        return;
    }
    s_resend = false;
    s_report_ms = k_uptime_get();
    if (s_rec.unsent) {
        struct install_rec r = s_rec;

        r.unsent = 0;
        (void)save(&r);
    }
}

bool install_pending(void)
{
    return s_pending;
}

bool install_running(void)
{
    return s_running;
}

bool install_accept(void)
{
    if (!s_pending) {
        return false;
    }

    const struct install_token t = s_req;
    struct install_rec r;
    char line[40];

    s_pending = false;
    install_rec_enter(&r, &t, fota_version_code(), fota_board_id());
    if (save(&r)) {
        LOG_INF("installation mode on: configured board %s", t.board);
        return true;
    }
    /* One that did not get out is said again when a reply next asks. */
    snprintf(line, sizeof(line), "F,im,%u,error", (unsigned)t.seq);
    if (data_send_line(line) == 0) {
        s_refused_seq = t.seq;
    }
    return false;
}

/* -- the server ------------------------------------------------------------ */

/* One line as its own datagram, and the reply to it.  Returns the reply's
 * length, or -1 when none came.  Sent with transport_send() rather than
 * data_send_line(), which logs every line: there is one of these a minute. */
static int exchange(const char *line, char *resp, size_t size)
{
    for (int i = 0; i < TELL_TRIES; i++) {
        watchdog_kick();
        if (transport_send((const uint8_t *)line, strlen(line)) != 0) {
            k_msleep(2000);
            continue;
        }
        int n = transport_recv_response(resp, size, RESPONSE_TIMEOUT_MS);

        watchdog_kick();
        if (n > 0) {
            s_heard_ms = k_uptime_get();
            return n;
        }
    }
    return -1;
}

static void modem_down(void)
{
    if (!s_modem_up) {
        return;
    }
    transport_close();
    transport_teardown();
    modem_power_off();
}

static FUNC_NORETURN void restart(void)
{
    modem_down();
    LOG_PANIC();
    sys_reboot(SYS_REBOOT_COLD);
}

/* Out of the mode and restart: normal operation from the next boot.  Returns
 * only if that cannot be stored; a restart would come straight back. */
static void leave(const char *why)
{
    struct install_rec r = s_rec;

    r.active = 0;
    if (!save(&r)) {
        return;
    }
    LOG_INF("installation mode off (%s): restarting", why);
    restart();
}

static void status_line(char *line, size_t size, const char *status,
                        const char *ver)
{
    snprintf(line, size, "F,im,%u,%s%s%s", (unsigned)s_rec.seq, status,
             ver && ver[0] ? "," : "", ver ? ver : "");
}

/* One status to the server, "F,im,<seq>,<status>[,<version>]".  True when it
 * answered that the mode stands, with *t its token if wanted and the record
 * following whatever request and board that names.  A cancellation in the
 * answer restarts the unit from here.  False for no answer, or one without
 * im= (a server that does not know the mode). */
static bool tell(const char *status, const char *ver, struct install_token *t)
{
    static char resp[256];      /* static: see s_reply in transport.c */
    struct install_token got;
    char line[48];

    status_line(line, sizeof(line), status, ver);
    if (exchange(line, resp, sizeof(resp)) < 0 ||
        install_reply_token(resp, &got) != 1) {
        return false;
    }
    if (!got.on) {
        status_line(line, sizeof(line), "cancelled", NULL);
        (void)exchange(line, resp, sizeof(resp));
        leave("cancelled by the server");
        return false;
    }

    struct install_rec r = s_rec;

    if (install_rec_follow(&r, &got)) {
        keep(&r);
        s_told[0] = '\0';
        s_failed_ver[0] = '\0';
        memset(&s_backoff, 0, sizeof(s_backoff));
        LOG_INF("installation: configured board now %s", s_rec.target);
    }
    if (t) {
        *t = got;
    }
    return true;
}

/* -- the hour's sleep ------------------------------------------------------ */

/* No wake source: the caller has parked the board, and nothing is armed. */
static FUNC_NORETURN void sleep_run(void)
{
    LOG_INF("installation: asleep for %d min, power cycle to change the board",
            INSTALL_SLEEP_MS / 60000);

    int64_t until = k_uptime_get() + INSTALL_SLEEP_MS;

    for (;;) {
        int64_t left = until - k_uptime_get();

        if (left <= 0) {
            struct install_rec r = s_rec;

            install_rec_expire(&r);
            if (save(&r)) {
                break;
            }
            until = k_uptime_get() + INSTALL_CHECK_MS;  /* try again */
            continue;
        }
        /* The same board is still under the module: release the expander's
         * interrupt, which would otherwise draw through its pull-up. */
        io_exp_int_clear();
        console_suspend();
        k_msleep((int)MIN(left, WATCHDOG_SLEEP_SLICE_S * 1000));
        watchdog_kick();
    }
    console_resume();
    LOG_INF("installation mode expired: restarting");
    restart();
}

/* -- after the power cycle ------------------------------------------------- */

/* The modem only.  Brought up once; after that a lost registration is the
 * modem's own search to find again. */
static bool link_up(void)
{
    if (!s_modem_up) {
        if (modem_init()) {
            return false;
        }
        s_modem_up = true;
    }
    if (g_settings.imei[0] == '\0') {
        char imei[32] = {0};

        if (modem_get_imei(imei, sizeof(imei)) == 0) {
            strncpy(g_settings.imei, imei, sizeof(g_settings.imei) - 1);
        }
    }
    if (!s_tls_ok) {
        if (modem_provision_tls()) {
            return false;
        }
        s_tls_ok = true;
    }
    if (!s_searching) {
        int err = modem_connect();      /* -ETIMEDOUT: left searching */

        s_searching = err == 0 || err == -ETIMEDOUT;
    }
    return modem_is_registered();
}

/* Sends what is queued, and notes when this request's alert has arrived. */
static void send_alerts(void)
{
    (void)alert_send_standalone();
    if (s_alert_queued && alert_count == 0 && alert_unanswered() == 0) {
        struct install_rec r = s_rec;

        s_alert_queued = false;
        r.alerted = 1;
        keep(&r);
    }
}

/* This look could not install.  The server is told when that changes, and a
 * person once for each request. */
static void not_installed(const char *status, const char *ver)
{
    const uint32_t seq = s_rec.seq;

    if (strcmp(s_told, status) != 0) {
        LOG_WRN("installation: %s for %s %s", status, s_rec.target,
                ver ? ver : "");
        if (tell(status, ver, NULL) && s_rec.seq == seq) {
            strncpy(s_told, status, sizeof(s_told) - 1);
        }
    }
    if (s_rec.seq == seq && !s_rec.alerted && !s_alert_queued) {
        char msg[96];

        snprintf(msg, sizeof(msg),
                 "installation: cannot install for %s (%s), checking every "
                 "minute", s_rec.target, status);
        alert_enqueue(msg, 0);
        s_alert_queued = true;
    }
    send_alerts();
}

/* One look for the firmware of the configured board. */
static void check(void)
{
    /* The image installed last time did not start and was reverted. */
    if (s_rec.report && s_rec.staged) {
        fota_report_failed(s_rec.staged);
    }
    fota_report_flush();
    if (s_rec.report && !fota_report_pending()) {
        struct install_rec r = s_rec;

        r.report = 0;
        keep(&r);
    }
    send_alerts();

    /* Nothing is downloaded without the server's word that the mode stands. */
    struct install_token t;

    if (!tell("check", NULL, &t)) {
        return;
    }
    if (IS_ENABLED(CONFIG_APP_FOTA_INHIBIT)) {
        not_installed("inhibit", NULL);
        return;
    }

    /* Its download failed not long ago: not even the manifest is asked for. */
    if (install_backoff_waits(&s_backoff, t.ver, k_uptime_get())) {
        not_installed("failed", t.ver);
        return;
    }

    uint32_t avail = 0;
    char ver[INSTALL_VER_MAX] = "";
    int found = fota_install_look(&s_rec, t.ver, &avail, ver, sizeof(ver));

    if (found < 0) {
        not_installed("failed", NULL);
        return;
    }
    switch ((enum install_img)found) {
    case INSTALL_IMG_NONE:
        not_installed("noimage", NULL);
        return;
    case INSTALL_IMG_BLOCKED:
        not_installed("blocked", ver);
        return;
    case INSTALL_IMG_CURRENT: {
        /* The server ends the mode when it hears the board from the next
         * boot, having been told this. */
        const uint32_t seq = s_rec.seq;

        if (tell("done", ver, NULL) && s_rec.seq == seq) {
            leave("already running the configured board's firmware");
        }
        return;
    }
    case INSTALL_IMG_INSTALL:
        break;
    }

    const uint32_t seq = s_rec.seq;
    const bool retry = strcmp(s_failed_ver, ver) == 0;

    /* Once for each version, not for each retry.  The answer can cancel, or
     * name another board: then not this image. */
    if (!retry) {
        LOG_INF("installation: downloading %s for %s", ver, s_rec.target);
        (void)tell("update", ver, NULL);
        s_told[0] = '\0';       /* whatever comes of it is news again */
        if (s_rec.seq != seq) {
            return;
        }
    }
    transport_close();          /* the download has the modem to itself */
    if (fota_install_download(avail)) {
        strncpy(s_failed_ver, ver, sizeof(s_failed_ver) - 1);
        install_backoff_failed(&s_backoff, t.ver, k_uptime_get());
        not_installed("failed", ver);
        return;
    }
    memset(&s_backoff, 0, sizeof(s_backoff));

    /* The image is staged: remembered, so that finding this image running
     * again after the restart means the new one was reverted.  The next boot
     * swaps it in whatever happens now, so no answer is acted on. */
    struct install_rec r = s_rec;
    static char resp[256];
    char line[64];

    install_rec_staged(&r, avail);
    keep(&r);
    LOG_INF("installation: %s staged, restarting", ver);
    if (retry) {
        status_line(line, sizeof(line), "update", ver);
        (void)exchange(line, resp, sizeof(resp));
    }
    snprintf(line, sizeof(line), "F,fota,staged,%s,%s", ver, fota_version());
    (void)exchange(line, resp, sizeof(resp));
    restart();
}

static FUNC_NORETURN void swapped_run(void)
{
    LOG_INF("installation: power cycled, looking for firmware for %s",
            s_rec.target);
    transport_set_streaming(false);
    s_heard_ms = k_uptime_get();

    for (;;) {
        watchdog_kick();
        if (s_unsaved) {
            struct install_rec r = s_rec;

            keep(&r);
        }

        bool up = link_up();

        if (up) {
            check();
        }
        if (k_uptime_get() - s_heard_ms >= INSTALL_RESCAN_MS) {
            s_heard_ms = k_uptime_get();
            if (modem_is_registered()) {
                LOG_WRN("installation: nothing from the server, searching "
                        "again");
                transport_teardown();
                (void)modem_rescan_plmn(RESCAN_TIMEOUT_S);
            } else if (s_modem_up) {
                (void)modem_radio_up();     /* if something took it down */
            }
        }
        /* A minute, cut short by a first registration. */
        for (int ms = 0; ms < INSTALL_CHECK_MS; ms += 1000) {
            k_msleep(1000);
            watchdog_kick();
            if (!up && modem_is_registered()) {
                break;
            }
        }
    }
}

FUNC_NORETURN void install_run(bool first)
{
    load();
    s_running = true;
    s_pending = false;

    if (s_rec.swapped) {
        swapped_run();
    }
    /* Entered just now, still registered: say the unit is going to sleep. */
    if (first) {
        s_modem_up = true;
        transport_set_streaming(false);
        if (modem_is_registered()) {
            (void)tell("wait", NULL, NULL);
        }
        modem_down();
    }
    sleep_run();
}
