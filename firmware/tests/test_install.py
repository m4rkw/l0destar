"""Host tests for installation mode: src/install_core.h (the im= reply token, the
stored record, what a boot, an instruction and a manifest mean, whether the
carrier has been swapped).  test_install_flow.py runs install.c itself.

The header is compiled with the host compiler behind a small wrapper and called
through ctypes.

    uv run --python 3.12 --with pytest pytest -q firmware/tests/test_install.py
"""
import ctypes as C
import os
import subprocess
import tempfile

import pytest

HERE = os.path.dirname(os.path.abspath(__file__))
FW = os.path.dirname(HERE)
SRC = os.environ.get("GNSS_SRC", os.path.join(FW, "src"))

WRAPPER = """
#include <stdio.h>
#include "install_core.h"

int board_valid(const char *b) { return install_board_valid(b, strlen(b)); }

static struct install_token tok;
int take(char *cmd) { return install_take_im(cmd, &tok); }
int reply(const char *r) { return install_reply_token(r, &tok); }
int tok_on(void) { return tok.on; }
unsigned tok_seq(void) { return tok.seq; }
const char *tok_board(void) { return tok.board; }
const char *tok_ver(void) { return tok.ver; }

static struct install_token mk(int on, unsigned seq, const char *board)
{
    struct install_token t = { 0 };
    t.on = on; t.seq = seq; strncpy(t.board, board, sizeof(t.board) - 1);
    return t;
}

static struct install_rec rec;
void rec_enter(unsigned seq, const char *target, unsigned ver, const char *board)
{ struct install_token t = mk(1, seq, target); install_rec_enter(&rec, &t, ver, board); }
void rec_staged(unsigned ver) { install_rec_staged(&rec, ver); }
void rec_expire(void) { install_rec_expire(&rec); }
void rec_set_active(int a) { rec.active = a; }
void rec_set_alerted(void) { rec.alerted = 1; }
int rec_attempts(void) { return rec.attempts; }
int rec_report(void) { return rec.report; }
int rec_alerted(void) { return rec.alerted; }
int rec_active(void) { return rec.active; }
int rec_expired(void) { return rec.expired; }
int rec_unsent(void) { return rec.unsent; }
int rec_valid(int len_delta) { return install_rec_valid(&rec, sizeof(rec) + len_delta); }
void rec_corrupt(int what)
{
    if (what == 0) rec.magic ^= 1;
    if (what == 1) rec.active = 2;
    if (what == 2) memset(rec.target, 'a', sizeof(rec.target));
    if (what == 3) memset(rec.owner_board, 'a', sizeof(rec.owner_board));
    if (what == 4) rec.swapped = 2;
}
int follow(int on, unsigned seq, const char *target)
{ struct install_token t = mk(on, seq, target); return install_rec_follow(&rec, &t); }
int rec_swapped(void) { return rec.swapped; }
unsigned rec_seq(void) { return rec.seq; }
unsigned rec_owner_ver(void) { return rec.owner_ver; }
const char *rec_target(void) { return rec.target; }
int is_por(int err, unsigned cause) { return install_is_por(err, cause); }
int note_por(int por) { return install_note_por(&rec, por); }
int boot(int have, unsigned ver, const char *board)
{ return install_boot_decide(have ? &rec : NULL, ver, board); }
int idle_enter(int have, int on, unsigned seq)
{ struct install_token t = mk(on, seq, "v3.4"); return install_idle_enter(have ? &rec : NULL, &t); }
int idle_expired(int have, int on, unsigned seq)
{ struct install_token t = mk(on, seq, "v3.4"); return install_idle_expired(have ? &rec : NULL, &t); }
int version(unsigned avail, const char *running, unsigned ver)
{ return install_version_decide(&rec, avail, running, ver); }
int image(const char *manifest, unsigned avail, const char *running, unsigned ver)
{ return install_image_decide(&rec, manifest, avail, running, ver); }
int sleep_ms(void) { return INSTALL_SLEEP_MS; }
int check_ms(void) { return INSTALL_CHECK_MS; }
int rescan_ms(void) { return INSTALL_RESCAN_MS; }
"""

