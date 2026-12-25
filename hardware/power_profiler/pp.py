#!/usr/bin/env python3
"""l0destar power profiler: MCP2221A USB-I2C bridge + two INA228 monitors.

Hardware (power_profiler.kicad_pcb):
  U2 @ 0x40  50 mOhm shunt (R2), VBUS = input.  Reads up to ~2 A, ~6 uA LSB.
  U1 @ 0x41  10 Ohm shunt (R1), VBUS = 12V_OUT.  Reads up to ~16 mA, 31 nA LSB.
             Above ~16 mA it saturates (D2 clamps R1); GP0 high bypasses R1.
  GP1/GP2/GP3 high switch CH1/CH2/CH3 on.  On the bench CH1 = tracker 12 V,
  CH2 = ignition signal.

The gate drive of each switched channel (R12+R13 etc., ~110 kOhm from 12V_OUT
to ground) sits after both shunts, so every channel that is on adds ~109 uA at
12 V to the readings.  `calibrate` (nothing plugged in) measures the zero
offsets and that per-channel load as mA per volt of 12V_OUT; `run` subtracts
both.  The calibration is kept in calibration.json beside this script.

Usage (uv run --python 3.12 --with EasyMCP2221 pp.py ...):
  pp.py calibrate                 with nothing connected to the outputs
  pp.py run 600 --ch1 1 --ch2 0 [--csv out.csv] [--hi] [--quiet]
  pp.py set --ch1 0               switch channels and exit
  pp.py status                    channel state and one reading
"""
import argparse
import json
import os
import statistics
import sys
import time

import EasyMCP2221

HI, LO = 0x40, 0x41
SHUNT = {HI: 0.05, LO: 10.0}
IMAX = {HI: 2.0, LO: 0.0163}                 # sets CURRENT_LSB for the accumulators
LSB = {a: IMAX[a] / 2**19 for a in SHUNT}
LO_LIMIT_MA = 15.0                           # above this the 10 Ohm channel is not trusted
CAL_FILE = os.path.join(os.path.dirname(os.path.abspath(__file__)), 'calibration.json')
CHANNELS = ('ch1', 'ch2', 'ch3')
GP = {'ch1': 'gp1', 'ch2': 'gp2', 'ch3': 'gp3'}


class Profiler:
    def __init__(self):
        self.m = EasyMCP2221.Device()

    # --- INA228 ---------------------------------------------------------
    def rd(self, ad, reg, n):
        self.m.I2C_write(ad, bytes([reg]), kind='nonstop')
        return int.from_bytes(self.m.I2C_read(ad, n, kind='restart'), 'big')

    def wr(self, ad, reg, v):
        self.m.I2C_write(ad, bytes([reg]) + v.to_bytes(2, 'big'))

    @staticmethod
    def s20(v):
        v >>= 4
        return v - (1 << 20) if v & 0x80000 else v

    def setup(self, avg=0):
        """Continuous shunt + bus at 1052 us, averaging 2**avg-ish code (0 = 1)."""
        for ad in SHUNT:
            self.wr(ad, 0x00, 0x8000)                          # reset
            time.sleep(0.01)
            self.wr(ad, 0x01, 0xB000 | 5 << 9 | 5 << 6 | avg)  # ADC_CONFIG
            self.wr(ad, 0x02, round(13107.2e6 * LSB[ad] * SHUNT[ad]))  # SHUNT_CAL
        self.reset_charge()

    def reset_charge(self):
        for ad in SHUNT:
            self.wr(ad, 0x00, 1 << 14)

    def charge_c(self, ad):
        q = self.rd(ad, 0x0A, 5)
        if q & (1 << 39):
            q -= 1 << 40
        return q * LSB[ad]

    def read(self):
        """Raw (vin V, vout V, I hi mA, I lo mA)."""
        vin = self.s20(self.rd(HI, 5, 3)) * 195.3125e-6
        vout = self.s20(self.rd(LO, 5, 3)) * 195.3125e-6
        ihi = self.s20(self.rd(HI, 4, 3)) * 312.5e-9 / SHUNT[HI] * 1e3
        ilo = self.s20(self.rd(LO, 4, 3)) * 312.5e-9 / SHUNT[LO] * 1e3
        return vin, vout, ihi, ilo

    # --- GPIO -----------------------------------------------------------
    def channels(self):
        st = self.m.GPIO_read()
        return {'hi': bool(st[0]), **{c: bool(st[i + 1]) for i, c in enumerate(CHANNELS)}}

    def set(self, hi=None, **ch):
        cur = self.channels()
        self.m.set_pin_function(gp0='GPIO_OUT', gp1='GPIO_OUT', gp2='GPIO_OUT', gp3='GPIO_OUT')
        want = {'gp0': cur['hi'] if hi is None else bool(hi)}
        for c in CHANNELS:
            v = ch.get(c)
            want[GP[c]] = cur[c] if v is None else bool(v)
        self.m.GPIO_write(**want)
        return self.channels()


