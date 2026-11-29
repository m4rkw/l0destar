"""Host tests for installation mode as it runs: src/install.c itself, with the
clock, internal storage, the modem, the server and the download faked.  What is
checked: the hour's sleep and its expiry; that another reset during it starts it
over; that after a power-on reset the unit installs the configured board's
image, looking every minute over one attach and alerting once; the backoff after
a failed download; cancellation; a reverted image.

install.c is given no GPIO at all here (it includes no driver header), and the
one thing it touches on the board, the expander's interrupt, is counted.

Each boot loads a fresh copy of the library, so the module's state starts again
as it would; the stored record is carried from one boot to the next.

    uv run --python 3.12 --with pytest pytest -q firmware/tests/test_install_flow.py
"""
import ctypes as C
import os
import re
import shutil
import subprocess

import pytest

HERE = os.path.dirname(os.path.abspath(__file__))
FW = os.path.dirname(HERE)
SRC = os.environ.get("GNSS_SRC", os.path.join(FW, "src"))

# Every header install.c includes that the host does not have.
STUBS = {
    "zephyr/kernel.h": """
#ifndef H_KERNEL
#define H_KERNEL
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <errno.h>
#define IS_ENABLED(x)       H_IS1(x)
#define H_IS1(x)            H_IS2(H_YES_##x)
#define H_YES_1             0,
#define H_IS2(one_or_two)   H_IS3(one_or_two 1, 0)
#define H_IS3(skip, val, ...) val
#define MIN(a, b)           ((a) < (b) ? (a) : (b))
#define FUNC_NORETURN       __attribute__((noreturn))
void    k_msleep(int ms);
int64_t k_uptime_get(void);
#endif
""",
    "zephyr/drivers/hwinfo.h": """
#include <stdint.h>
int hwinfo_get_reset_cause(uint32_t *cause);
""",
    "zephyr/init.h": """
#define SYS_INIT(fn, level, prio) int (*const h_init_##level)(void) = fn
""",
    "zephyr/logging/log.h": """
void h_log(const char *level, const char *fmt, ...);
#define LOG_MODULE_REGISTER(...) extern int h_log_unused
#define LOG_INF(...) h_log("inf", __VA_ARGS__)
#define LOG_WRN(...) h_log("wrn", __VA_ARGS__)
#define LOG_ERR(...) h_log("err", __VA_ARGS__)
""",
    "zephyr/logging/log_ctrl.h": "#define LOG_PANIC() do { } while (0)\n",
    "zephyr/sys/reboot.h": """
#define SYS_REBOOT_COLD 1
__attribute__((noreturn)) void sys_reboot(int type);
""",
    "psa/internal_trusted_storage.h": """
#include <stddef.h>
#include <stdint.h>
typedef int32_t psa_status_t;
typedef uint64_t psa_storage_uid_t;
#define PSA_SUCCESS 0
#define PSA_ERROR_DOES_NOT_EXIST (-140)
#define PSA_STORAGE_FLAG_NONE 0
psa_status_t psa_its_get(psa_storage_uid_t uid, size_t off, size_t size,
                         void *data, size_t *len);
psa_status_t psa_its_set(psa_storage_uid_t uid, size_t len, const void *data,
                         int flags);
""",
    "app.h": """
#ifndef H_APP
#define H_APP
#include <zephyr/kernel.h>
#define RESPONSE_TIMEOUT_MS 4000
#define WATCHDOG_SLEEP_SLICE_S 20
#define APP_HARNESS_BUILD 0
#define CONFIG_APP_INSTALL_MODE 1
#define CONFIG_APP_LOG_LEVEL 3
struct h_settings { char imei[32]; };
extern struct h_settings g_settings;
extern int alert_count;
struct install_rec;
const char *fota_board_id(void);
const char *fota_version(void);
uint32_t fota_version_code(void);
bool fota_image_on_probation(void);
int  fota_install_look(const struct install_rec *r, const char *named,
                       uint32_t *available, char *ver, size_t len);
int  fota_install_download(uint32_t available);
void fota_report_failed(uint32_t staged);
void fota_report_flush(void);
bool fota_report_pending(void);
int  data_send_line(const char *line);
int  transport_send(const uint8_t *p, size_t len);
int  transport_recv_response(char *resp, size_t size, int ms);
void transport_close(void);
void transport_teardown(void);
void transport_set_streaming(bool on);
int  modem_init(void);
int  modem_get_imei(char *out, size_t len);
int  modem_provision_tls(void);
int  modem_connect(void);
int  modem_radio_up(void);
int  modem_rescan_plmn(int timeout_s);
bool modem_is_registered(void);
void modem_power_off(void);
void alert_enqueue(const char *msg, int priority);
int  alert_send_standalone(void);
int  alert_unanswered(void);
void watchdog_kick(void);
void console_suspend(void);
void console_resume(void);
#endif
""",
    "io_exp.h": "void io_exp_int_clear(void);\n",
}

