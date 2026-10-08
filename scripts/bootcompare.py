#!/usr/bin/env python3
"""Side-by-side comparison of the OS boot frames with the prototype (WP-232).

usage: bootcompare.py <browser-exe> <seqdir> <outdir>

<seqdir> holds PNGs named <prefix>_<target>_e<actual>.png from `qemu_drive.py ... bootshots`.
For each, the prototype (docs/design/lumos-boot-prototype.html, audio stubbed, controls hidden,
auto-played) is rendered headless at the same time since the first chime note (prototype timeline:
the notes start 350 ms after the click, so virtual time = e + 350), at 3.6x device scale so the
480x300 stage becomes 1728x1080 (the OS frame is cropped to the same width).
"""
import glob, os, re, subprocess, sys

browser, seqdir, outdir = sys.argv[1:4]
seqdir, outdir = os.path.abspath(seqdir), os.path.abspath(outdir)
root = os.path.abspath(os.path.join(os.path.dirname(__file__), ".."))
os.makedirs(outdir, exist_ok=True)
proto = open(os.path.join(root, "docs", "design", "lumos-boot-prototype.html"), encoding="utf-8").read()
stub = """<style>body{margin:0;padding:0;background:#000}.ctl{display:none}#stage{border-radius:0;width:480px;height:300px}</style>
<script>const stub=()=>new Proxy(function(){},{get:(t,k)=>k==='currentTime'?0:k==='sampleRate'?48000:k==='createBuffer'?(()=>({getChannelData:()=>new Float32Array(8)})):stub(),apply:()=>stub(),set:()=>true});
window.AudioContext=function(){return stub();};</script>"""
clock = """<script>
/* fake clock: setTimeout / rAF / performance.now run on a virtual 60 Hz timeline, and every CSS
 * transition the prototype starts is paused and seeked to (now - its start), so any moment can be shown */
(function(){let now=0,seq=0,timers=[],rafs=[];const starts=new Map();
window.setTimeout=(fn,ms)=>{timers.push({t:now+ms,fn,id:++seq});return seq;};
window.clearTimeout=id=>{timers=timers.filter(x=>x.id!==id)};
window.requestAnimationFrame=fn=>{rafs.push(fn);return ++seq;};window.cancelAnimationFrame=()=>{};
performance.now=()=>now;
function note(){document.getAnimations().forEach(a=>{if(!starts.has(a))starts.set(a,now);});}
function seek(){starts.forEach((s,a)=>{a.pause();a.currentTime=Math.max(0,now-s);});}
window.__advance=function(T){const dt=1000/60;let k=0;
while(now<T){k++;const target=Math.min(T,k*dt);
 for(;;){timers.sort((a,b)=>a.t-b.t);if(!timers.length||timers[0].t>target)break;const x=timers.shift();now=Math.max(now,x.t);x.fn();note();}
 now=target;seek();const r=rafs;rafs=[];r.forEach(f=>f(now));note();seek();}
 seek();};})();
</script>"""
page = proto.replace("</head>", stub + clock + "</head>", 1).replace("</script></body>", "document.getElementById('play').click();__advance(parseInt(location.hash.slice(1)));</script></body>")
ppath = os.path.join(outdir, "proto_page.html")
open(ppath, "w", encoding="utf-8").write(page)
prof = os.path.join(root, "build", "tmp", "edge-cmp")
rows = []
for f in sorted(glob.glob(os.path.join(seqdir, "*_e*.png"))):
    m = re.search(r"_(\d+)_e(\d+)\.png$", f)
    e = int(m.group(2))
    out = os.path.join(outdir, "proto_e%04d.png" % e)
    subprocess.run([browser, "--headless=new", "--disable-gpu", "--user-data-dir=" + prof, "--hide-scrollbars",
                    "--force-device-scale-factor=3.6", "--window-size=480,300",
                    "--screenshot=" + out,
                    "file:///" + ppath.replace("\\", "/") + "#%d" % (e + 350)], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, timeout=120)
    rows.append((e, f, out))
html = ["<!doctype html><meta charset=utf-8><style>body{margin:0;background:#222;color:#ddd;font:14px sans-serif}"
        ".r{display:flex;gap:6px;padding:6px}.r div{width:864px}.r img{width:864px;display:block}"
        ".c{width:864px;height:540px;overflow:hidden}.c img{width:1728px;margin-left:-0px}</style>"]
for e, f, out in rows:
    # the OS frame is 1920 wide: crop the middle 1728 to match the prototype stage width
    html.append("<div class=r><div><b>LumOS e=%d ms</b><div class=c style='width:864px;height:540px;overflow:hidden'>"
                "<img src='file:///%s' style='width:960px;margin-left:-48px'></div></div>"
                "<div><b>prototype e=%d ms</b><img src='file:///%s'></div></div>" % (
                    e, f.replace("\\", "/"), e, out.replace("\\", "/")))
cmp_html = os.path.join(outdir, "compare.html")
open(cmp_html, "w", encoding="utf-8").write("\n".join(html))
for e, f, out in rows:
    one = os.path.join(outdir, "one_%04d.html" % e)
    open(one, "w", encoding="utf-8").write(
        "<!doctype html><meta charset=utf-8><style>body{margin:0;background:#222;color:#ddd;font:14px sans-serif}"
        ".r{display:flex;gap:6px;padding:6px}.r>div{width:864px}.r img{display:block}</style>"
        "<div class=r><div><b>LumOS (QEMU) e=%d ms</b><div style='width:864px;height:540px;overflow:hidden'>"
        "<img src='file:///%s' style='width:960px;margin-left:-48px'></div></div>"
        "<div><b>prototype e=%d ms</b><img style='width:864px' src='file:///%s'></div></div>" % (
            e, f.replace("\\", "/"), e, out.replace("\\", "/")))
    subprocess.run([browser, "--headless=new", "--disable-gpu", "--user-data-dir=" + prof, "--hide-scrollbars",
                    "--window-size=1750,600", "--screenshot=" + os.path.join(outdir, "compare_e%04d.png" % e),
                    "file:///" + one.replace("\\", "/")], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, timeout=120)
    os.remove(one)
print("compared", len(rows), "frames ->", outdir)
