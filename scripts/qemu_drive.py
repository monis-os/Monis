#!/usr/bin/env python3
"""Drive a headless QEMU running Monis: type text, press keys, move the mouse,
take screenshots.

usage: scripts/qemu_drive.py <iso> <outdir> <script-file>

Script lines (one action per line, '#' starts a comment):
    wait <seconds>        sleep
    type <text>           type text (no Enter)
    line <text>           type text and press Enter
    key <qemu-key>        press one key, e.g. up, ret, ctrl-c, shift-pgup, alt-tab
    mouse <dx> <dy>       move the mouse relatively (QEMU splits big moves)
    click                 left click
    down / up             press / release the left button (for dragging)
    rclick                right click
    keyhold <key> <ms>    hold a key combination down for <ms> without waiting (e.g. alt-tab 4000)
    shot <name>           save <outdir>/<name>.png
Serial output goes to <outdir>/serial.log.
"""
import os
import shlex
import socket
import struct
import subprocess
import sys
import time
import zlib

SHIFTED = {
    '!': '1', '@': '2', '#': '3', '$': '4', '%': '5', '^': '6', '&': '7',
    '*': '8', '(': '9', ')': '0', '_': 'minus', '+': 'equal', '|': 'backslash',
    '>': 'dot', '<': 'comma', '?': 'slash', ':': 'semicolon', '"': 'apostrophe',
    '~': 'grave_accent', '{': 'bracket_left', '}': 'bracket_right',
}
PLAIN = {
    ' ': 'spc', '-': 'minus', '=': 'equal', '/': 'slash', '.': 'dot', ',': 'comma',
    ';': 'semicolon', "'": 'apostrophe', '[': 'bracket_left', ']': 'bracket_right',
    '\\': 'backslash', '`': 'grave_accent', '\t': 'tab', '\n': 'ret',
}


def key_for(ch):
    if ch.isalpha():
        return ('shift-' + ch.lower()) if ch.isupper() else ch
    if ch.isdigit():
        return ch
    if ch in PLAIN:
        return PLAIN[ch]
    if ch in SHIFTED:
        return 'shift-' + SHIFTED[ch]
    raise ValueError(f'no key for {ch!r}')


SC_NAMES = {0x29: 'grave_accent', 0x0c: 'minus', 0x0d: 'equal', 0x1a: 'bracket_left', 0x1b: 'bracket_right',
            0x27: 'semicolon', 0x28: 'apostrophe', 0x2b: 'backslash', 0x33: 'comma', 0x34: 'dot', 0x35: 'slash',
            0x39: 'spc', 0x56: 'less', 0x1c: 'ret', 0x0f: 'tab'}
for _i, _c in enumerate('1234567890'):
    SC_NAMES[0x02 + _i] = _c
for _row, _base in (('qwertyuiop', 0x10), ('asdfghjkl', 0x1e), ('zxcvbnm', 0x2c)):
    for _i, _c in enumerate(_row):
        SC_NAMES[_base + _i] = _c
_LAYOUT_CACHE = {}