HARNESS = r"""
#include <setjmp.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "install.c"

#define OUT (4 << 20)
#define PHASES 16

struct h_settings g_settings = { "350000000000000" };
int alert_count;

static jmp_buf s_jmp;
static int64_t s_now, s_end, s_kicked, s_max_gap;
static uint32_t s_cause; static int s_cause_err;
static unsigned char s_its[256]; static size_t s_its_len; static int s_its_fail;

/* What the world does, from a time on. */
struct phase {
    int64_t at;
    char reply[96];         /* "" : the server does not answer */
    int registered;
    int look;               /* what the manifest says of a worthwhile version */
    int download;
};
static struct phase s_ph[PHASES];
static int s_nph;

static const char *s_board; static uint32_t s_version;
static char s_report[16];
static char *s_out;

static void out(const char *fmt, ...)
{
    size_t n = strlen(s_out);
    va_list ap;

    n += snprintf(s_out + n, OUT - n, "%lld ", (long long)s_now);
    va_start(ap, fmt);
    n += vsnprintf(s_out + n, OUT - n, fmt, ap);
    va_end(ap);
    snprintf(s_out + n, OUT - n, "\n");
}

void h_log(const char *level, const char *fmt, ...)
{
    char text[200];
    va_list ap;

    va_start(ap, fmt);
    vsnprintf(text, sizeof(text), fmt, ap);
    va_end(ap);
    out("log %s %s", level, text);
}

static const struct phase *now_phase(void)
{
    const struct phase *p = &s_ph[0];

    for (int i = 1; i < s_nph; i++) {
        if (s_ph[i].at <= s_now) {
            p = &s_ph[i];
        }
    }
    return p;
}

static void advance(int64_t ms)
{
    if (ms < 0) { out("negative_sleep"); ms = 0; }
    s_now += ms;
    if (s_now >= s_end) {
        s_now = s_end;
        longjmp(s_jmp, 1);
    }
}

void k_msleep(int ms) { advance(ms); }
int64_t k_uptime_get(void) { return s_now; }
void watchdog_kick(void)
{
    if (s_now - s_kicked > s_max_gap) s_max_gap = s_now - s_kicked;
    s_kicked = s_now;
}

int hwinfo_get_reset_cause(uint32_t *cause) { *cause = s_cause; return s_cause_err; }

__attribute__((noreturn)) void sys_reboot(int type)
{ out("reboot"); longjmp(s_jmp, 2); }

psa_status_t psa_its_get(psa_storage_uid_t uid, size_t off, size_t size,
                         void *data, size_t *len)
{
    if (!s_its_len) return PSA_ERROR_DOES_NOT_EXIST;
    *len = s_its_len < size ? s_its_len : size;
    memcpy(data, s_its, *len);
    return PSA_SUCCESS;
}
psa_status_t psa_its_set(psa_storage_uid_t uid, size_t len, const void *data,
                         int flags)
{
    if (s_its_fail) return -1;
    memcpy(s_its, data, len);
    s_its_len = len;
    return PSA_SUCCESS;
}

int transport_send(const uint8_t *p, size_t len)
{
    out("tx %.*s", (int)len, (const char *)p);
    return now_phase()->registered ? 0 : -1;
}
int data_send_line(const char *line)
{ return transport_send((const uint8_t *)line, strlen(line)); }
int transport_recv_response(char *resp, size_t size, int ms)
{
    const struct phase *p = now_phase();

    if (!p->reply[0]) {
        advance(ms);
        return -EAGAIN;
    }
    snprintf(resp, size, "%s", p->reply);
    return (int)strlen(resp);
}
void transport_close(void) { }
void transport_teardown(void) { }
void transport_set_streaming(bool on) { }

int modem_init(void) { out("modem_init"); return 0; }
int modem_get_imei(char *o, size_t len) { return -1; }
int modem_provision_tls(void) { return 0; }
int modem_connect(void)
{
    out("modem_connect");
    if (now_phase()->registered) return 0;
    advance(5000);
    watchdog_kick();
    return -ETIMEDOUT;
}
int modem_radio_up(void) { out("radio_up"); return 0; }
int modem_rescan_plmn(int s) { out("rescan"); return 0; }
bool modem_is_registered(void) { return now_phase()->registered; }
void modem_power_off(void) { out("modem_off"); }

void alert_enqueue(const char *msg, int priority)
{ alert_count++; out("alert %s", msg); }
int alert_send_standalone(void)
{
    const struct phase *p = now_phase();

    if (alert_count && p->registered && p->reply[0]) {
        out("alert_delivered");
        alert_count = 0;
    }
    return 1;
}
int alert_unanswered(void) { return 0; }

const char *fota_board_id(void) { return s_board; }
const char *fota_version(void) { return "0.4.1"; }
uint32_t fota_version_code(void) { return s_version; }
bool fota_image_on_probation(void) { return false; }

/* As fota.c: the version the server named decides whether the manifest is asked
 * for at all. */
int fota_install_look(const struct install_rec *r, const char *named,
                      uint32_t *available, char *ver, size_t len)
{
    unsigned a = 0, b = 0, c = 0;
    uint32_t told = 0;

    if (sscanf(named, "%u.%u.%u", &a, &b, &c) == 3) told = a << 16 | b << 8 | c;
    snprintf(ver, len, "%s", told ? named : "");

    enum install_img found = install_version_decide(r, told, s_board, s_version);

    if (found != INSTALL_IMG_INSTALL) return found;
    out("manifest %s", r->target);
    *available = told;
    return now_phase()->look;
}
int fota_install_download(uint32_t available)
{
    out("download %u", available & 0xff);
    return now_phase()->download;
}
void fota_report_failed(uint32_t staged)
{ if (!s_report[0]) snprintf(s_report, sizeof(s_report), "%u", staged & 0xff); }
void fota_report_flush(void)
{
    if (s_report[0] && now_phase()->registered) {
        out("fota_failed_sent %s", s_report);
        s_report[0] = '\0';
    }
}
bool fota_report_pending(void) { return s_report[0] != '\0'; }

void console_suspend(void) { }
void console_resume(void) { }
void io_exp_int_clear(void) { out("exp"); }

/* -- driven from the test -------------------------------------------------- */
void h_setup(const char *board, unsigned ver, unsigned cause, int cause_err,
             int its_fail)
{
    static char b[40];

    s_out = calloc(1, OUT);
    snprintf(b, sizeof(b), "%s", board);
    s_board = b; s_version = ver; s_cause = cause; s_cause_err = cause_err;
    s_its_fail = its_fail;
    h_init_PRE_KERNEL_1();
    s_cause = 0xffffffffu;      /* whatever clears or changes it later */
}
void h_phase(long long at, const char *reply, int registered, int look, int download)
{
    struct phase *p = &s_ph[s_nph++];

    p->at = at; p->registered = registered; p->look = look; p->download = download;
    snprintf(p->reply, sizeof(p->reply), "%s", reply);
}
void h_its_put(const void *p, int len) { memcpy(s_its, p, len); s_its_len = len; }
int h_its_take(void *p) { memcpy(p, s_its, s_its_len); return (int)s_its_len; }

/* 1: still running at the end of the time; 2: restarted. */
int h_run(int first, long long ms)
{
    int how = setjmp(s_jmp);

    if (how) return how;
    s_end = s_now + ms;
    install_run(first);
}
void h_advance(long long ms) { s_now += ms; }
void h_token(const char *cmd)
{ char b[96]; snprintf(b, sizeof(b), "%s", cmd); install_take_token(b); }
int h_pending(void) { return install_pending(); }
int h_accept(void) { return install_accept(); }
int h_held(void) { return install_held_boot(); }
int h_swapped(void) { return install_swapped(); }
void h_complete(void) { install_boot_complete(); }
void h_flush(void) { install_report_flush(); }

const char *h_output(void) { return s_out; }
long long h_now(void) { return s_now; }
long long h_max_gap(void) { return s_max_gap; }
int h_rec(int what)
{
    load();
    if (!s_have) return -1;
    return what == 0 ? s_rec.active : what == 1 ? s_rec.swapped :
           what == 2 ? (int)s_rec.seq : what == 3 ? s_rec.attempts :
           what == 4 ? s_rec.expired : what == 5 ? s_rec.unsent :
           s_rec.alerted;
}
const char *h_target(void) { load(); return s_rec.target; }
"""