BOOT_NORMAL, BOOT_HOLD, BOOT_INSTALLED = range(3)
IMG_INSTALL, IMG_CURRENT, IMG_NONE, IMG_BLOCKED = range(4)


@pytest.fixture(scope="module")
def lib():
    d = tempfile.mkdtemp()
    c = os.path.join(d, "w.c")
    so = os.path.join(d, "libw.so")
    with open(c, "w") as f:
        f.write(WRAPPER)
    subprocess.run(["cc", "-std=gnu11", "-Wall", "-Wextra", "-Werror",
                    "-Wno-unused-function", "-shared", "-fPIC", "-o", so, c,
                    "-I", SRC], check=True)
    so = C.CDLL(so)
    so.tok_board.restype = so.tok_ver.restype = C.c_char_p
    so.tok_seq.restype = C.c_uint
    so.rec_target.restype = C.c_char_p
    so.rec_seq.restype = so.rec_owner_ver.restype = C.c_uint
    return so


def test_the_times(lib):
    assert (lib.sleep_ms(), lib.check_ms(), lib.rescan_ms()) == (
        3600000, 60000, 1800000)


# -- the reply token ----------------------------------------------------------

def take(lib, text):
    buf = C.create_string_buffer(text.encode(), 256)
    found = lib.take(buf)
    return found, buf.value.decode()


def token(lib):
    return lib.tok_on(), lib.tok_seq(), lib.tok_board().decode()


@pytest.mark.parametrize("cmd, ver", [
    ("im=7:v4.0p2+kline", ""),
    ("im=7:v4.0p2+kline:0.4.150", "0.4.150"),
    ("im=7:v4.0p2+kline:255.255.255", "255.255.255"),
])
def test_the_published_version(lib, cmd, ver):
    assert take(lib, cmd + ",locate") == (1, "locate")
    assert token(lib) == (1, 7, "v4.0p2+kline")
    assert lib.tok_ver().decode() == ver


def test_board_ids(lib):
    assert lib.board_valid(b"v5.0p2+can+kline")
    for bad in (b"", b"v" * 32, b"v3.4 ", b"v3.4,x", b"v3:4", b"v3.4=1"):
        assert not lib.board_valid(bad)


@pytest.mark.parametrize("cmd, left", [
    ("im=1764412345:v5.0p2+can+kline", ""),
    ("im=1764412345:v5.0p2+can+kline,locate", "locate"),
    ("locate,im=1764412345:v5.0p2+can+kline", "locate"),
    ("int=60,im=1764412345:v5.0p2+can+kline,fota=0.4.9",
     "int=60,fota=0.4.9"),
])
def test_take_token(lib, cmd, left):
    assert take(lib, cmd) == (1, left)
    assert token(lib) == (1, 1764412345, "v5.0p2+can+kline")


def test_take_cancel(lib):
    assert take(lib, "im=0,gx=off") == (1, "gx=off")
    assert token(lib) == (0, 0, "")


def test_take_first_of_two(lib):
    assert take(lib, "im=5:v3.4,im=0") == (1, "")
    assert token(lib) == (1, 5, "v3.4")


@pytest.mark.parametrize("bad", [
    "im=1", "im=", "im=:v3.4", "im=5:", "im=0:v3.4", "im=x:v3.4",
    "im=4294967296:v3.4", "im=12345678901:v3.4", "im=5:v3 4", "im=5v3.4",
    "im=5:" + "v" * 32, "im=5:v3.4:", "im=5:v3.4:x", "im=5:v3.4:1.2.3:4",
    "im=5:v3.4:" + "1" * 12, "im=5::0.4.1",
])
def test_malformed_is_removed_but_not_followed(lib, bad):
    assert take(lib, "locate,%s,os=0" % bad) == (0, "locate,os=0")


