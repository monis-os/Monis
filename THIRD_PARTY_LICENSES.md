# Third-party software in Monis

Monis itself (the kernel, the Rail desktop, the native apps and the drivers) is original code, see `LICENSE`. The images also carry other people's software, listed here with its license and where the source lives. Everything is shipped unmodified unless a row says otherwise. The written source offer for the copyleft parts is in `SOURCE_OFFER.txt`.

This list was put together from the repository contents and the Debian 13 (Trixie) packages the images are built from. If you find something missing or wrong, open an issue and it will be fixed.

## Runs inside the Linux compatibility layer

| Component | License | Source |
| --- | --- | --- |
| GNU C Library (glibc) | LGPL-2.1-or-later | https://www.gnu.org/software/libc/ |
| BusyBox | GPL-2.0-only | https://busybox.net/ |
| GNU Bash | GPL-3.0-or-later | https://www.gnu.org/software/bash/ |
| Mesa 25.0.7 (EGL, GL, Gallium, nouveau, llvmpipe) | MIT and others, see the Mesa docs | https://mesa3d.org/ |
| LLVM 19 (used by llvmpipe) | Apache-2.0 with LLVM exceptions | https://llvm.org/ |
| Z3 (pulled in by LLVM/Mesa) | MIT | https://github.com/Z3Prover/z3 |
| Little CMS 2 | MIT | https://www.littlecms.com/ |
| OpenAL Soft | LGPL-2.0-or-later | https://openal-soft.org/ |
| GLFW 3 (Wayland build) | zlib | https://www.glfw.org/ |
| OpenJDK 21 | GPL-2.0 with Classpath Exception | https://openjdk.org/ |
| Mozilla Firefox ESR | MPL-2.0 | https://www.mozilla.org/MPL/2.0/ |
| Prism Launcher | GPL-3.0-or-later | https://github.com/PrismLauncher/PrismLauncher |
| Qt (as bundled by the Prism Launcher project) | LGPL-3.0 | https://www.qt.io/ |
| apulse | MIT | https://github.com/i-rinat/apulse |
| ALSA (libasound data) | LGPL-2.1-or-later | https://www.alsa-project.org/ |
| Wayland, libxkbcommon, libX11 and the other small libraries in the Prism bundle | MIT and similar permissive licenses | see each package's copyright file |
| OpenSSL 3, zlib, zstd, libpng, FreeType, Expat, PCRE2, libffi, bzip2 | permissive (Apache-2.0, zlib, BSD, MIT, FreeType License) | see each package's copyright file |
| glib, libstdc++, libgcc | LGPL-2.1-or-later / GPL-3.0 with runtime exception | https://www.gnu.org/software/gcc/ |

## Boot and native side

| Component | License | Source |
| --- | --- | --- |
| GRUB 2 | GPL-3.0-or-later | https://www.gnu.org/software/grub/ |
| NetSurf libraries (libcss, libdom, libhubbub, libnsbmp, libnsgif, libnspsl, libnsutils, libparserutils, libsvgtiny, libwapcaplet) | MIT | https://www.netsurf-browser.org/ |
| NetSurf | GPL-2.0-only | https://www.netsurf-browser.org/ |
| utf8proc | MIT | https://github.com/JuliaStrings/utf8proc |
| stb | public domain / MIT | https://github.com/nothings/stb |
| Expat | MIT | https://libexpat.github.io/ |

Each of these keeps its own license file in `third_party/` where one was provided.

## Fonts

| Font | License |
| --- | --- |
| Inter | SIL OFL 1.1 |
| JetBrains Mono | SIL OFL 1.1 |
| DejaVu | Bitstream Vera license / public domain additions |
| Noto Sans CJK (downloaded at build time by `third_party/fetch-cjk-font.sh`) | SIL OFL 1.1 |

## Firmware (binary, unmodified)

| Firmware | License file |
| --- | --- |
| Intel Wi-Fi (`iwlwifi-*.ucode`) | `third_party/iwlwifi-fw/LICENCE.iwlwifi_firmware` |
| NVIDIA GSP-RM 535.113.01 (`gsp-*.bin`) | `third_party/nvidia-fw/LICENCE.nvidia` |

Both come from the upstream `linux-firmware` project and are redistributed under the terms in those files. They run on the hardware, not on the CPU.

## Not in the public image

The full local build also contains Minecraft 1.18 and its mods. Those belong to Mojang and the mod authors and are never part of a public image or release. The public image (`PUBLIC_BETA=1`) leaves them out, and Prism downloads the game after the user signs in with their own account.

"Minecraft" is a trademark of Mojang AB / Microsoft. Monis is not an official Minecraft product.

## Getting the source

For any GPL or LGPL component above, the Debian source package for the exact version is at https://deb.debian.org/debian/pool/main/ and the upstream links in the tables work too. If you can't get something, say so in an issue and it will be provided.