OLD, NEW = "v3.4+kline", "v5.0p2+can"
V1 = 0x000401
IMG_INSTALL, IMG_CURRENT, IMG_NONE, IMG_BLOCKED = range(4)
# Zephyr's reset cause bits.
PIN, SOFTWARE, WATCHDOG, DEBUG, LOCKUP = 1 << 0, 1 << 1, 1 << 4, 1 << 5, 1 << 8
POR = 0
SEC, MIN = 1000, 60 * 1000
HOUR = 60 * MIN


def reply(seq=7, board=NEW, ver=None):
    return "1,60,1,im=%d:%s%s" % (seq, board, ":" + ver if ver else "")


NOIMAGE = reply()
IMAGE = reply(ver="0.4.2")
CANCEL = "1,60,1,im=0"


@pytest.fixture(scope="module")
def libs(tmp_path_factory):
    """The harness for an ordinary build and for one that takes no updates."""
    d = tmp_path_factory.mktemp("install_flow")
    for name, text in STUBS.items():
        path = d / name
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_text(text)
    for name in ("install.c", "install.h", "install_core.h"):
        shutil.copy(os.path.join(SRC, name), d / name)
    (d / "harness.c").write_text(HARNESS)
    built = {}
    for inhibit in (False, True):
        so = d / ("h%d.so" % inhibit)
        subprocess.run(
            ["cc", "-std=gnu11", "-Wall", "-Werror", "-Wno-unused-function",
             "-shared", "-fPIC", "-o", str(so), str(d / "harness.c"),
             "-I", str(d)]
            + (["-DCONFIG_APP_FOTA_INHIBIT=1"] if inhibit else []),
            check=True)
        built[inhibit] = so
    return built


