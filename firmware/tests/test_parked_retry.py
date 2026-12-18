"""Host tests for src/parked_retry_core.h: the parked delivery retry window.

    uv run --python 3.12 --with pytest pytest -q firmware/tests/test_parked_retry.py
"""
import ctypes as C
import os
import subprocess
import tempfile

import pytest

SRC = os.environ.get("GNSS_SRC", os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "src"))

WRAPPER = """
#include "parked_retry_core.h"
static struct parked_retry r;
void start(long long now, int w, int s) { parked_retry_start(&r, now, w, s); }
int poll(long long now, int reg, int backlog, int s) { return parked_retry_poll(&r, now, reg, backlog, s); }
int wait_s(long long now) { return parked_retry_wait_s(&r, now); }
int active(void) { return r.active; }
static struct parked_backoff b;
int bo_parse(const char *s, int *g, int m) { return parked_backoff_parse(s, g, m); }
void bo_start(long long a, int w, const int *g, int n) { parked_backoff_start(&b, a, w, g, n); }
int bo_poll(long long now, int backlog, int tt, int skip) { return parked_backoff_poll(&b, now, backlog, tt, skip); }
int bo_wait(long long now) { return parked_backoff_wait_s(&b, now); }
int bo_active(void) { return b.active; }
"""

IDLE, WAIT, SEND, DONE, LOST, EXPIRED = range(6)


@pytest.fixture(scope="module")
def lib():
    d = tempfile.mkdtemp()
    c = os.path.join(d, "w.c")
    so = os.path.join(d, "w.so")
    open(c, "w").write(WRAPPER)
    subprocess.check_call(["cc", "-shared", "-fPIC", "-I", SRC, "-o", so, c])
    L = C.CDLL(so)
    L.start.argtypes = [C.c_longlong, C.c_int, C.c_int]
    L.poll.argtypes = [C.c_longlong, C.c_int, C.c_int, C.c_int]
    L.wait_s.argtypes = [C.c_longlong]
    L.bo_parse.argtypes = [C.c_char_p, C.POINTER(C.c_int), C.c_int]
    L.bo_start.argtypes = [C.c_longlong, C.c_int, C.POINTER(C.c_int), C.c_int]
    L.bo_poll.argtypes = [C.c_longlong, C.c_int, C.c_int, C.c_int]
    L.bo_wait.argtypes = [C.c_longlong]
    return L


def test_off_when_window_zero(lib):
    lib.start(0, 0, 60)
    assert not lib.active()
    assert lib.poll(100000, 1, 5, 60) == IDLE
    assert lib.wait_s(0) == 0


def test_retries_then_expires(lib):
    lib.start(0, 300, 60)
    assert lib.poll(30000, 1, 2, 60) == WAIT
    assert lib.wait_s(30000) == 30
    sends = 0
    for t in range(60000, 300000, 10000):
        if lib.poll(t, 1, 2, 60) == SEND:
            sends += 1
    assert sends == 4
    assert lib.poll(300000, 1, 2, 60) == EXPIRED
    assert lib.poll(310000, 1, 2, 60) == IDLE


def test_done_when_backlog_empty(lib):
    lib.start(0, 300, 60)
    assert lib.poll(1000, 1, 0, 60) == DONE
    assert not lib.active()


def test_lost_registration_hands_over(lib):
    lib.start(0, 300, 60)
    assert lib.poll(70000, 0, 3, 60) == LOST
    assert not lib.active()


def test_wait_never_overshoots_window(lib):
    lib.start(0, 90, 60)
    assert lib.poll(60000, 1, 1, 60) == SEND
    assert lib.wait_s(60000) == 30     # the window ends before the next spacing
    assert lib.wait_s(95000) == 1


def test_empty_beats_lost(lib):
    lib.start(0, 300, 60)
    assert lib.poll(1000, 0, 0, 60) == DONE


# --- the later attempts ---
B_IDLE, B_WAIT, B_ATTEMPT, B_LAST, B_DONE, B_EXHAUSTED = range(6)
MIN = 60000


def parse(lib, text):
    g = (C.c_int * 6)()
    n = lib.bo_parse(text.encode(), g, 6)
    return list(g[:n])


