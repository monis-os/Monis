#!/usr/bin/env python3
"""WP-252: supervise a laptop-shaped QEMU profile and judge its serial log.

usage:
  smp_profile.py test    --name N --cpus C --log L --timeout S [--expect TEXT] [--summary F] -- qemu args...
  smp_profile.py soak    --name N --cpus C --log L --minutes M [--summary F]                  -- qemu args...
  smp_profile.py desktop --name N --cpus C --outdir D [--summary F]                           -- qemu args...
  smp_profile.py summary --summary F

test    boots the self-test image, waits for the SELFTEST verdict, then checks the serial log:
        "SMP: N of M CPUs online" with N == M == --cpus, no BKL WATCHDOG, no panic, no unexpected Page fault.
soak    boots the soak image (smpstress soak), lets it run --minutes, fails on a panic, a BKL watchdog line, a stress
        failure, an unexpected fault, or 60 s without a "SOAK" progress line; prints iterations and the BKL stats.
desktop boots the real desktop through the QEMU monitor (screenshot), waits for the end of the boot sequence.
The qemu command line (after --) must send the serial port to the log file named by --log (desktop: <outdir>/serial.log).
"""
import argparse
import os
import re
import socket
import subprocess
import sys
import time

ANSI = re.compile(r'\x1b\[[0-9;?]*[A-Za-z]')
FAULT = re.compile(r'^(\S+?)\[(\d+)\]: (Page fault|General protection fault|Divide error|Invalid opcode)')
# user-mode faults the tests cause on purpose: the selftest's NULL write / divide by zero children, and the TLB
# revocation check in smpstress mmap (a thread touches a page another thread revoked and must take SIGSEGV)
EXPECTED_FAULT_TASKS = ('selftest', 'smpstress')
STALL_SOAK = 60
STALL_TEST = 150


def clean(path):
    try:
        with open(path, 'rb') as f:
            return ANSI.sub('', f.read().decode('utf-8', 'replace')).replace('\r', '')
    except OSError:
        return ''


def judge(text, cpus, expect=None, allow_faults=EXPECTED_FAULT_TASKS):
    """Return a list of problems found in the log text."""
    bad = []
    m = re.search(r'SMP: (\d+) of (\d+) CPUs online', text)
    if not m:
        bad.append('no "SMP: N of M CPUs online" line')
    elif int(m.group(1)) != cpus or int(m.group(2)) != cpus:
        bad.append('SMP line says %s of %s CPUs, expected %d' % (m.group(1), m.group(2), cpus))
    if expect and expect not in text:
        bad.append('expected text %r not in the log' % expect)
    for ln in text.split('\n'):
        if 'BKL WATCHDOG' in ln:
            bad.append('BKL watchdog: ' + ln.strip()[:120])
        elif re.search(r'panic', ln, re.I):
            bad.append('panic: ' + ln.strip()[:120])
        else:
            f = FAULT.match(ln.strip())
            if f and f.group(1) not in allow_faults:
                bad.append('unexpected fault: ' + ln.strip()[:120])
    return bad


def record(path, row):
    if not path:
        return
    os.makedirs(os.path.dirname(path) or '.', exist_ok=True)
    with open(path, 'a') as f:
        f.write('\t'.join(str(x) for x in row) + '\n')


def start_qemu(argv):
    return subprocess.Popen(argv)


def stop(p):
    if p.poll() is None:
        p.terminate()
        try:
            p.wait(10)
        except subprocess.TimeoutExpired:
            p.kill()
            p.wait()


