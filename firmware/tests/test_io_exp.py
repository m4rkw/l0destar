"""Host tests for v5.0p2's TCA6408A expander: src/io_exp_core.h (how the ports
are set up) and src/io_exp.c (the driver), against a model of the part.

The real io_exp.c is compiled with the host compiler.  Its register reads and
writes land in a model written from the TI data sheet: the four registers and
their power-on values, ports as inputs until configured, and INT low from the
moment an input differs from what was last read until the input port is read
(or the input goes back).  The bit-banged bus itself is not modelled.  The
tests say the driver does the right things to such a part, not that a board
works.

    uv run --python 3.12 --with pytest pytest -q firmware/tests/test_io_exp.py
"""
import ctypes as C
import errno
import os
import subprocess
import tempfile

import pytest

SRC = os.environ.get("GNSS_SRC", os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "src"))

CAN, K3V3, K12V, GNSS, BCKP = range(5)
SENSE = 64
INPUT, OUTPUT, POLARITY, CONFIG = range(4)
INT_PIN = 19
HW_FAULT_PRIORITY = 1

STUBS = {
    "zephyr/kernel.h": "#include <errno.h>\n#include <stdbool.h>\n#include <stdint.h>\n",
    "zephyr/device.h": "struct device;\n",
    "zephyr/drivers/gpio.h": r"""
#include <zephyr/device.h>
#define GPIO_INPUT 1
int gpio_pin_configure(const struct device *d, int pin, uint32_t flags);
int gpio_pin_get(const struct device *d, int pin);
""",
    "zephyr/logging/log.h": r"""
void h_log(int level);
#define LOG_MODULE_REGISTER(...)
#define LOG_WRN(...) h_log(2)
#define LOG_INF(...) h_log(3)
""",
    "app.h": "void alert_enqueue(const char *msg, int priority);\n",
}

HARNESS = r"""
#include <string.h>
#include <zephyr/kernel.h>
#include <zephyr/drivers/gpio.h>
#include "hw_common.h"
#include "io_exp.h"

const struct device *hw_gpio0;

static uint8_t reg[4], pins, seen;
static int present, nak, stuck_int, int_configured;
static int reads_input, writes, warns, infos, alerts, alert_prio;
static uint8_t log_reg[16], log_val[16];
/* input ports that were ever driven while configured as outputs high */
static uint8_t drove_high;

static uint8_t port(void)
{
    /* an output reads back what it drives, an input what the board gives */
    return (uint8_t)((pins & reg[3]) | (reg[1] & ~reg[3]));
}

void m_reset(void)
{
    reg[0] = 0; reg[1] = 0xff; reg[2] = 0; reg[3] = 0xff;
    pins = 0; seen = 0; present = 1; nak = 0; stuck_int = 0; int_configured = 0;
    reads_input = writes = warns = infos = alerts = 0; drove_high = 0;
}
void m_present(int p) { present = p; }
void m_nak(int n) { nak = n; }              /* the next n transfers fail */
void m_pins(int v) { pins = (uint8_t)v; }
void m_stuck_int(int s) { stuck_int = s; }
int m_reg(int r) { return reg[r]; }
int m_reads_input(void) { return reads_input; }
int m_writes(void) { return writes; }
int m_write_reg(int i) { return log_reg[i]; }
int m_warns(void) { return warns; }
int m_infos(void) { return infos; }
int m_alerts(void) { return alerts; }
int m_alert_priority(void) { return alert_prio; }
int m_int_configured(void) { return int_configured; }
int m_drove_high(void) { return drove_high; }
int m_int_low(void) { return stuck_int || ((port() ^ seen) & reg[3]) != 0; }

void h_log(int level) { if (level == 2) warns++; else infos++; }
void alert_enqueue(const char *msg, int priority) { (void)msg; alerts++; alert_prio = priority; }
void bb_init(const struct bb_i2c *b) { (void)b; }

static int answers(uint8_t addr)
{
    if (!present || addr != 0x20) return 0;
    if (nak > 0) { nak--; return 0; }
    return 1;
}

bool bb_read_regs(const struct bb_i2c *b, uint8_t addr, uint8_t r, uint8_t *buf, int n)
{
    (void)b;
    if (!answers(addr) || r > 3 || n != 1) return false;
    if (r == 0) { reads_input++; seen = port(); *buf = (uint8_t)(seen ^ reg[2]); }
    else *buf = reg[r];
    return true;
}

bool bb_write_reg(const struct bb_i2c *b, uint8_t addr, uint8_t r, uint8_t val)
{
    (void)b;
    if (!answers(addr) || r > 3) return false;
    if (writes < 16) { log_reg[writes] = r; log_val[writes] = val; }
    writes++;
    reg[r] = val;
    drove_high |= (uint8_t)(reg[1] & ~reg[3]);
    return true;
}

int gpio_pin_configure(const struct device *d, int pin, uint32_t flags)
{
    (void)d; (void)flags;
    if (pin == CONFIG_APP_PIN_EXP_INT) int_configured = 1;
    return 0;
}

int gpio_pin_get(const struct device *d, int pin)
{
    (void)d;
    return pin == CONFIG_APP_PIN_EXP_INT ? !m_int_low() : 0;
}

int t_init(int has_can, int has_k) { return io_exp_init(io_exp_setup_for(has_can, has_k)); }
int t_setup_config(int c, int k) { return io_exp_setup_for(c, k).config; }
int t_setup_output(int c, int k) { return io_exp_setup_for(c, k).output; }
int t_sense_is(int s) { return io_exp_sense_is(s); }
"""