def layout_key(lay, ch):
    """qemu key name that types `ch` when the guest keyboard layout is `lay` (us, trq, trf); the
    layout tables come from user/bin/selftest_kbd_ref.inc (generated from xkeyboard-config)."""
    import re
    if not _LAYOUT_CACHE:
        src = open(os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', 'user', 'bin', 'selftest_kbd_ref.inc')).read()
        for m in re.finditer(r'\{ (\d), 0x([0-9A-F]{2}), \{ 0x([0-9A-F]+), 0x([0-9A-F]+), 0x([0-9A-F]+), 0x([0-9A-F]+) \}', src):
            L = ['us', 'trq', 'trf'][int(m.group(1))]
            sc = int(m.group(2), 16)
            for lvl in range(4):
                cp = int(m.group(3 + lvl), 16)
                if cp and sc in SC_NAMES:
                    _LAYOUT_CACHE.setdefault((L, chr(cp)), (sc, lvl))
    if ch == chr(10):
        return 'ret'
    sc, lvl = _LAYOUT_CACHE[(lay, ch)]
    k = SC_NAMES[sc]
    return ('alt_r-' if lvl & 2 else '') + ('shift-' if lvl & 1 else '') + k


def ppm_to_png(ppm_path, png_path):
    data = open(ppm_path, 'rb').read()
    parts = data.split(b'\n', 3)
    if parts[0] != b'P6':
        raise ValueError('not a P6 ppm')
    w, h = map(int, parts[1].split())
    pixels = parts[3]
    raw = b''.join(b'\x00' + pixels[y * w * 3:(y + 1) * w * 3] for y in range(h))

    def chunk(tag, body):
        return struct.pack('>I', len(body)) + tag + body + struct.pack('>I', zlib.crc32(tag + body) & 0xffffffff)

    png = b'\x89PNG\r\n\x1a\n' + chunk(b'IHDR', struct.pack('>IIBBBBB', w, h, 8, 2, 0, 0, 0))
    png += chunk(b'IDAT', zlib.compress(raw, 6)) + chunk(b'IEND', b'')
    open(png_path, 'wb').write(png)


def main():
    iso, outdir, script = sys.argv[1:4]
    outdir = os.path.abspath(outdir)   # screendump paths must be stable regardless of QEMU's own cwd
    os.makedirs(outdir, exist_ok=True)
    port = 45000 + os.getpid() % 5000
    if iso == '-':
        # WP-199: caller supplies the full -drive/-pflash/... args itself via
        # QEMU_EXTRA_ARGS (e.g. an EFI ESP image booted through OVMF); no
        # default media is added here.
        media = []
    elif iso.endswith('.img'):
        media = ['-device', 'usb-ehci,id=ehci', '-drive', f'if=none,id=stick,format=raw,file={iso}',
                 '-device', 'usb-storage,bus=ehci.0,drive=stick,bootindex=0']
    else:
        media = ['-cdrom', iso]
    extra = shlex.split(os.environ.get('QEMU_EXTRA_ARGS', ''))
    qemu = subprocess.Popen([
        'qemu-system-x86_64', '-m', os.environ.get('QEMU_MEM', '512M'), '-machine', 'pc', '-cpu', os.environ.get('QEMU_CPU', 'qemu64'), '-vga', 'std',
        *shlex.split(os.environ.get('QEMU_NETARGS', '-nic user,model=e1000')),   # WP-283: QEMU_NETARGS adds a netdev id for filter-dump
        '-audiodev', os.environ.get('QEMU_AUDIODEV', 'none,id=snd0'), '-device', 'intel-hda',
        '-device', 'hda-duplex,audiodev=snd0', *media, *extra,
        '-display', 'none', '-serial', f'file:{outdir}/serial.log',
        '-monitor', f'tcp:127.0.0.1:{port},server,nowait', '-no-reboot',
    ])
    sock = None
    for _ in range(50):
        try:
            sock = socket.create_connection(('127.0.0.1', port))
            break
        except OSError:
            time.sleep(0.1)
    if sock is None:
        qemu.kill()
        sys.exit('cannot connect to the QEMU monitor')
    sock.settimeout(0.2)

    def reconnect():
        nonlocal sock
        try:
            sock.close()
        except OSError:
            pass
        for _ in range(30):
            try:
                sock = socket.create_connection(('127.0.0.1', port))
                sock.settimeout(0.2)
                return True
            except OSError:
                time.sleep(0.1)
        return False

    def monitor(cmd):
        try:
            sock.sendall((cmd + '\n').encode())
        except OSError:
            if not reconnect():
                return
            try:
                sock.sendall((cmd + '\n').encode())
            except OSError:
                return
        time.sleep(0.04)
        try:
            while sock.recv(65536):
                pass
        except OSError:
            pass

    def press(k):
        monitor('sendkey ' + k)
        time.sleep(0.03)

    def mouse(dx, dy):
        while dx or dy:
            sx = max(-4, min(4, dx))
            sy = max(-4, min(4, dy))
            monitor(f'mouse_move {sx} {sy}')
            dx -= sx
            dy -= sy
            time.sleep(0.01)

    def home():
        for _ in range(12):
            monitor('mouse_move -127 -127')

    try:
      for raw in open(script):
        line = raw.rstrip('\n')
        if not line.strip() or line.lstrip().startswith('#'):
            continue
        op, _, arg = line.partition(' ')
        if op == 'wait':
            time.sleep(float(arg))
        elif op == 'waitlog':                # waitlog <text> [timeout_s]: wait until <text> shows in serial.log
            text, _, tmo = arg.rpartition(' ')
            if not tmo.isdigit():
                text, tmo = arg, '240'
            t_end = time.time() + int(tmo)
            while time.time() < t_end:
                try:
                    if text.encode() in open(os.path.join(outdir, 'serial.log'), 'rb').read():
                        break
                except OSError:
                    pass
                time.sleep(0.5)
        elif op == 'type':
            for ch in arg:
                press(key_for(ch))
        elif op == 'line':
            for ch in arg:
                press(key_for(ch))
            press('ret')
        elif op in ('ltype', 'lline'):       # ltype <us|trq|trf> <text>: type Unicode text with that layout
            lay, _, txt = arg.partition(' ')   # active in the guest (WP-290); txt may use \n for Enter
            for ch in txt.replace(chr(92) + 'n', chr(10)):
                press(layout_key(lay, ch))
            if op == 'lline':
                press('ret')
        elif op == 'key':
            press(arg)
        elif op == 'mouse':
            dx, dy = map(int, arg.split())
            mouse(dx, dy)
        elif op == 'scroll':                 # scroll <n>: wheel clicks (positive = down)
            monitor(f'mouse_move 0 0 {int(arg)}')
            time.sleep(0.3)
        elif op == 'home':
            home()
        elif op == 'click':
            monitor('mouse_button 1')
            time.sleep(0.08)
            monitor('mouse_button 0')
            time.sleep(0.08)
        elif op == 'rclick':
            monitor('mouse_button 2')
            time.sleep(0.08)
            monitor('mouse_button 0')
            time.sleep(0.08)
        elif op == 'keyhold':                # keyhold <qemu-key> <ms>: keys stay down for ms, no waiting
            k, _, ms = arg.rpartition(' ')
            monitor('sendkey %s %s' % (k, ms))
        elif op == 'mon':                    # mon <monitor command>: run it, append the reply to <outdir>/mon.txt
            sock.sendall((arg + '\n').encode())
            time.sleep(0.5)
            out = b''
            try:
                while True:
                    d = sock.recv(65536)
                    if not d:
                        break
                    out += d
            except OSError:
                pass
            open(os.path.join(outdir, 'mon.txt'), 'ab').write(('--- ' + arg + '\n').encode() + out)
        elif op == 'down':
            monitor('mouse_button 1')
            time.sleep(0.08)
        elif op == 'up':
            monitor('mouse_button 0')
            time.sleep(0.08)
        elif op == 'bootshots':              # bootshots <prefix> <ms,ms,...> (WP-232): freeze the VM when the
            import re                        # boot sequence reaches each time (BOOTSEQ e=N on the serial log)
            prefix, _, times = arg.partition(' ')
            slog = os.path.join(outdir, 'serial.log')

            def last_e():
                try:
                    with open(slog, 'rb') as sf:
                        sf.seek(0, 2)
                        sf.seek(max(0, sf.tell() - 400))
                        found = re.findall(rb'BOOTSEQ e=(\d+)', sf.read())
                    return int(found[-1]) if found else -1
                except OSError:
                    return -1
            for T in [int(x) for x in times.split(',')]:
                t_end = time.time() + 240
                while time.time() < t_end and last_e() < T:
                    time.sleep(0.002)
                monitor('stop')
                got = last_e()
                ppm = os.path.join(outdir, '%s_%04d.ppm' % (prefix, T))
                for _ in range(5):
                    monitor('screendump ' + ppm)
                    time.sleep(0.5)
                    if os.path.exists(ppm) and os.path.getsize(ppm) > 1000:
                        break
                ppm_to_png(ppm, os.path.join(outdir, '%s_%04d_e%04d.png' % (prefix, T, got)))
                os.remove(ppm)
                print('bootshot', T, 'e=', got)
                monitor('cont')
        elif op == 'shot':
            ppm = os.path.join(outdir, arg + '.ppm')
            sz2 = -1
            for attempt in range(12):
                if os.path.exists(ppm):
                    os.remove(ppm)
                monitor('screendump ' + ppm)
                time.sleep(0.6 + 0.3 * min(attempt, 6))
                sz1 = os.path.getsize(ppm) if os.path.exists(ppm) else -1
                time.sleep(0.3)
                sz2 = os.path.getsize(ppm) if os.path.exists(ppm) else -1
                if sz1 > 1000 and sz1 == sz2:
                    break
                if attempt == 5:      # persistent failure: the monitor connection may have died
                    reconnect()
            try:
                if sz2 > 1000:
                    ppm_to_png(ppm, os.path.join(outdir, arg + '.png'))
                else:
                    print('shot', arg, 'FAILED: no valid ppm after retries (sz=%d)' % sz2)
            except (FileNotFoundError, ValueError) as e:
                print('shot', arg, 'FAILED:', e)
            if not os.environ.get('KEEP_PPM') and os.path.exists(ppm):
                os.remove(ppm)
            print('shot', arg, sz2)
        if qemu.poll() is not None:
            print('QEMU exited')
            break
    except Exception as e:                       # never leak a running QEMU process
        print('driver script error:', e)
    try:
        monitor('quit')
    except OSError:
        pass
    try:
        qemu.wait(timeout=10)
    except Exception:
        qemu.kill()


if __name__ == '__main__':
    main()