def load_cal():
    try:
        with open(CAL_FILE) as f:
            return json.load(f)
    except FileNotFoundError:
        print('no calibration.json: readings uncorrected (run "calibrate")', file=sys.stderr)
        return {'off_hi_ma': 0.0, 'off_lo_ma': 0.0, 'off_hi_byp_ma': 0.0,
                'gate_ma_per_v': {c: 0.0 for c in CHANNELS}}


def gate_ma(cal, chans, vout):
    return sum(cal['gate_ma_per_v'][c] * vout for c in CHANNELS if chans[c])


def correct(cal, chans, vin, vout, ihi, ilo):
    """Tracker current in mA from both channels: the 10 Ohm one while it is in
    range (and not bypassed), else the 50 mOhm one."""
    g = gate_ma(cal, chans, vout)
    hi = ihi - (cal['off_hi_byp_ma'] if chans['hi'] else cal['off_hi_ma']) - g
    lo = None if chans['hi'] else ilo - cal['off_lo_ma'] - g
    best = lo if lo is not None and ilo < LO_LIMIT_MA else hi
    return hi, lo, best


def settle_mean(p, secs):
    """Mean raw reading over secs, after a short settle; uses the hardware
    charge counters for the currents (every conversion counted)."""
    time.sleep(0.5)
    p.reset_charge()
    t0 = time.time()
    vs = []
    while time.time() - t0 < secs:
        vs.append(p.read())
    el = time.time() - t0
    qh, ql = p.charge_c(HI), p.charge_c(LO)
    vout = statistics.mean(v[1] for v in vs)
    return {'vin': statistics.mean(v[0] for v in vs), 'vout': vout,
            'ihi': qh / el * 1e3, 'ilo': ql / el * 1e3,
            'ilo_sd': statistics.pstdev(v[3] for v in vs)}


def cmd_calibrate(p, a):
    print('nothing may be connected to CH1-CH3 outputs', flush=True)
    p.setup()
    before = p.channels()
    secs = a.secs
    p.set(hi=0, ch1=0, ch2=0, ch3=0)
    z = settle_mean(p, secs)
    print('all off:  vin %.3f V  hi %.4f mA  lo %.5f mA (sd %.4f)' % (z['vin'], z['ihi'], z['ilo'], z['ilo_sd']))
    p.set(hi=1)
    zb = settle_mean(p, secs)
    print('bypass:   hi %.4f mA' % zb['ihi'])
    p.set(hi=0)
    gates = {}
    for c in CHANNELS:
        p.set(**{x: (x == c) for x in CHANNELS})
        r = settle_mean(p, secs)
        k = (r['ilo'] - z['ilo']) / r['vout']
        gates[c] = k
        print('%s on:   vout %.3f V  lo %.5f mA  hi %.4f mA  -> gate %.5f mA (%.3f uA/V)'
              % (c, r['vout'], r['ilo'], r['ihi'], r['ilo'] - z['ilo'], k * 1e3))
    p.set(hi=before['hi'], **{c: before[c] for c in CHANNELS})
    cal = {'when': time.strftime('%Y-%m-%d %H:%M:%S'), 'vin': round(z['vin'], 3),
           'off_hi_ma': z['ihi'], 'off_lo_ma': z['ilo'], 'off_hi_byp_ma': zb['ihi'],
           'gate_ma_per_v': gates}
    with open(CAL_FILE, 'w') as f:
        json.dump(cal, f, indent=1)
    print('saved', CAL_FILE)