class Unit:
    """One unit through its boots: the stored record stays, the rest starts
    again."""

    def __init__(self, libs, tmp_path, inhibit=False):
        self.so, self.tmp, self.boots = libs[inhibit], tmp_path, 0
        self.its = b""
        self.lib = None

    def boot(self, cause=SOFTWARE, board=OLD, ver=V1, cause_err=0,
             server=NOIMAGE, registered=1, look=IMG_INSTALL, download=0,
             then=(), its_fail=0):
        """then: [(ms, {changes})], the world from that time on."""
        self.boots += 1
        path = self.tmp / ("boot%d.so" % self.boots)
        shutil.copy(self.so, path)
        so = C.CDLL(str(path))
        so.h_output.restype = so.h_target.restype = C.c_char_p
        so.h_now.restype = so.h_max_gap.restype = C.c_longlong
        so.h_phase.argtypes = [C.c_longlong, C.c_char_p, C.c_int, C.c_int,
                               C.c_int]
        so.h_run.argtypes = [C.c_int, C.c_longlong]
        so.h_advance.argtypes = [C.c_longlong]
        so.h_setup.argtypes = [C.c_char_p, C.c_uint, C.c_uint, C.c_int,
                               C.c_int]
        if self.its:
            so.h_its_put(self.its, len(self.its))
        so.h_setup(board.encode(), ver, cause, cause_err, its_fail)
        now = {"server": server, "registered": registered, "look": look,
               "download": download}
        for at, change in [(0, {})] + list(then):
            now.update(change)
            so.h_phase(at, now["server"].encode(), now["registered"],
                       now["look"], now["download"])
        self.lib = so
        # What main() and led.c ask first.
        self.held = bool(so.h_held())
        self.keep()
        return self

    def keep(self):
        buf = C.create_string_buffer(256)
        n = self.lib.h_its_take(buf)
        self.its = buf.raw[:n]
        return self

    def run(self, ms=HOUR + MIN, first=False):
        how = self.lib.h_run(first, ms)
        self.keep()
        assert "negative_sleep" not in self.text()
        assert self.lib.h_max_gap() <= 32 * SEC, "the watchdog would fire"
        return {1: "running", 2: "reboot"}[how]

    def text(self):
        return self.lib.h_output().decode()

    def events(self, word):
        """[(ms, rest)] of the output lines of one kind."""
        out = []
        for line in self.text().splitlines():
            at, kind, *rest = line.split(" ", 2)
            if kind == word:
                out.append((int(at), rest[0] if rest else ""))
        return out

    def count(self, word):
        return len(self.events(word))

    def sent(self, status=None):
        lines = [r for _, r in self.events("tx") if r.startswith("F,im,")]
        if status is None:
            return lines
        return [l for l in lines if l.split(",")[3] == status]

    def logs(self, level=None):
        return [r for _, r in self.events("log")
                if level is None or r.startswith(level + " ")]

    def rec(self, what):
        return self.lib.h_rec({"active": 0, "swapped": 1, "seq": 2,
                               "attempts": 3, "expired": 4, "unsent": 5,
                               "alerted": 6}[what])

    def enter(self, target=NEW, seq=7, board=OLD, cause=POR):
        """The running tracker is told to enter the mode, and takes it up."""
        self.boot(board=board, cause=cause, server=reply(seq, target))
        assert not self.held
        self.lib.h_token(b"im=%d:%s" % (seq, target.encode()))
        assert self.lib.h_pending() and self.lib.h_accept()
        return self.keep()

    def swap(self, target=NEW, seq=7, board=OLD):
        """Entered, asleep, then powered off and on."""
        self.enter(target, seq, board)
        assert self.run(ms=MIN, first=True) == "running"
        return self


@pytest.fixture
def unit(libs, tmp_path):
    return Unit(libs, tmp_path)


# -- entering, and the hour ----------------------------------------------------

