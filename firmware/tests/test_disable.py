"""Disable unit (disable_core.h): the du=1 token and the bounded confirmation."""
import shutil
import subprocess
from pathlib import Path

import pytest

SRC = Path(__file__).resolve().parents[1] / 'src'

PROG = r"""
#include <stdio.h>
#include <stdlib.h>
#include "disable_core.h"

static int calls, answer_on;

static bool exchange(const char *line)
{
    printf("%s;", line);
    return ++calls == answer_on;
}

int main(int argc, char **argv)
{
    if (argc == 3) {
        answer_on = atoi(argv[2]);
        bool ok = disable_confirm(exchange);
        printf("%d", ok);
    } else {
        bool found = disable_take_du(argv[1]);
        printf("%d|%s", found, argv[1]);
    }
    return 0;
}
"""


@pytest.fixture(scope='module')
def run(tmp_path_factory):
    cc = shutil.which('cc') or shutil.which('gcc')
    if not cc:
        pytest.skip('no host C compiler')
    d = tmp_path_factory.mktemp('disable')
    (d / 't.c').write_text(PROG)
    subprocess.run([cc, '-Wall', '-Werror', '-I', str(SRC), str(d / 't.c'),
                    '-o', str(d / 't')], check=True)
    return lambda *a: subprocess.run([str(d / 't'), *a], check=True,
                                     capture_output=True, text=True).stdout


@pytest.mark.parametrize('cmd, found, rest', [
    ('du=1', 1, ''),
    ('du=1,backup=0', 1, 'backup=0'),
    ('int=60,du=1', 1, 'int=60'),
    ('a,du=1,b', 1, 'a,b'),
    ('du=0', 0, ''),
    ('du=10', 0, ''),
    ('du=', 0, ''),
    ('xdu=1', 0, 'xdu=1'),
    ('fota=1.2.3,gb=1', 0, 'fota=1.2.3,gb=1'),
])
def test_token(run, cmd, found, rest):
    assert run(cmd) == '%d|%s' % (found, rest)


@pytest.mark.parametrize('answer_on, sent, ok', [
    (1, 1, 1), (3, 3, 1), (0, 4, 0), (9, 4, 0)])
def test_confirmation_is_bounded(run, answer_on, sent, ok):
    assert run('confirm', str(answer_on)) == 'F,off;' * sent + str(ok)