def start(lib, anchor=0, window=300, text="10,15,15"):
    g = (C.c_int * 6)(*parse(lib, text))
    lib.bo_start(anchor, window, g, len(parse(lib, text)))


def test_parse(lib):
    assert parse(lib, "10,15,15") == [600, 900, 900]
    assert parse(lib, "") == []
    assert parse(lib, "0") == []
    assert parse(lib, "5,x,7") == [300]
    assert parse(lib, "5,0,7") == [300]
    assert parse(lib, "1,2,3,4,5,6,7,8") == [60, 120, 180, 240, 300, 360]


def test_off_when_empty_or_no_window(lib):
    start(lib, text="")
    assert not lib.bo_active()
    assert lib.bo_poll(10 * MIN, 3, 9999, 60) == B_IDLE
    start(lib, window=0)
    assert not lib.bo_active()


def test_attempts_at_15_30_45(lib):
    start(lib, anchor=1000)
    assert lib.bo_wait(1000 + 5 * MIN) == 600          # first one 10 min on
    assert lib.bo_poll(1000 + 14 * MIN, 2, 2760, 60) == B_WAIT
    assert lib.bo_poll(1000 + 15 * MIN, 2, 2700, 60) == B_ATTEMPT
    assert lib.bo_wait(1000 + 16 * MIN) == 14 * 60
    assert lib.bo_poll(1000 + 30 * MIN, 2, 1800, 60) == B_ATTEMPT
    assert lib.bo_poll(1000 + 45 * MIN, 2, 900, 60) == B_LAST
    assert not lib.bo_active()
    assert lib.bo_poll(1000 + 46 * MIN, 2, 840, 60) == B_IDLE


def test_stops_when_backlog_empty(lib):
    start(lib)
    assert lib.bo_poll(15 * MIN, 2, 2700, 60) == B_ATTEMPT
    assert lib.bo_poll(20 * MIN, 0, 2400, 60) == B_DONE
    assert not lib.bo_active()
    assert lib.bo_poll(30 * MIN, 5, 1800, 60) == B_IDLE


def test_empty_before_first_attempt(lib):
    start(lib)
    assert lib.bo_poll(7 * MIN, 0, 3200, 60) == B_DONE


def test_skip_near_timed_report(lib):
    start(lib)
    # timed report 30 s after the 15 min point (e.g. a short interval)
    assert lib.bo_poll(15 * MIN, 2, 30, 60) == B_WAIT      # skipped, 30 and 45 remain
    assert lib.bo_poll(30 * MIN, 2, 3600, 60) == B_ATTEMPT


def test_all_skipped_is_exhausted(lib):
    start(lib)
    assert lib.bo_poll(15 * MIN, 2, 10, 60) == B_WAIT
    assert lib.bo_poll(30 * MIN, 2, 10, 60) == B_WAIT
    assert lib.bo_poll(45 * MIN, 2, 10, 60) == B_EXHAUSTED
    assert not lib.bo_active()


def test_late_loop_runs_only_the_latest_due(lib):
    start(lib)
    assert lib.bo_poll(31 * MIN, 2, 1700, 60) == B_ATTEMPT   # 15 coalesced into 30
    assert lib.bo_poll(31 * MIN + 1000, 2, 1700, 60) == B_WAIT
    assert lib.bo_poll(46 * MIN, 2, 800, 60) == B_LAST


def test_timed_report_stays_anchored(lib):
    """main.c charges an attempt's duration to the countdown: a model of that.

    The countdown is decremented by the time slept, minus nothing for work;
    charging the work makes remaining == interval - (now - anchor) throughout,
    so the report falls 60 min after key-off whatever the attempts cost.
    """
    interval = 3600
    start(lib)
    now = 0.0
    remaining = interval
    while True:
        wait = lib.bo_wait(int(now * 1000))
        if wait == 0:
            break
        now += wait                      # the sleep: elapsed counted
        remaining -= wait
        act = lib.bo_poll(int(now * 1000), 2, remaining, 60)
        if act in (B_ATTEMPT, B_LAST):
            cost = 75                    # connect + deliver, not in `elapsed`
            now += cost
            remaining -= cost            # the charge main.c makes
    assert remaining == interval - now
    assert now + remaining == interval