def test_entry_says_wait_switches_off_and_sleeps_an_hour(unit):
    # The boot that enters was itself a power-on: that is before the entry.
    unit.enter()
    assert not unit.lib.h_held() and not unit.lib.h_swapped()
    assert unit.run(ms=HOUR - SEC, first=True) == "running"
    assert unit.sent() == ["F,im,7,wait"]
    assert unit.count("modem_off") == 1
    assert unit.count("modem_init") == unit.count("modem_connect") == 0
    assert (unit.rec("active"), unit.rec("swapped")) == (1, 0)
    # Nothing but the expander's interrupt released, once each slice.
    assert HOUR // (20 * SEC) - 1 <= unit.count("exp") <= HOUR // (20 * SEC) + 1


def test_the_mode_expires_after_an_hour(unit):
    unit.enter()
    assert unit.run(first=True) == "reboot"
    assert unit.events("reboot")[0][0] == HOUR
    assert unit.sent() == ["F,im,7,wait"]       # nothing sent from the sleep
    assert (unit.rec("active"), unit.rec("expired"), unit.rec("unsent")) \
        == (0, 1, 1)
    assert len(unit.logs()) == 3        # entered, asleep, expired


@pytest.mark.parametrize("cause, err", [
    (SOFTWARE, 0), (WATCHDOG, 0), (PIN, 0), (DEBUG, 0), (LOCKUP, 0),
    (PIN | SOFTWARE | WATCHDOG, 0), (POR, -5),
])
def test_another_reset_starts_the_hour_again(unit, cause, err):
    unit.enter()
    unit.run(ms=50 * MIN, first=True)
    unit.boot(cause=cause, cause_err=err)
    assert unit.held and not unit.lib.h_swapped()   # main() parks the board
    assert unit.run(ms=HOUR - SEC) == "running"
    assert unit.sent() == [] and unit.count("modem_init") == 0
    unit.boot(cause=cause, cause_err=err)
    assert unit.run() == "reboot"
    assert unit.events("reboot")[0][0] == HOUR
    assert unit.sent() == [] and unit.rec("expired") == 1


def test_a_request_retargeted_at_entry(unit):
    unit.boot(server=reply(8, "v4.0p2"))
    unit.lib.h_token(b"im=7:" + NEW.encode())
    assert unit.lib.h_accept()
    assert unit.run(ms=MIN, first=True) == "running"
    assert (unit.rec("seq"), unit.lib.h_target()) == (8, b"v4.0p2")


def test_a_cancel_already_in_the_answer_to_wait(unit):
    unit.boot(server=CANCEL)
    unit.lib.h_token(b"im=7:" + NEW.encode())
    assert unit.lib.h_accept()
    assert unit.run(first=True) == "reboot"
    assert unit.sent() == ["F,im,7,wait", "F,im,7,cancelled"]
    assert unit.rec("active") == 0


def test_an_entry_that_cannot_be_stored(unit):
    unit.boot(its_fail=1)
    unit.lib.h_token(b"im=7:" + NEW.encode())
    assert not unit.lib.h_accept() and not unit.lib.h_pending()
    assert unit.sent() == ["F,im,7,error"]
    unit.lib.h_token(b"im=7:" + NEW.encode())   # repeated on every reply
    assert not unit.lib.h_pending()


# -- after the hour -------------------------------------------------------------

def expired(unit, registered=1):
    unit.enter()
    unit.run(first=True)
    unit.boot(registered=registered)
    assert not unit.held
    return unit


def test_the_expiry_is_reported_by_the_next_boot(unit):
    expired(unit)
    unit.lib.h_flush()
    unit.lib.h_flush()
    assert unit.sent() == ["F,im,7,expired"]
    unit.keep()
    assert unit.rec("unsent") == 0
    unit.boot()
    unit.lib.h_flush()
    assert unit.sent() == []


def test_the_expiry_waits_for_a_link(unit):
    expired(unit, registered=0)
    unit.lib.h_flush()
    unit.keep()
    assert unit.sent() == [] and unit.rec("unsent") == 1


def test_a_server_that_still_asks_is_told_again_once_a_minute(unit):
    expired(unit)
    unit.lib.h_flush()
    for _ in range(5):          # replies still carrying the request
        unit.lib.h_token(b"im=7:" + NEW.encode())
        assert not unit.lib.h_pending()         # never entered again
        unit.lib.h_flush()
    assert len(unit.sent("expired")) == 1
    unit.lib.h_advance(61 * SEC)
    unit.lib.h_token(b"im=7:" + NEW.encode())
    unit.lib.h_flush()
    assert len(unit.sent("expired")) == 2
    unit.lib.h_token(b"im=8:" + NEW.encode())   # a new request is taken up
    assert unit.lib.h_pending()


# -- the power cycle ------------------------------------------------------------

