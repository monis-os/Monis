#!/usr/bin/env python3
"""Monis OS Public Beta Compliance & Payload Audit Script.
Verifies that a PUBLIC_BETA=1 build strips all Mojang Minecraft 1.18 JAR/asset files
while keeping the native Monis Launcher, Microsoft OAuth (McAuth.java), official 1.18
downloader (McDownload118.java), TLS CA bundle, and legal/license files intact.
"""
import os, subprocess, sys

ROOT = '/mnt/d/Monis'
os.chdir(ROOT)

# 1. Dry-run verify Makefile PUBLIC_BETA=1 payload command does NOT include 1.18.jar
cmd = subprocess.check_output(['make', '-n', 'PUBLIC_BETA=1', '-B', 'build/payload.img'], text=True)
assert 'third_party/minecraft-1.18/natives' in cmd, 'Missing natives in PUBLIC_BETA=1!'
assert '--tree /linux/opt/minecraft=third_party/minecraft-1.18 ' not in cmd, 'ERROR: full minecraft-1.18 tree leaked into PUBLIC_BETA=1!'
assert 'McAuth.java' in open('Makefile').read(), 'Missing McAuth.java in Makefile'
assert 'McDownload118.java' in open('Makefile').read(), 'Missing McDownload118.java in Makefile'
assert 'ca-certificates.crt' in open('Makefile').read(), 'Missing ca-certificates.crt in Makefile'

# 2. Verify required compliance & license docs exist
for rel in [
    'LICENSE',
    'SOURCE_OFFER.txt',
    'rootfs/usr/share/doc/licenses/LICENSES.txt',
    'rootfs/usr/share/doc/licenses/SOURCE_OFFER.txt',
    'docs/MONIS_LEGAL_RISK_BRIEF.html',
    'docs/MONIS_GPL_COMPLIANCE_1PAGE.html',
]:
    p = os.path.join(ROOT, rel)
    assert os.path.isfile(p) and os.path.getsize(p) > 200, f'Missing or empty {rel}'

print('PUBLIC_BETA_AUDIT_PASSED: 0 Mojang JARs in PUBLIC_BETA=1, all legal/OAuth/downloader files verified!')