def build(int_pin):
    d = tempfile.mkdtemp()
    for name, text in STUBS.items():
        path = os.path.join(d, name)
        os.makedirs(os.path.dirname(path), exist_ok=True)
        with open(path, "w") as f:
            f.write(text)
    c = os.path.join(d, "h.c")
    with open(c, "w") as f:
        f.write(HARNESS)
    so = os.path.join(d, "libh.so")
    # Compiled from a copy beside the stubs, so that its #include "app.h" finds
    # the stub and not src/app.h; the other headers come from src/.
    src_copy = os.path.join(d, "io_exp.c")
    with open(os.path.join(SRC, "io_exp.c")) as f, open(src_copy, "w") as g:
        g.write(f.read())
    subprocess.run(
        ["cc", "-std=gnu11", "-Wall", "-Werror", "-Wno-unused-function", "-shared", "-fPIC", "-o", so, c, src_copy,
         "-I", d, "-I", SRC,
         "-DCONFIG_APP_BOARD_HAS_IO_EXPANDER=1", "-DCONFIG_APP_HW_FAULT_PRIORITY=%d" % HW_FAULT_PRIORITY,
         "-DCONFIG_APP_PIN_EXP_INT=%d" % int_pin, "-DCONFIG_APP_PIN_TWI_SDA=16",
         "-DCONFIG_APP_PIN_TWI_SCL=17", "-DCONFIG_APP_LOG_LEVEL=3"],
        check=True)
    return C.CDLL(so)


@pytest.fixture
def chip():
    """A freshly loaded driver (its once-a-boot state with it) and a part at
    power-on."""
    lib = build(INT_PIN)
    lib.m_reset()
    return lib


# -- the port set-up --------------------------------------------------------------

@pytest.mark.parametrize("has_can, has_k, config, output", [
    (1, 1, 0b00011111, 0b00000000),
    (1, 0, 0b00011001, 0b00000100),
    (0, 1, 0b00011110, 0b00000000),
    (0, 0, 0b00011000, 0b00000100),
])
def test_setup_per_fitted_interfaces(chip, has_can, has_k, config, output):
    assert chip.t_setup_config(has_can, has_k) == config
    assert chip.t_setup_output(has_can, has_k) == output


def test_unconnected_ports_are_always_low_outputs(chip):
    for has_can in (0, 1):
        for has_k in (0, 1):
            assert chip.t_setup_config(has_can, has_k) & 0xE0 == 0
            assert chip.t_setup_output(has_can, has_k) & 0xE0 == 0


def test_sense_numbers_do_not_collide_with_pins(chip):
    assert not any(chip.t_sense_is(p) for p in range(-1, 32))
    assert all(chip.t_sense_is(SENSE + b) for b in range(8))
    assert not chip.t_sense_is(SENSE + 8)