class Logger:
    """Gap-free logging from the INA228 charge counters.

    Each poll reads both CHARGE registers; the change since the last poll over
    the elapsed time is the exact mean current for that window (every ADC
    conversion counts, however slowly USB polls).  U2 converts the shunt only,
    at 50 us, so its latched over-limit flag catches short peaks: the limit
    ratchets up 5 % each time it is crossed, so the last limit crossed is the
    peak to within 5 % (a lower bound).  U1's flag at 15 mA marks windows where
    the 10 Ohm channel clipped; those windows use U2.

    CSV columns: t, dt, vout, i_hi, i_lo (raw window means, mA, uncorrected),
    lo_clip (1 = U1 clipped), i (corrected best estimate, mA), peak (ratchet, mA),
    phase."""
    SOVL_LSB_V = 5e-6

    def __init__(self, p, cal, csv=None):
        self.p, self.cal = p, cal
        self.f = open(csv, 'a') if csv else None
        if self.f and self.f.tell() == 0:
            self.f.write('t,dt,vout,i_hi,i_lo,lo_clip,i,peak,phase\n')
        p.wr(HI, 0x00, 0x8000)
        p.wr(LO, 0x00, 0x8000)
        time.sleep(0.01)
        p.wr(HI, 0x01, 0xA000 | 0 << 6)                  # continuous shunt only, 50 us
        p.wr(LO, 0x01, 0xB000 | 5 << 9 | 7 << 6)         # shunt 4120 us + bus 1052 us
        for ad in SHUNT:
            p.wr(ad, 0x02, round(13107.2e6 * LSB[ad] * SHUNT[ad]))
            p.wr(ad, 0x0B, 0x8000)                       # ALATCH
        p.wr(LO, 0x0C, round(LO_LIMIT_MA * 1e-3 * SHUNT[LO] / self.SOVL_LSB_V))
        self.t0 = time.time()
        self.reset_peak()
        p.reset_charge()
        self.last = (time.time(), 0.0, 0.0)
        self.vout = p.s20(p.rd(LO, 5, 3)) * 195.3125e-6

    def reset_peak(self, start_ma=5.0):
        self.thr = start_ma
        self.peak = 0.0
        self._set_thr()
        self.p.rd(HI, 0x0B, 2)

    def _set_thr(self):
        self.p.wr(HI, 0x0C, min(32767, round(self.thr * 1e-3 * SHUNT[HI] / self.SOVL_LSB_V)))

    def poll(self, chans, phase=''):
        p = self.p
        now = time.time()
        qh, ql = p.charge_c(HI), p.charge_c(LO)
        dh = p.rd(HI, 0x0B, 2)
        dl = p.rd(LO, 0x0B, 2)
        if dh & 0x40:                                    # SHNTOL: limit crossed
            self.peak = max(self.peak, self.thr)
            self.thr *= 1.05
            self._set_thr()
        t0, qh0, ql0 = self.last
        dt = now - t0
        self.last = (now, qh, ql)
        if dt <= 0:
            return None
        if int(now) != int(t0):
            self.vout = p.s20(p.rd(LO, 5, 3)) * 195.3125e-6
        ih = (qh - qh0) / dt * 1e3
        il = (ql - ql0) / dt * 1e3
        clip = bool(dl & 0x40) or chans['hi']
        g = gate_ma(self.cal, chans, self.vout)
        if clip or il > LO_LIMIT_MA:
            i = ih - (self.cal['off_hi_byp_ma'] if chans['hi'] else self.cal.get('off_hi_fast_ma', 0.0)) - g
        else:
            i = il - self.cal['off_lo_ma'] - g
        if self.f:
            self.f.write('%.3f,%.4f,%.4f,%.4f,%.5f,%d,%.5f,%.1f,%s\n'
                         % (now - self.t0, dt, self.vout, ih, il, clip, i, self.peak, phase))
        return now - self.t0, i, dt

    def run(self, secs, chans, phase='', every=0, label=None):
        """Log for secs; returns (mean mA, charge mC, peak mA) for the stretch."""
        self.reset_peak()
        t_end = time.time() + secs
        q = 0.0
        tot = 0.0
        lastp = 0
        while time.time() < t_end:
            r = self.poll(chans, phase)
            if r is None:
                continue
            t, i, dt = r
            q += i * dt
            tot += dt
            if every and t - lastp >= every:
                lastp = t
                print('%7.1fs  %-12s %.4f mA  peak>=%.0f mA' % (t, phase, i, self.peak), flush=True)
        if self.f:
            self.f.flush()
        return q / tot if tot else 0.0, q, self.peak


