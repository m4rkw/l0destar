"""Host tests for src/hw_ident_core.h: the hw= field's token writer and the
modem firmware version parser, compiled with the host compiler.

    uv run --python 3.12 --with pytest pytest -q firmware/tests/test_hw_ident.py
"""
import ctypes as C
import os
import subprocess
import tempfile

import pytest

HERE = os.path.dirname(os.path.abspath(__file__))
SRC = os.environ.get("HW_IDENT_SRC", os.path.join(HERE, "..", "src"))

WRAPPER = r"""
#include "hw_ident_core.h"
int add(char *buf, int size, int len, const char *role, const char *value)
{ return (int)hwi_add(buf, (size_t)size, (size_t)len, role, value); }
int modem_fw(const char *resp, char *out, int size)
{ return (int)hwi_modem_fw(resp, out, (size_t)size); }
"""


@pytest.fixture(scope="module")
def lib():
    with tempfile.TemporaryDirectory() as d:
        c = os.path.join(d, "w.c")
        so = os.path.join(d, "w.so")
        open(c, "w").write(WRAPPER)
        subprocess.run(["cc", "-std=c11", "-Wall", "-Wextra", "-Werror", "-O1", "-shared",
                        "-fPIC", "-I", SRC, c, "-o", so], check=True)
        yield C.CDLL(so)


def build(lib, tokens, size=200):
    buf = C.create_string_buffer(size)
    n = 0
    for role, value in tokens:
        n = lib.add(buf, size, n, role.encode(), None if value is None else value.encode())
    assert n == len(buf.value)
    return buf.value.decode()


def test_example_string(lib):
    assert build(lib, [("pm", "INA238"), ("imu", "ASM330LHHX"), ("fl", "C22817"),
                       ("gn", "MAX-M10S"), ("mfw", "2.0.4")]) == \
        "pm:INA238/imu:ASM330LHHX/fl:C22817/gn:MAX-M10S/mfw:2.0.4"


def test_not_fitted_dash_survives(lib):
    # '-' (part not on this board) must reach the server, which drops the role
    assert build(lib, [("pm", "INA238"), ("fl", "-"), ("io", "-")]) == "pm:INA238/fl:-/io:-"


def test_unknown_parts_leave_no_token_or_separator(lib):
    assert build(lib, [("pm", "INA228"), ("fl", None), ("gn", ""), ("mfw", "2.0.4")]) == \
        "pm:INA228/mfw:2.0.4"
    assert build(lib, [("pm", None)]) == ""


def test_values_are_sanitised(lib):
    assert build(lib, [("gn", "a b,c;d=e/f:g\xe9")]) == "gn:a-b-c-d-e-f-g--"
    assert build(lib, [("x", "A-z_0.9+")]) == "x:A-z_0.9+"


def test_never_past_120_chars_or_the_buffer(lib):
    s = build(lib, [("a", "x" * 100), ("b", "y" * 100)])
    assert s == "a:" + "x" * 100
    s = build(lib, [("a", "x" * 117)])
    assert len(s) == 119
    assert len(build(lib, [("a", "x" * 118)])) == 120
    assert build(lib, [("a", "x" * 119)]) == ""        # 121 chars
    assert build(lib, [("a", "x" * 50), ("b", "y" * 50)], size=200) == \
        "a:" + "x" * 50 + "/b:" + "y" * 50
    assert build(lib, [("pm", "INA238")], size=8) == ""   # needs 9 with the NUL


@pytest.mark.parametrize("resp,want", [
    ("%SHORTSWVER: nrf9151_2.0.4\r\nOK\r\n", "2.0.4"),
    ("%SHORTSWVER: nrf91x1_2.0.4\r\nOK\r\n", "2.0.4"),
    ("%SHORTSWVER: 2.0.4\r\nOK\r\n", "2.0.4"),
    ("%SHORTSWVER: mfw-nrf91x1\r\nOK\r\n", "mfw-nrf91x1"),
    ("%SHORTSWVER: nrf9151_2.0.4\n", "2.0.4"),
])
def test_modem_fw(lib, resp, want):
    out = C.create_string_buffer(24)
    assert lib.modem_fw(resp.encode(), out, 24) == len(want)
    assert out.value.decode() == want


def test_modem_fw_nothing_to_read(lib):
    out = C.create_string_buffer(24)
    assert lib.modem_fw(b"OK\r\n", out, 24) == 0
    assert lib.modem_fw(b"%SHORTSWVER: \r\nOK\r\n", out, 24) == 0
    out = C.create_string_buffer(4)
    assert lib.modem_fw(b"%SHORTSWVER: abcdefgh\r\n", out, 4) == 3
    assert out.value == b"abc"