# -- the driver -------------------------------------------------------------------

def test_init_sets_the_levels_before_the_directions(chip):
    assert chip.t_init(1, 1) == 0
    assert chip.io_exp_ok()
    assert chip.m_reg(CONFIG) == 0x1F and chip.m_reg(OUTPUT) == 0x00 and chip.m_reg(POLARITY) == 0
    order = [chip.m_write_reg(i) for i in range(chip.m_writes())]
    assert order.index(OUTPUT) < order.index(CONFIG)
    # P5-P7 never drove the all-ones the output register holds at power-on.
    assert chip.m_drove_high() == 0
    assert chip.m_int_configured()
    assert (chip.m_infos(), chip.m_warns(), chip.m_alerts()) == (1, 0, 0)
    assert not chip.m_int_low()


def test_an_unfitted_k_line_drives_its_12v_sense_high(chip):
    assert chip.t_init(1, 0) == 0
    assert chip.m_drove_high() == 1 << K12V


def test_readings(chip):
    chip.t_init(1, 1)
    chip.m_pins((1 << GNSS) | (1 << K12V))
    assert [chip.io_exp_get(SENSE + b) for b in range(5)] == [0, 0, 1, 1, 0]


def test_absent_is_reported_once_and_alerted_once(chip):
    chip.m_present(0)
    assert chip.t_init(1, 1) == -errno.EIO
    assert not chip.io_exp_ok()
    assert (chip.m_warns(), chip.m_alerts(), chip.m_alert_priority()) == (1, 1, HW_FAULT_PRIORITY)
    for _ in range(5):
        assert chip.io_exp_get(SENSE + GNSS) == -errno.ENODEV
        chip.io_exp_int_clear()
    assert (chip.m_warns(), chip.m_alerts()) == (1, 1)


def test_a_passing_nak_is_retried(chip):
    chip.m_nak(2)
    assert chip.t_init(1, 1) == 0
    chip.m_pins(1 << GNSS)
    chip.m_nak(2)
    assert chip.io_exp_get(SENSE + GNSS) == 1
    assert chip.m_alerts() == 0


def test_one_that_stops_answering_fails_reads_and_alerts_once(chip):
    chip.t_init(1, 1)
    chip.m_present(0)
    assert chip.io_exp_get(SENSE + GNSS) == -errno.EIO
    assert chip.io_exp_get(SENSE + CAN) == -errno.EIO
    assert chip.m_alerts() == 1
    # and is used again if it comes back
    chip.m_present(1)
    chip.m_pins(1 << CAN)
    assert chip.io_exp_get(SENSE + CAN) == 1


def test_get_refuses_what_is_not_a_port(chip):
    chip.t_init(1, 1)
    assert chip.io_exp_get(5) == -errno.EINVAL
    assert chip.io_exp_get(-1) == -errno.EINVAL


# -- EXP_INT ----------------------------------------------------------------------

def test_int_clear_reads_only_when_the_line_is_low(chip):
    chip.t_init(1, 1)
    before = chip.m_reads_input()
    chip.io_exp_int_clear()
    assert chip.m_reads_input() == before
    chip.m_pins(1 << BCKP)                  # a rail moved
    assert chip.m_int_low()
    chip.io_exp_int_clear()
    assert not chip.m_int_low()
    assert chip.m_reads_input() == before + 1
    assert chip.m_warns() == 0


def test_an_unused_port_does_not_raise_int(chip):
    chip.t_init(0, 0)
    chip.m_pins((1 << CAN) | (1 << K3V3) | 0xE0)
    assert not chip.m_int_low()


def test_a_line_stuck_low_is_warned_of_once(chip):
    chip.t_init(1, 1)
    chip.m_stuck_int(1)
    for _ in range(4):
        chip.io_exp_int_clear()
    assert chip.m_warns() == 1 and chip.m_alerts() == 0


def test_without_the_int_pin_every_call_reads():
    lib = build(-1)
    lib.m_reset()
    lib.t_init(1, 1)
    assert not lib.m_int_configured()
    before = lib.m_reads_input()
    lib.io_exp_int_clear()
    lib.io_exp_int_clear()
    assert lib.m_reads_input() == before + 2 and lib.m_warns() == 0
