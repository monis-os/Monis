#!/usr/bin/env python3
"""Render the LumOS boot audio (boot_chime.wav, boot_whoosh.wav).

Method: the prototype's exact Web Audio graph runs in an OfflineAudioContext inside headless
Chromium/Edge (scripts/bootsound/render.html, fixed-seed PRNG mulberry32 seed 0x4C554D4F).
This script serves the page on localhost, launches the browser, receives the two WAVs the page
POSTs back, and writes them to rootfs/usr/share/sounds/rail/.

usage: render.py <browser-exe> [outdir]
"""
import base64, http.server, json, os, subprocess, sys, threading, wave, struct, math

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.abspath(os.path.join(HERE, "..", ".."))
browser = sys.argv[1]
outdir = sys.argv[2] if len(sys.argv) > 2 else os.path.join(ROOT, "rootfs", "usr", "share", "sounds", "rail")
done = threading.Event()


class H(http.server.BaseHTTPRequestHandler):
    def log_message(self, *a):
        pass

    def do_GET(self):
        body = open(os.path.join(HERE, "render.html"), "rb").read()
        self.send_response(200)
        self.send_header("Content-Type", "text/html; charset=utf-8")
        self.end_headers()
        self.wfile.write(body)

    def do_POST(self):
        n = int(self.headers["Content-Length"])
        res = json.loads(self.rfile.read(n))
        os.makedirs(outdir, exist_ok=True)
        for key, name in (("chime", "boot_chime.wav"), ("whoosh", "boot_whoosh.wav")):
            data = base64.b64decode(res[key]["b64"])
            open(os.path.join(outdir, name), "wb").write(data)
            print("%s: %d frames (%.3f s) peak %d (%.1f dBFS) rms %.1f" % (
                name, res[key]["frames"], res[key]["frames"] / 48000, res[key]["peak"],
                20 * math.log10(max(res[key]["peak"], 1) / 32768), res[key]["rms"]))
        self.send_response(200)
        self.end_headers()
        done.set()


srv = http.server.HTTPServer(("127.0.0.1", 0), H)
port = srv.server_address[1]
threading.Thread(target=srv.serve_forever, daemon=True).start()
prof = os.path.join(ROOT, "build", "tmp", "edge-render")
p = subprocess.Popen([browser, "--headless=new", "--disable-gpu", "--user-data-dir=" + prof,
                      "http://127.0.0.1:%d/" % port], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
ok = done.wait(120)
p.kill()
sys.exit(0 if ok else 1)
