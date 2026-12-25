#!/usr/bin/env python3
"""Runs the decisions of flush-writes against a simulated disk for a day at a time. No root, no disk, takes a second: tests/quiet_disk.py

The disk stops after IDLE minutes without a request, as hd-idle does it. A write of a program waits in RAM until flush-writes writes it,
unless the program forces it. Every write is followed by a second, smaller one a minute later, as ext4 does it.
"""
import importlib.machinery, importlib.util, pathlib, sys
F = str(pathlib.Path(__file__).resolve().parent.parent / 'debian/overlay/usr/local/bin/flush-writes'); sys.dont_write_bytecode = True
L = importlib.machinery.SourceFileLoader('flush_writes', F); fw = importlib.util.module_from_spec(importlib.util.spec_from_loader('flush_writes', L)); L.exec_module(fw)
DAY, WAIT = 86400, 6 * 3600

def day(idle=10, small=None, share=None, forced=None, read=None, size=4096, offset=17):
    """small, share, forced, read: seconds at which a program does that. -> (starts of the disk, share of the day asleep, longest wait of a small write, of a file from the share)"""
    p = fw.Policy(0, WAIT); asleep = False; last = 0; starts = 0; slept = 0; r = w = False; tail = None; wait = {'small': [], 'share': []}; longest = {'small': 0, 'share': 0}; important = False
    def request(t):
        nonlocal asleep, last, starts
        if asleep: asleep = False; starts += 1
        last = t
    for t in range(DAY):
        if small and small(t): wait['small'].append(t)
        if share and share(t): wait['share'].append(t); important = True
        if forced and forced(t): request(t); w = True
        if read and read(t): request(t); r = True
        if tail == t: request(t); w = True; tail = None
        if t % 60 == offset:
            why = p.tick(t, asleep, r, w, important, (len(wait['small']) + len(wait['share'])) * size); r = w = important = False
            if why:
                for k, x in wait.items():
                    if x: longest[k] = max(longest[k], t - x[0]); x.clear()
                request(t); tail = t + 55; p.done(t)
        if not asleep and t - last >= idle * 60: asleep = True
        slept += asleep
    return starts, slept / DAY, longest['small'], longest['share']

every = lambda n, at=0: lambda t: t % n == at
bad = 0
def check(name, got, ok):
    global bad; bad += not ok; print('OK  ' if ok else 'BAD ', f'{name}: {got[0]} starts, asleep {got[1]:.0%}, waits: program {got[2] / 60:.0f} min, share {got[3] / 60:.0f} min')
for idle in (5, 10, 20, 60):
    x = day(idle); check(f'nothing happens, {idle} min', x, x[0] == 0 and x[1] > .9)
    for n in (1, 7, 30, 60, 240, 599, 1800): x = day(idle, small=every(n), size=200); check(f'a program writes every {n} s, {idle} min', x, x[0] <= 6 and x[1] > .75 and x[2] <= WAIT + 60)
x = day(10, small=every(30), share=every(3600, 1800)); check('files on the share every hour, and a noisy program', x, x[0] <= 24 and x[3] <= 660 and x[1] > .5)
x = day(20, share=every(300)); check('files on the share all the time', x, x[3] <= 660)
x = day(10, read=every(120), small=every(30)); check('a film from the disk', x, x[0] == 0 and x[1] < .01 and x[2] <= 240)
x = day(10, forced=every(300), small=every(30)); check('a program forces a write every 5 minutes: spins, does not start and stop', x, x[0] == 0)
x = day(10, forced=every(3 * 3600, 5000), small=every(30)); check('a program forces a write every 3 hours', x, x[0] <= 12 and x[1] > .7)
x = day(10, small=every(1), size=8192); check('a program writes 8 kB every second', x, x[2] <= 700)
print('all good' if not bad else f'{bad} bad'); sys.exit(bool(bad))