@pytest.mark.parametrize("cmd", ["", "locate", "aim=5:v3.4", "sim=0", "int=60"])
def test_others_untouched(lib, cmd):
    assert take(lib, cmd) == (0, cmd)


def test_largest_seq(lib):
    assert take(lib, "im=4294967295:v3.4")[0] == 1
    assert lib.tok_seq() == 4294967295


@pytest.mark.parametrize("resp, found", [
    ("1,3600,1,im=7:v4.0p2+kline", 1),
    ("1,3600,1,im=0", 1),
    ("1,3600,1,im=7:v4.0p2+kline,locate,backup=0", 1),
    ("1,3600,1,locate,im=0", 1),
    ("1,3600,1", 0),
    ("1,3600,1,locate", 0),
    ("1,3600,1,im=junk", 0),
    ("0,3600,1,im=0", -1),
    ("", -1),
    ("1,3600", -1),
])
def test_reply_token(lib, resp, found):
    assert lib.reply(resp.encode()) == found


# -- the record and what it means ---------------------------------------------

V1, V2 = 0x000409, 0x00040A


def entered(lib, target=b"v5.0p2+can", seq=7, ver=V1, board=b"v3.4+kline"):
    lib.rec_enter(seq, target, ver, board)


def test_record_validity(lib):
    entered(lib)
    assert lib.rec_valid(0)
    assert not lib.rec_valid(1) and not lib.rec_valid(-1)
    for what in range(5):
        entered(lib)
        lib.rec_corrupt(what)
        assert not lib.rec_valid(0), what


def test_the_image_that_entered_comes_back_to_the_mode(lib):
    entered(lib)
    assert lib.boot(1, V1, b"v3.4+kline") == BOOT_HOLD
    # also after a staged image was reverted
    lib.rec_staged(V2)
    assert lib.boot(1, V1, b"v3.4+kline") == BOOT_HOLD


def test_another_image_runs_normally(lib):
    entered(lib)
    assert lib.boot(1, V2, b"v3.4+kline") == BOOT_INSTALLED     # newer
    assert lib.boot(1, V1, b"v5.0p2+can") == BOOT_INSTALLED     # another board


def test_no_record_or_finished_is_normal(lib):
    entered(lib)
    assert lib.boot(0, V1, b"v3.4+kline") == BOOT_NORMAL
    lib.rec_set_active(0)
    assert lib.boot(1, V1, b"v3.4+kline") == BOOT_NORMAL


def test_a_request_is_taken_up_once(lib):
    entered(lib, seq=7)
    lib.rec_set_active(0)
    assert lib.idle_enter(0, 1, 7)              # nothing stored
    assert not lib.idle_enter(1, 1, 7)          # done, expired or cancelled
    assert lib.idle_enter(1, 1, 8)              # a new request
    assert lib.idle_enter(1, 1, 6)              # any other number
    assert not lib.idle_enter(1, 0, 0)
    assert not lib.idle_enter(0, 0, 0)


def test_expiry(lib):
    entered(lib, seq=7)
    assert not lib.idle_expired(1, 1, 7)        # still in the mode
    lib.rec_expire()
    assert (lib.rec_active(), lib.rec_expired(), lib.rec_unsent()) == (0, 1, 1)
    assert lib.boot(1, V1, b"v3.4+kline") == BOOT_NORMAL
    assert lib.idle_expired(1, 1, 7) and not lib.idle_enter(1, 1, 7)
    assert not lib.idle_expired(1, 1, 8) and not lib.idle_expired(1, 0, 0)
    assert not lib.idle_expired(0, 1, 7)
    entered(lib, seq=8)
    assert (lib.rec_expired(), lib.rec_unsent()) == (0, 0)


def test_a_cancelled_request_is_not_an_expired_one(lib):
    entered(lib, seq=7)
    lib.rec_set_active(0)
    assert not lib.idle_expired(1, 1, 7)