@pytest.mark.parametrize("after", [MIN, 59 * MIN])
def test_power_on_with_an_image_installs_it(unit, after):
    unit.enter()
    unit.run(ms=after, first=True)
    unit.boot(cause=POR, server=IMAGE)
    assert unit.held and unit.lib.h_swapped()
    assert unit.run() == "reboot"
    assert unit.sent() == ["F,im,7,check", "F,im,7,update,0.4.2"]
    assert [r for _, r in unit.events("tx")][-1] == "F,fota,staged,0.4.2,0.4.1"
    assert unit.count("modem_connect") == unit.count("download") == 1
    assert unit.count("alert") == unit.count("exp") == 0
    assert (unit.rec("swapped"), unit.rec("attempts")) == (1, 1)


@pytest.mark.parametrize("later", [SOFTWARE, WATCHDOG, PIN, DEBUG, LOCKUP])
def test_the_power_on_is_remembered(unit, later):
    unit.swap()
    unit.boot(cause=POR)
    unit.keep()
    # Stored before anything else ran: this boot ran nothing at all.
    unit.boot(cause=later, server=IMAGE)
    assert unit.held and unit.lib.h_swapped()
    assert unit.run() == "reboot"
    assert unit.count("exp") == 0 and unit.count("download") == 1


def test_the_power_on_stands_even_if_it_cannot_be_stored(unit):
    unit.swap()
    unit.boot(cause=POR, its_fail=1)
    assert unit.lib.h_swapped()
    assert unit.run(ms=2 * HOUR) == "running"
    assert unit.count("exp") == 0 and unit.sent("check")


def test_no_expiry_after_the_power_cycle(unit):
    unit.swap()
    unit.boot(cause=POR)
    assert unit.run(ms=48 * HOUR) == "running"
    assert unit.rec("active") == 1


def test_no_image_alerts_once_and_looks_every_minute_without_reattaching(unit):
    unit.swap()
    unit.boot(cause=POR)
    assert unit.run(ms=6 * HOUR) == "running"
    looks = [at for at, r in unit.events("tx") if r == "F,im,7,check"]
    assert 6 * 60 - 2 <= len(looks) <= 6 * 60 + 1
    assert {b - a for a, b in zip(looks, looks[1:])} == {MIN}
    assert unit.count("modem_init") == unit.count("modem_connect") == 1
    assert unit.count("rescan") == unit.count("radio_up") == 0
    assert unit.count("modem_off") == 0
    assert unit.count("alert") == unit.count("alert_delivered") == 1
    assert NEW in unit.events("alert")[0][1]
    assert unit.sent("noimage") == ["F,im,7,noimage"]
    assert unit.count("manifest") == unit.count("download") == 0
    assert len(unit.logs()) == 2        # looking, and the one change
    assert unit.rec("alerted") == 1
    # A reset later does not alert again.
    unit.boot(cause=WATCHDOG)
    unit.run(ms=HOUR)
    assert unit.count("alert") == 0


def test_a_later_publication_is_installed(unit):
    unit.swap()
    unit.boot(cause=POR, then=[(30 * MIN + 500, {"server": IMAGE})])
    assert unit.run() == "reboot"
    assert unit.events("download")[0][0] == 31 * MIN
    assert unit.count("alert") == unit.count("modem_connect") == 1
    assert unit.sent("update") == ["F,im,7,update,0.4.2"]
    assert len(unit.logs()) == 4    # looking, no image, downloading, staged


