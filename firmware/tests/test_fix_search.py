"""Host tests for src/fix_search.h: which parked reports search for a fix.

    uv run --python 3.12 --with pytest pytest -q firmware/tests/test_fix_search.py
"""
import ctypes as C
import os
import subprocess

import pytest

SRC = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "src")
NONE, NORMAL, BACKUP = 0, 1, 2

WRAPPER = """
#include "fix_search.h"
int look(int b, int c, int r, int o, int w, int f)
{
	struct fix_search_in in = { b, c, r, o, w, f };
	return fix_search_for(&in);
}
"""


@pytest.fixture(scope="module")
def look(tmp_path_factory):
    d = tmp_path_factory.mktemp("fix")
    (d / "w.c").write_text(WRAPPER)
    subprocess.run(["cc", "-std=c11", "-Wall", "-Wextra", "-Werror", "-shared", "-fPIC",
                    "-o", str(d / "w.so"), str(d / "w.c"), "-I", SRC], check=True)
    lib = C.CDLL(str(d / "w.so"))

    def fn(backup=0, cut=0, reg=1, own=1, wanted=0, first=0):
        return lib.look(backup, cut, reg, own, wanted, first)
    return fn


def test_backup_report_always_searches(look):
    for wanted in (0, 1):
        for first in (0, 1):
            assert look(backup=1, wanted=wanted, first=first) == BACKUP


def test_cut_report_does_not_wait(look):
    assert look(backup=1, cut=1) == NONE


def test_backup_without_network(look):
    assert look(backup=1, reg=0, own=1) == BACKUP
    assert look(backup=1, reg=0, own=0) == NONE


def test_car_supply_unchanged(look):
    assert look() == NONE
    assert look(wanted=1) == NORMAL
    assert look(first=1) == NORMAL
    assert look(reg=0, wanted=1, first=1) == NONE