# -- the carrier swap ---------------------------------------------------------

def test_only_a_reset_with_no_cause_is_a_power_on(lib):
    assert lib.is_por(0, 0)
    for bit in range(32):
        assert not lib.is_por(0, 1 << bit)
    assert not lib.is_por(-5, 0)


def test_the_power_on_is_noted_once(lib):
    entered(lib)
    assert lib.rec_swapped() == 0
    assert not lib.note_por(0) and lib.rec_swapped() == 0
    assert lib.note_por(1) and lib.rec_swapped() == 1
    assert not lib.note_por(1) and not lib.note_por(0) and lib.rec_swapped() == 1
    entered(lib)
    lib.rec_set_active(0)
    assert not lib.note_por(1)


def test_following_the_server(lib):
    entered(lib, seq=7)
    lib.note_por(1)
    lib.rec_staged(V2)
    lib.rec_set_alerted()
    assert not lib.follow(1, 7, b"v5.0p2+can")      # the same
    assert not lib.follow(0, 0, b"")                # a cancel is not followed
    assert lib.rec_alerted() == 1
    assert lib.follow(1, 8, b"v4.0")
    assert (lib.rec_seq(), lib.rec_target(), lib.rec_swapped()) == (
        8, b"v4.0", 1)
    assert (lib.rec_attempts(), lib.rec_report(), lib.rec_alerted()) == (0, 0, 0)
    assert lib.rec_owner_ver() == V1
    assert lib.boot(1, V1, b"v3.4+kline") == BOOT_HOLD and lib.rec_valid(0)
    assert lib.follow(1, 8, b"v4.0p2")              # the board alone
    entered(lib, seq=9)                             # entered afresh: not seen
    assert lib.rec_swapped() == 0


# -- which image counts -------------------------------------------------------

def test_image_for_another_board_any_version(lib):
    entered(lib)
    for avail in (V1 - 1, V1, V2):
        assert lib.version(avail, b"v3.4+kline", V1) == IMG_INSTALL
        assert lib.image(b"v5.0p2+can", avail, b"v3.4+kline", V1) == IMG_INSTALL


def test_no_version_named_is_no_image(lib):
    entered(lib)
    assert lib.version(0, b"v3.4+kline", V1) == IMG_NONE


def test_image_must_name_the_configured_board(lib):
    entered(lib)
    for manifest in (None, b"v3.4+kline", b"v5.0p2", b"v5.0p2+can+kline"):
        assert lib.image(manifest, V2, b"v3.4+kline", V1) == IMG_NONE


def test_other_interfaces_are_another_board(lib):
    entered(lib, target=b"v3.4+can")
    assert lib.version(V1 - 1, b"v3.4+kline", V1) == IMG_INSTALL


def test_image_same_board(lib):
    entered(lib, target=b"v3.4+kline")
    assert lib.image(b"v3.4+kline", V2, b"v3.4+kline", V1) == IMG_INSTALL
    for avail in (0, V1, V1 - 1):
        assert lib.version(avail, b"v3.4+kline", V1) == IMG_CURRENT


def test_image_that_failed_twice(lib):
    entered(lib)
    lib.rec_staged(V2)
    assert (lib.rec_attempts(), lib.rec_report()) == (1, 1)
    assert lib.image(b"v5.0p2+can", V2, b"v3.4+kline", V1) == IMG_INSTALL
    lib.rec_staged(V2)
    assert lib.image(b"v5.0p2+can", V2, b"v3.4+kline", V1) == IMG_BLOCKED
    assert lib.version(V2, b"v3.4+kline", V1) == IMG_BLOCKED
    assert lib.image(b"v5.0p2+can", V2 + 1, b"v3.4+kline", V1) == IMG_INSTALL
    lib.rec_staged(V2 + 1)
    assert lib.rec_attempts() == 1
    entered(lib, seq=8)                         # a new request starts afresh
    assert (lib.rec_attempts(), lib.rec_report()) == (0, 0)
