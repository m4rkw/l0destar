"""Host tests for src/lastpos_core.h: the stored position's encoding and the
decision whether a new one is worth a flash write.

    uv run --python 3.12 --with pytest pytest -q tests/test_lastpos.py
"""
import ctypes as C
import os
import subprocess
import tempfile

import pytest

HERE = os.path.dirname(os.path.abspath(__file__))
SRC = os.environ.get("LASTPOS_SRC", os.path.join(HERE, "..", "src"))

WRAPPER = r"""
#include "lastpos_core.h"
int enc(const char *la, const char *lo, float alt, float hdg, struct lp_pos *p)
{ return lp_from_text(la, lo, alt, hdg, p); }
void fmt(int32_t e6, char *out) { lp_fmt(e6, out, 16); }
void put(struct lp_store *s, const struct lp_pos *p) { lp_store_put(s, p); }
int sok(const struct lp_store *s) { return lp_store_ok(s); }
int valid(const struct lp_pos *p) { return lp_valid(p); }
"""


class Pos(C.Structure):
    _fields_ = [("version", C.c_uint8), ("pad", C.c_uint8), ("alt_dm", C.c_int16),
                ("hdg_d10", C.c_uint16), ("lat_e6", C.c_int32), ("lon_e6", C.c_int32)]


class Store(C.Structure):
    _fields_ = [("magic", C.c_uint32), ("pos", Pos), ("sum", C.c_uint32)]


@pytest.fixture(scope="module")
def lib():
    with tempfile.TemporaryDirectory() as d:
        c = os.path.join(d, "w.c")
        so = os.path.join(d, "w.so")
        open(c, "w").write(WRAPPER)
        subprocess.run(["cc", "-std=c11", "-Wall", "-Wextra", "-Werror", "-O1", "-shared",
                        "-fPIC", "-I", SRC, c, "-o", so, "-lm"], check=True)
        l = C.CDLL(so)
        l.enc.argtypes = [C.c_char_p, C.c_char_p, C.c_float, C.c_float, C.POINTER(Pos)]
        l.put.argtypes = [C.POINTER(Store), C.POINTER(Pos)]
        l.sok.argtypes = [C.POINTER(Store)]
        l.valid.argtypes = [C.POINTER(Pos)]
        yield l


def enc(lib, lat, lon, alt=12.3, hdg=45.6):
    p = Pos()
    ok = lib.enc(lat.encode(), lon.encode(), alt, hdg, C.byref(p))
    return ok, p


def fmt(lib, e6):
    b = C.create_string_buffer(16)
    lib.fmt(e6, b)
    return b.value.decode()


@pytest.mark.parametrize("lat,lon", [
    ("51.507351", "-0.127758"), ("-33.868820", "151.209296"), ("0.000000", "0.000000"),
    ("-0.000123", "0.000001"), ("89.999999", "-179.999999"), ("51.5", "-0.1")])
def test_text_round_trip(lib, lat, lon):
    ok, p = enc(lib, lat, lon)
    assert ok
    assert fmt(lib, p.lat_e6) == "%.6f" % float(lat)
    assert fmt(lib, p.lon_e6) == "%.6f" % float(lon)


def test_alt_and_heading(lib):
    ok, p = enc(lib, "51.5", "-0.1", 12.34, 359.9)
    assert p.alt_dm == 123 and p.hdg_d10 == 3599
    ok, p = enc(lib, "51.5", "-0.1", 99999.0, 400.0)  # junk reads as 0, not a rejection
    assert ok and p.alt_dm == 0 and p.hdg_d10 == 0


@pytest.mark.parametrize("lat,lon", [("", "1.0"), ("1.0", ""), ("abc", "1"), ("91.0", "0"),
                                    ("0", "181"), ("1.0x", "1")])
def test_bad_text_refused(lib, lat, lon):
    assert enc(lib, lat, lon)[0] == 0


def test_valid_rejects_foreign_blob(lib):
    ok, p = enc(lib, "51.5", "-0.1")
    assert lib.valid(C.byref(p))
    p.version = 9
    assert not lib.valid(C.byref(p))
    ok, p = enc(lib, "51.5", "-0.1")
    p.lat_e6 = 95000000
    assert not lib.valid(C.byref(p))


def test_store_round_trip(lib):
    _, p = enc(lib, "51.5", "-0.1")
    st = Store()
    assert not lib.sok(C.byref(st))            # zeroed RAM: none
    lib.put(C.byref(st), C.byref(p))
    assert lib.sok(C.byref(st))
    assert st.magic == 0x10DE1A57


def test_store_rejects_garbage(lib):
    _, p = enc(lib, "51.5", "-0.1")
    st = Store()
    lib.put(C.byref(st), C.byref(p))
    st.pos.lat_e6 ^= 1                         # a flipped bit
    assert not lib.sok(C.byref(st))
    lib.put(C.byref(st), C.byref(p))
    st.magic = 0
    assert not lib.sok(C.byref(st))
    lib.put(C.byref(st), C.byref(p))
    st.sum ^= 0x100                            # torn write: sum not yet sealed
    assert not lib.sok(C.byref(st))
    ctypes_noise = bytes(range(1, 25))         # power-on RAM
    C.memmove(C.byref(st), ctypes_noise, C.sizeof(st))
    assert not lib.sok(C.byref(st))