def fmt_time(s):
    return '%dm%02ds' % (s // 60, s % 60)


def cmd_test(a, qemu):
    try:
        os.remove(a.log)
    except OSError:
        pass
    t0 = time.time()
    p = start_qemu(qemu)
    verdict = None
    last_size, last_change = 0, time.time()
    why = None
    while True:
        time.sleep(1)
        text = clean(a.log)
        if 'SELFTEST: ALL PASSED' in text:
            verdict = 'PASS'
        elif re.search(r'SELFTEST: \d+ FAILED', text):
            verdict = 'FAIL'
        if verdict and 'powering off' in text.split('SELFTEST:')[-1]:
            break
        if verdict and time.time() - last_change > 20:
            break
        try:
            size = os.path.getsize(a.log)
        except OSError:
            size = 0
        if size != last_size:
            last_size, last_change = size, time.time()
        if re.search(r'panic|BKL WATCHDOG', text, re.I):
            why = 'panic or BKL watchdog in the log'
            break
        if p.poll() is not None:
            why = None if verdict else 'QEMU exited before the verdict'
            break
        if time.time() - t0 > a.timeout:
            why = 'timeout after %d s' % a.timeout
            break
        if time.time() - last_change > STALL_TEST:
            why = 'no serial output for %d s (hang)' % STALL_TEST
            break
    stop(p)
    secs = int(time.time() - t0)
    text = clean(a.log)
    problems = judge(text, a.cpus, a.expect)
    if why:
        problems.insert(0, why)
    if verdict is None:
        problems.append('no SELFTEST verdict line')
    elif verdict == 'FAIL':
        problems.append('selftest reported failures: ' + '; '.join(l.strip() for l in text.split('\n') if 'FAIL' in l and 'SELFTEST' not in l)[:300])
    m = re.search(r'SMP: (\d+) of (\d+) CPUs online', text)
    online = m.group(1) if m else '?'
    ok = not problems
    print('%s: %s  CPUs online %s, %s' % (a.name, 'PASS' if ok else 'FAIL', online, fmt_time(secs)))
    for pr in problems:
        print('  - ' + pr)
    for l in text.split('\n'):
        if l.startswith('SMPSTRESS') or l.startswith('SELFTEST'):
            print('  ' + l.strip())
    record(a.summary, (a.name, online, 'PASS' if ok else 'FAIL', fmt_time(secs)))
    return 0 if ok else 1


def cmd_soak(a, qemu):
    try:
        os.remove(a.log)
    except OSError:
        pass
    t0 = time.time()
    p = start_qemu(qemu)
    started = None            # time of the first SOAK line
    last_progress = time.time()
    last_soak = ''
    why = None
    while True:
        time.sleep(2)
        text = clean(a.log)
        soak_lines = [l for l in text.split('\n') if l.startswith('SOAK ')]
        cur = soak_lines[-1] if soak_lines else ''
        if cur != last_soak:
            last_soak, last_progress = cur, time.time()
            if started is None:
                started = time.time()
        problems = judge(text, a.cpus)
        if any(l.startswith('SOAK FAIL') or l.startswith('SMPSTRESS') and 'FAIL' in l for l in text.split('\n')):
            problems.append('stress failure: ' + next(l for l in text.split('\n') if 'FAIL' in l and (l.startswith('SOAK') or l.startswith('SMPSTRESS'))))
        if problems:
            why = problems[0]
            break
        if p.poll() is not None:
            why = 'QEMU or the soak ended early'
            break
        if started is None and time.time() - t0 > 600:
            why = 'soak never started (600 s)'
            break
        if started is not None and time.time() - last_progress > STALL_SOAK:
            why = 'hang: no progress line for %d s (last: %s)' % (STALL_SOAK, last_soak)
            break
        if started is not None and time.time() - started > a.minutes * 60:
            break
    text = clean(a.log)
    stop(p)
    secs = int(time.time() - t0)
    iters = 0
    counts = {}
    for m in re.finditer(r'^SOAK iter (\d+) ok (\w+) ', text, re.M):
        iters = max(iters, int(m.group(1)))
        counts[m.group(2)] = counts.get(m.group(2), 0) + 1
    problems = judge(text, a.cpus)
    if why and why not in problems:
        problems.insert(0, why)
    stress_faults = len([1 for l in text.split('\n') if FAULT.match(l.strip())])
    ok = not problems and iters > 0
    if iters == 0 and not problems:
        problems.append('no iteration completed')
    print('%s: %s  %d iterations in %s (%s), faults seen (expected, TLB revocation): %d' % (
        a.name, 'PASS' if ok else 'FAIL', iters, fmt_time(secs),
        ', '.join('%s %d' % kv for kv in sorted(counts.items())), stress_faults))
    for pr in problems:
        print('  - ' + pr)
    bkl = [l[len('SOAK bkl| '):] for l in text.split('\n') if l.startswith('SOAK bkl| ')]
    if bkl:
        print('  BKL stats (last snapshot):')
        for l in bkl[-4:]:
            print('    ' + l.strip())
    record(a.summary, (a.name, a.cpus, 'PASS' if ok else 'FAIL', '%s, %d iters' % (fmt_time(secs), iters)))
    return 0 if ok else 1


class Monitor:
    def __init__(self, port):
        self.sock = None
        for _ in range(100):
            try:
                self.sock = socket.create_connection(('127.0.0.1', port))
                break
            except OSError:
                time.sleep(0.2)
        if self.sock:
            self.sock.settimeout(0.3)

    def cmd(self, c):
        self.sock.sendall((c + '\n').encode())
        time.sleep(0.3)
        try:
            while self.sock.recv(65536):
                pass
        except OSError:
            pass


def cmd_desktop(a, qemu):
    os.makedirs(a.outdir, exist_ok=True)
    log = os.path.join(a.outdir, 'serial.log')
    try:
        os.remove(log)
    except OSError:
        pass
    port = 46000 + os.getpid() % 3000
    t0 = time.time()
    p = start_qemu(qemu + ['-display', 'none', '-serial', 'file:' + log, '-monitor', 'tcp:127.0.0.1:%d,server,nowait' % port])
    mon = Monitor(port)
    why = None
    ready = False
    if not mon.sock:
        why = 'cannot reach the QEMU monitor'
    else:
        seq_n, seq_t = 0, time.time()
        while time.time() - t0 < a.timeout:
            time.sleep(2)
            text = clean(log)
            if re.search(r'panic|BKL WATCHDOG', text, re.I):
                why = 'panic or BKL watchdog during boot'
                break
            if p.poll() is not None:
                why = 'QEMU exited'
                break
            # the boot sequence (animation + chime) is over when BOOTSEQ lines stop coming after the chime line
            n = len(re.findall(r'BOOTSEQ e=\d+', text))
            if n != seq_n:
                seq_n, seq_t = n, time.time()
            elif n and 'boot chime:' in text and time.time() - seq_t > 8:
                ready = True
                break
        if not why and not ready:
            why = 'boot sequence did not finish in %d s' % a.timeout
    shot = os.path.join(a.outdir, 'desktop.ppm')
    if mon.sock and not why:
        time.sleep(a.settle)
        mon.cmd('screendump ' + shot)
        time.sleep(1)
    text = clean(log)
    stop(p)
    secs = int(time.time() - t0)
    problems = judge(text, a.cpus)
    if why:
        problems.insert(0, why)
    for need, label in (('chime', 'boot chime line'), ('vdso', 'vDSO line')):
        if not re.search(need, text, re.I):
            problems.append('no %s in the serial log' % label)
    if not (os.path.exists(shot) and os.path.getsize(shot) > 10000):
        problems.append('no screenshot')
    else:
        d = open(shot, 'rb').read()
        head = d.split(b'\n', 3)
        w, h = (int(x) for x in head[1].split())
        pix = head[3]
        nonblack = sum(1 for i in range(0, len(pix), 997) if pix[i])
        print('  screenshot %dx%d, %d%% sampled bytes non-black -> %s' % (w, h, nonblack * 100 * 997 // max(1, len(pix)), shot))
        if nonblack * 997 * 20 < len(pix):
            problems.append('screenshot is (nearly) black')
        if (w, h) != (a.width, a.height):
            problems.append('framebuffer is %dx%d, expected %dx%d' % (w, h, a.width, a.height))
    m = re.search(r'SMP: (\d+) of (\d+) CPUs online', text)
    online = m.group(1) if m else '?'
    for l in text.split('\n'):
        if re.search(r'SMP:|Display:|chime|vdso|Starting the desktop', l, re.I):
            print('  ' + l.strip()[:140])
    ok = not problems
    print('%s: %s  CPUs online %s, %s' % (a.name, 'PASS' if ok else 'FAIL', online, fmt_time(secs)))
    for pr in problems:
        print('  - ' + pr)
    record(a.summary, (a.name, online, 'PASS' if ok else 'FAIL', fmt_time(secs)))
    return 0 if ok else 1



def cmd_ffloop(a, qemu):
    """Boot the desktop, launch Firefox a.runs times (exec to window), log each time-to-window."""
    os.makedirs(a.outdir, exist_ok=True)
    log = os.path.join(a.outdir, 'serial.log')
    try:
        os.remove(log)
    except OSError:
        pass
    port = 46000 + os.getpid() % 3000
    t0 = time.time()
    p = start_qemu(qemu + ['-display', 'none', '-serial', 'file:' + log, '-monitor', 'tcp:127.0.0.1:%d,server,nowait' % port])
    mon = Monitor(port)
    times = []
    why = None

    def key(k):
        mon.cmd('sendkey ' + k)

    def typ(s):
        for ch in s:
            key(ch)

    def text():
        return clean(log)

    def bad():
        t = text()
        if 'HANGDUMP begin' in t:
            return 'Firefox hang: the kernel watchdog dumped state (see HANGDUMP lines in %s)' % log
        pr = [x for x in judge(t, a.cpus) if 'SMP' not in x]
        return pr[0] if pr else None

    if not mon.sock:
        why = 'cannot reach the QEMU monitor'
    else:
        seq_n, seq_t = 0, time.time()
        while not why and time.time() - t0 < 900:
            time.sleep(2)
            why = bad() or ('QEMU exited' if p.poll() is not None else None)
            n = len(re.findall(r'BOOTSEQ e=\d+', text()))
            if n != seq_n:
                seq_n, seq_t = n, time.time()
            elif n and 'boot chime:' in text() and time.time() - seq_t > 8:
                break
        else:
            if not why:
                why = 'desktop did not come up'
        if not why:
            time.sleep(20)
            key('ret')
            time.sleep(5)
        for run in range(1, a.runs + 1):
            if why:
                break
            before = len(re.findall(r'FFLAUNCH: window after', text()))
            key('meta_l')
            time.sleep(2)
            typ('firefox')
            time.sleep(1)
            key('ret')
            tl = time.time()
            while time.time() - tl < a.ffmax:
                time.sleep(3)
                why = bad() or ('QEMU exited' if p.poll() is not None else None)
                if why:
                    break
                ms = re.findall(r'FFLAUNCH: window after (\d+) ms', text())
                if len(ms) > before:
                    times.append(int(ms[-1]) / 1000.0)
                    print('  run %d: window after %.1f s%s' % (run, times[-1], '  SLOW' if times[-1] > 120 else ''))
                    break
            else:
                why = 'run %d: no window after %d s' % (run, a.ffmax)
            if why:
                break
            time.sleep(6)
            key('ctrl-q')
            time.sleep(25)
    if why and mon.sock:
        try:
            mon.cmd('screendump ' + os.path.join(a.outdir, 'last.ppm'))
            time.sleep(1)
        except OSError:
            pass
    secs = int(time.time() - t0)
    t = text()
    stop(p)
    rec = len(re.findall(r'recovery \d+ \(controller reset', t))
    tmo = len(re.findall(r'timed out after', t))
    slow = [x for x in times if x > 120]
    print('%s: %s  %d of %d windows, times %s, over 120 s: %d, usb timeouts %d, recoveries %d, %s' % (
        a.name, 'PASS' if not why and not slow and len(times) == a.runs else 'FAIL', len(times), a.runs,
        ' '.join('%.0f' % x for x in times), len(slow), tmo, rec, fmt_time(secs)))
    if why:
        print('  - ' + why)
    if 'HANGDUMP begin' in t:
        i = t.index('HANGDUMP begin')
        print('\n'.join('  ' + l for l in t[i:i + 9000].split('\n')[:80]))
    record(a.summary, (a.name, '4', 'PASS' if not why and not slow and len(times) == a.runs else 'FAIL', fmt_time(secs)))
    return 0 if not why and not slow and len(times) == a.runs else 1


def cmd_summary(a):
    rows = []
    try:
        rows = [l.rstrip('\n').split('\t') for l in open(a.summary)]
    except OSError:
        pass
    print()
    print('%-18s %-12s %-8s %s' % ('profile', 'CPUs online', 'verdict', 'time'))
    print('-' * 52)
    for r in rows:
        r += [''] * (4 - len(r))
        print('%-18s %-12s %-8s %s' % tuple(r[:4]))
    print()
    return 0 if rows and all(r[2] == 'PASS' for r in rows) else 1


def main():
    argv = sys.argv[1:]
    qemu = []
    if '--' in argv:
        i = argv.index('--')
        argv, qemu = argv[:i], argv[i + 1:]
    ap = argparse.ArgumentParser()
    ap.add_argument('mode', choices=['test', 'soak', 'desktop', 'ffloop', 'summary'])
    ap.add_argument('--name', default='profile')
    ap.add_argument('--cpus', type=int, default=1)
    ap.add_argument('--log')
    ap.add_argument('--outdir')
    ap.add_argument('--timeout', type=int, default=900)
    ap.add_argument('--minutes', type=int, default=30)
    ap.add_argument('--expect')
    ap.add_argument('--summary')
    ap.add_argument('--settle', type=int, default=15)
    ap.add_argument('--runs', type=int, default=10)
    ap.add_argument('--ffmax', type=int, default=330)
    ap.add_argument('--width', type=int, default=0)
    ap.add_argument('--height', type=int, default=0)
    a = ap.parse_args(argv)
    if a.mode == 'summary':
        return cmd_summary(a)
    return {'test': cmd_test, 'soak': cmd_soak, 'desktop': cmd_desktop, 'ffloop': cmd_ffloop}[a.mode](a, qemu)


if __name__ == '__main__':
    sys.exit(main())