def cmd_run(p, a):
    cal = load_cal()
    p.setup()
    chans = p.set(hi=a.hi, ch1=a.ch1, ch2=a.ch2, ch3=a.ch3)
    print('channels', chans, flush=True)
    f = open(a.csv, 'w') if a.csv else None
    if f:
        f.write('t,vin,vout,i_hi_mA,i_lo_mA,i_mA\n')
    p.reset_charge()
    t0 = time.time()
    n, peak, lastp, lo_over = 0, 0.0, -1e9, 0
    samples = []
    while time.time() - t0 < a.secs:
        t = time.time() - t0
        vin, vout, ihi, ilo = p.read()
        hi, lo, best = correct(cal, chans, vin, vout, ihi, ilo)
        n += 1
        peak = max(peak, hi)
        if not chans['hi'] and ilo >= LO_LIMIT_MA:
            lo_over += 1
        samples.append(best)
        if f:
            f.write('%.3f,%.4f,%.4f,%.4f,%s,%.5f\n' % (t, vin, vout, hi, '' if lo is None else '%.5f' % lo, best))
        if not a.quiet and t - lastp >= a.every:
            lastp = t
            print('%7.1fs  vin %.3f V  vout %.3f V  I %.4f mA' % (t, vin, vout, best), flush=True)
    el = time.time() - t0
    # Mean from the 50 mOhm charge counter (exact, every conversion); the
    # 10 Ohm counter only when it never left its range.
    vout_now = p.read()[1]
    corr = (cal['off_hi_byp_ma'] if chans['hi'] else cal['off_hi_ma']) + gate_ma(cal, chans, vout_now)
    mean_hi = p.charge_c(HI) / el * 1e3 - corr
    print('\n%.1f s, %d samples (%.0f/s)' % (el, n, n / el))
    print('mean %.4f mA  charge %.2f mC  (50 mOhm counter)' % (mean_hi, mean_hi * el))
    if not chans['hi'] and lo_over == 0:
        mean_lo = p.charge_c(LO) / el * 1e3 - cal['off_lo_ma'] - gate_ma(cal, chans, vout_now)
        print('mean %.5f mA  (10 Ohm counter, stayed in range)' % mean_lo)
    s = sorted(samples)
    print('sampled: median %.4f  p10 %.4f  p90 %.4f  peak %.1f mA' % (s[len(s) // 2], s[len(s) // 10], s[9 * len(s) // 10], peak))
    if a.off:
        p.set(ch1=0, ch2=0, ch3=0)
        print('channels off')


def cmd_set(p, a):
    print(p.set(hi=a.hi, ch1=a.ch1, ch2=a.ch2, ch3=a.ch3))


def cmd_status(p, a):
    cal = load_cal()
    p.setup()
    chans = p.channels()
    r = settle_mean(p, 2)
    hi, lo, best = correct(cal, chans, r['vin'], r['vout'], r['ihi'], r['ilo'])
    print(chans)
    print('vin %.3f V  vout %.3f V  I %.4f mA' % (r['vin'], r['vout'], best))


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sp = ap.add_subparsers(dest='cmd', required=True)
    c = sp.add_parser('calibrate')
    c.add_argument('--secs', type=float, default=10, help='seconds per state')
    for name in ('run', 'set'):
        s = sp.add_parser(name)
        if name == 'run':
            s.add_argument('secs', type=float)
            s.add_argument('--csv')
            s.add_argument('--every', type=float, default=5, help='print interval, s')
            s.add_argument('--quiet', action='store_true')
            s.add_argument('--off', action='store_true', help='switch all channels off at the end')
        for ch in CHANNELS:
            s.add_argument('--' + ch, type=int, choices=(0, 1))
        s.add_argument('--hi', type=int, choices=(0, 1), help='1 = bypass the 10 Ohm shunt')
    sp.add_parser('status')
    a = ap.parse_args()
    p = Profiler()
    {'calibrate': cmd_calibrate, 'run': cmd_run, 'set': cmd_set, 'status': cmd_status}[a.cmd](p, a)


if __name__ == '__main__':
    main()
