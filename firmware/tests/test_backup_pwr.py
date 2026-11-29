"""Host tests for src/backup_pwr.h: when the sleep loop acts on v5.0p2's
BACKUP_PWR signal, what a level means, and the hold-off for one that will not
stay put.

    uv run --python 3.12 --with pytest pytest -q firmware/tests/test_backup_pwr.py
"""
import ctypes as C
import os
import subprocess
import tempfile

import pytest

SRC = os.environ.get("GNSS_SRC", os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "src"))

WRAPPER = """
#include "backup_pwr.h"
static struct bkp_pwr b;
void start(int on_backup) { bkp_pwr_start(&b, on_backup); }
int handled(void) { return b.handled; }
int watched(long long now) { return bkp_pwr_watched(&b, now); }
int pending(int level, long long now) { return bkp_pwr_pending(&b, level, now); }
int take(int level, long long now) { return bkp_pwr_take(&b, level, now); }
int wait_s(long long now, int secs) { return bkp_pwr_wait_s(&b, now, secs); }
int look(int level, int on_backup) { return bkp_pwr_look_for(level, on_backup); }
"""

NONE, CUT, RESTORE = range(3)
BURST, BURST_MS, HOLD_MS = 6, 60000, 60000


@pytest.fixture(scope="module")
def lib():
    d = tempfile.mkdtemp()
    c = os.path.join(d, "w.c")
    so = os.path.join(d, "libw.so")
    with open(c, "w") as f:
        f.write(WRAPPER)
    subprocess.run(["cc", "-std=c11", "-Wall", "-Wextra", "-Werror", "-shared", "-fPIC", "-o", so, c,
                    "-I", SRC], check=True)
    lib = C.CDLL(so)
    lib.watched.argtypes = [C.c_longlong]
    lib.pending.argtypes = [C.c_int, C.c_longlong]
    lib.take.argtypes = [C.c_int, C.c_longlong]
    lib.wait_s.argtypes = [C.c_longlong, C.c_int]
    return lib


@pytest.mark.parametrize("level, on_backup, expected", [
    (1, 0, CUT), (0, 1, RESTORE), (1, 1, NONE), (0, 0, NONE)])
def test_what_a_level_means(lib, level, on_backup, expected):
    assert lib.look(level, on_backup) == expected


def test_a_parked_unit_on_car_power_waits_for_high(lib):
    lib.start(0)
    assert not lib.pending(0, 1000)
    assert lib.pending(1, 1000)


def test_one_already_on_backup_waits_for_low(lib):
    lib.start(1)
    assert not lib.pending(1, 1000)
    assert lib.pending(0, 1000)


def test_a_level_that_stays_is_acted_on_once(lib):
    """The comparator can sit high over a weak car battery that still feeds the
    rail: one look, then nothing until it moves."""
    lib.start(0)
    assert lib.take(1, 1000) == 0
    assert not lib.pending(1, 2000)
    assert not lib.pending(1, 3600 * 1000)
    assert lib.pending(0, 3000)


def test_a_cut_and_its_return(lib):
    lib.start(0)
    assert lib.take(1, 0) == 0
    assert lib.take(0, 900000) == 0
    assert lib.pending(1, 901000)


def test_a_signal_that_will_not_stay_put_is_held_off(lib):
    lib.start(0)
    for i in range(BURST - 1):
        assert lib.take(1 - i % 2, 1000 * i) == 0
    at = 1000 * (BURST - 1)
    level = 1 - (BURST - 1) % 2
    assert lib.take(level, at) == 1
    assert not lib.watched(at)
    assert not lib.pending(1 - level, at + HOLD_MS - 1)
    assert lib.watched(at + HOLD_MS)
    # and whatever it says by then is acted on
    assert lib.pending(1 - level, at + HOLD_MS)
    assert not lib.pending(level, at + HOLD_MS)


def test_slow_changes_never_hold_off(lib):
    lib.start(0)
    for i in range(40):
        t = i * (BURST_MS // (BURST - 1) + 1000)
        assert lib.take(1 - i % 2, t) == 0
        assert lib.watched(t)


def test_a_new_burst_counts_from_nothing_after_a_hold(lib):
    lib.start(0)
    for i in range(BURST):
        lib.take(1 - i % 2, i)
    after = BURST + HOLD_MS
    for i in range(BURST - 1):
        assert lib.take(1 - i % 2, after + i) == 0
    assert lib.take(1, after + BURST) == 1


def test_entering_sleep_ends_a_hold(lib):
    lib.start(0)
    for i in range(BURST):
        lib.take(1 - i % 2, i)
    assert not lib.watched(10)
    lib.start(0)
    assert lib.watched(10)


def test_the_wait_is_cut_to_the_end_of_a_hold(lib):
    lib.start(0)
    assert lib.wait_s(0, 3600) == 3600
    for i in range(BURST):
        lib.take(1 - i % 2, 0)
    assert lib.wait_s(0, 3600) == HOLD_MS // 1000
    assert lib.wait_s(HOLD_MS - 1, 3600) == 1       # rounded up, never 0
    assert lib.wait_s(HOLD_MS - 1500, 3600) == 2
    assert lib.wait_s(0, 30) == 30                  # a shorter wait stands
    assert lib.wait_s(HOLD_MS, 3600) == 3600