def test_a_failing_download_alerts_once_and_retries(unit):
    unit.swap()
    unit.boot(cause=POR, server=IMAGE, download=-5,
              then=[(10 * MIN + 500, {"download": 0})])
    assert unit.run() == "reboot"
    assert [at // MIN for at, _ in unit.events("download")] == [0, 1, 3, 7, 15]
    assert unit.count("alert") == unit.count("modem_connect") == 1
    assert unit.count("rescan") == 0
    # Not a status for every attempt: updating, failed, updating.
    assert [l.split(",")[3] for l in unit.sent() if ",check" not in l] == [
        "update", "failed", "update"]
    assert unit.rec("attempts") == 1


def minutes(unit, word):
    return [at // MIN for at, _ in unit.events(word)]


def test_a_failing_download_backs_off_to_half_an_hour(unit):
    unit.swap()
    unit.boot(cause=POR, server=IMAGE, download=-5)
    assert unit.run(ms=3 * HOUR) == "running"
    attempts = [0, 1, 3, 7, 15, 31, 61, 91, 121, 151]
    assert minutes(unit, "download") == attempts
    # Not even the manifest between attempts, but the look stays every minute.
    assert minutes(unit, "manifest") == attempts
    looks = [at for at, r in unit.events("tx") if r == "F,im,7,check"]
    assert {b - a for a, b in zip(looks, looks[1:])} == {MIN}
    assert len(looks) >= 3 * 60 - 1
    assert [l.split(",")[3] for l in unit.sent() if ",check" not in l] == [
        "update", "failed"]
    # Looking, downloading, failed: nothing for each retry.
    assert unit.count("alert") == 1 and len(unit.logs()) == 3


def test_another_version_ends_the_backoff(unit):
    """And starts its own from one minute."""
    unit.swap()
    unit.boot(cause=POR, server=IMAGE, download=-5,
              then=[(40 * MIN + 500, {"server": reply(ver="0.4.3")})])
    assert unit.run(ms=50 * MIN) == "running"
    assert minutes(unit, "download") == [0, 1, 3, 7, 15, 31, 41, 42, 44, 48]


def test_a_version_withdrawn_and_offered_again_keeps_its_backoff(unit):
    unit.swap()
    unit.boot(cause=POR, server=IMAGE, download=-5,
              then=[(16 * MIN + 500, {"server": NOIMAGE}),
                    (20 * MIN + 500, {"server": IMAGE})])
    assert unit.run(ms=40 * MIN) == "running"
    assert minutes(unit, "download") == [0, 1, 3, 7, 15, 31]
    assert [l.split(",")[3] for l in unit.sent() if ",check" not in l] == [
        "update", "failed", "noimage", "failed"]


def test_a_new_request_ends_the_backoff(unit):
    unit.swap()
    unit.boot(cause=POR, server=IMAGE, download=-5,
              then=[(20 * MIN + 500, {"server": reply(8, ver="0.4.2")})])
    assert unit.run(ms=23 * MIN) == "running"
    assert minutes(unit, "download") == [0, 1, 3, 7, 15, 21, 22]


@pytest.mark.parametrize("look", [IMG_NONE, -5])
def test_only_a_failed_download_backs_off(unit, look):
    unit.swap()
    unit.boot(cause=POR, server=IMAGE, look=look)
    assert unit.run(ms=HOUR) == "running"
    assert minutes(unit, "manifest") == list(range(60))


def test_a_newer_version_that_fails_too_is_told_again(unit):
    """The server must not be left showing `update` for it."""
    unit.swap()
    unit.boot(cause=POR, server=IMAGE, download=-5,
              then=[(5 * MIN + 500, {"server": reply(ver="0.4.3")})])
    assert unit.run(ms=10 * MIN) == "running"
    assert [l.split(",", 3)[3] for l in unit.sent() if ",check" not in l] == [
        "update,0.4.2", "failed,0.4.2", "update,0.4.3", "failed,0.4.3"]
    assert unit.count("alert") == 1


@pytest.mark.parametrize("look, status", [
    (IMG_NONE, "noimage"), (IMG_BLOCKED, "blocked"), (-5, "failed")])
def test_a_manifest_that_will_not_do(unit, look, status):
    unit.swap()
    unit.boot(cause=POR, server=IMAGE, look=look)
    assert unit.run(ms=HOUR) == "running"
    assert len(unit.sent(status)) == 1 and unit.count("alert") == 1
    assert unit.count("download") == 0


def test_an_alert_that_did_not_arrive_is_still_owed(unit):
    unit.swap()
    unit.boot(cause=POR, server="")
    unit.run(ms=10 * MIN)
    assert unit.count("alert") == 0     # nothing known without an answer
    assert unit.count("download") == 0 and unit.rec("alerted") == 0


def test_no_network_waits_for_the_modem_search(unit):
    unit.swap()
    unit.boot(cause=POR, registered=0, server=IMAGE,
              then=[(95 * MIN + 500, {"registered": 1})])
    assert unit.run(ms=2 * HOUR) == "reboot"
    assert unit.count("modem_connect") == 1 and unit.count("rescan") == 0
    # Looked as soon as it registered, not up to a minute later.
    assert unit.events("download")[0][0] <= 95 * MIN + 2 * SEC


def test_a_silent_server_gets_two_new_searches_an_hour_at_most(unit):
    unit.swap()
    unit.boot(cause=POR, server="")
    unit.run(ms=6 * HOUR)
    assert 10 <= unit.count("rescan") <= 12
    assert unit.count("modem_connect") == 1


def test_a_reply_without_the_token_is_no_instruction(unit):
    unit.swap()
    unit.boot(cause=POR, server="1,60,1")
    assert unit.run(ms=HOUR) == "running"
    assert unit.count("download") == unit.count("alert") == 0


# -- cancellation ---------------------------------------------------------------

@pytest.mark.parametrize("when", [0, 17 * MIN + 500])
def test_cancel_is_heard_at_the_next_look(unit, when):
    unit.swap()
    unit.boot(cause=POR, then=[(when, {"server": CANCEL})])
    assert unit.run() == "reboot"
    assert unit.events("reboot")[0][0] <= when + MIN
    assert unit.sent()[-1] == "F,im,7,cancelled"
    assert unit.count("download") == 0
    assert (unit.rec("active"), unit.rec("expired")) == (0, 0)
    # The running image again, as before; the old request is not taken up.
    unit.boot(cause=SOFTWARE)
    assert not unit.held
    unit.lib.h_token(b"im=7:" + NEW.encode())
    assert not unit.lib.h_pending()
    unit.lib.h_flush()
    assert unit.sent() == []


def test_a_board_change_applies_at_the_next_look(unit):
    unit.swap()
    unit.boot(cause=POR, then=[
        (10 * MIN + 500, {"server": reply(8, "v4.0p2")}),
        (20 * MIN + 500, {"server": reply(8, "v4.0p2", "0.4.2")})])
    assert unit.run() == "reboot"
    assert (unit.rec("seq"), unit.lib.h_target()) == (8, b"v4.0p2")
    assert unit.events("manifest") == [(21 * MIN, "v4.0p2")]
    assert unit.sent("noimage") == ["F,im,7,noimage", "F,im,8,noimage"]
    assert unit.count("alert") == 2 and unit.count("modem_connect") == 1


def test_the_configured_board_at_the_power_cycle_wins(unit):
    """Changed while the unit slept: the first answer names it."""
    unit.swap()
    unit.boot(cause=POR, server=reply(9, "v4.0p2", "0.4.2"))
    assert unit.run() == "reboot"
    assert unit.events("manifest") == [(0, "v4.0p2")]
    assert unit.sent() == ["F,im,7,check", "F,im,9,update,0.4.2"]


# -- the running board ----------------------------------------------------------

@pytest.mark.parametrize("ver", [None, "0.4.1", "0.4.0"])
def test_the_running_board_with_nothing_newer_is_done(unit, ver):
    unit.swap(target=OLD)
    unit.boot(cause=POR, server=reply(7, OLD, ver))
    assert unit.run() == "reboot"
    assert len(unit.sent("done")) == 1
    assert unit.count("download") == unit.count("alert") == 0
    assert unit.rec("active") == 0


def test_the_running_board_takes_a_newer_version(unit):
    unit.swap(target=OLD)
    unit.boot(cause=POR, server=reply(7, OLD, "0.4.2"))
    assert unit.run() == "reboot"
    assert unit.count("download") == 1


def test_an_inhibited_build(libs, tmp_path):
    unit = Unit(libs, tmp_path, inhibit=True)
    unit.swap()
    unit.boot(cause=POR, server=IMAGE)
    assert unit.run(ms=HOUR) == "running"
    assert len(unit.sent("inhibit")) == 1 and unit.count("alert") == 1
    assert unit.count("download") == 0


# -- the new image, and a reverted one ------------------------------------------

def test_the_new_image_runs_and_ends_the_mode(unit):
    unit.swap()
    unit.boot(cause=POR, server=IMAGE)
    unit.run()
    unit.boot(board=NEW, ver=V1 + 1)
    assert not unit.held
    unit.lib.h_complete()
    unit.keep()
    assert unit.rec("active") == 0
    unit.boot(board=NEW, ver=V1 + 1, cause=POR)
    assert not unit.held


@pytest.mark.parametrize("reset", [SOFTWARE, WATCHDOG, POR])
def test_a_reverted_image_returns_to_the_mode(unit, reset):
    unit.swap()
    unit.boot(cause=POR, server=IMAGE)
    assert unit.run() == "reboot"
    # MCUboot put the old image back: no board GPIO, report, one more try.
    unit.boot(cause=reset, server=IMAGE)
    assert unit.held and unit.lib.h_swapped()
    assert unit.run() == "reboot"
    assert unit.count("fota_failed_sent") == 1 and unit.count("exp") == 0
    assert unit.rec("attempts") == 2
    # Reverted again: not a third time, and a person is told.
    unit.boot(cause=SOFTWARE, server=IMAGE)
    assert unit.run(ms=HOUR) == "running"
    assert unit.count("download") == 0
    assert len(unit.sent("blocked")) == 1 and unit.count("alert") == 1
    # A newer one goes in.
    unit.boot(cause=SOFTWARE, server=reply(ver="0.4.3"))
    assert unit.run() == "reboot"
    assert unit.count("download") == 1 and unit.rec("attempts") == 1


# -- main.c ---------------------------------------------------------------------

def test_main_parks_or_leaves_the_board_alone_before_any_bring_up():
    with open(os.path.join(SRC, "main.c"), encoding="utf-8") as f:
        text = f.read()
    body = text[text.index("\nint main(void)"):]
    held = body.index("if (install_held_boot())")
    assert held < body.index("hw_gpio_init()")
    assert re.search(r"if \(!install_swapped\(\)\) \{\s*"
                     r"install_park_after_reset\(\);\s*\}\s*"
                     r"install_run\(false\);", body[held:])
    for call in ("hw_domain_init", "extflash_init", "hw_selftest",
                 "hw_power_init", "hw_accel_init", "hw_can_init",
                 "ignition_read", "battery_read_voltage", "led_"):
        assert call not in body[:held], call
