#!/bin/bash
# Builds third_party/linux-bin/monis-wayland on the WSL (Debian 13) host.
# Needs libwayland-dev, libwayland-bin, wayland-protocols, libxkbcommon-dev (Debian 13).
set -e
cd "$(dirname "$0")"
G=gen; mkdir -p $G
P=/usr/share/wayland-protocols
wayland-scanner server-header $P/stable/xdg-shell/xdg-shell.xml $G/xdg-shell-server-protocol.h
wayland-scanner private-code  $P/stable/xdg-shell/xdg-shell.xml $G/xdg-shell-protocol.c
wayland-scanner server-header $P/unstable/xdg-decoration/xdg-decoration-unstable-v1.xml $G/xdg-decoration-unstable-v1-server-protocol.h
wayland-scanner private-code  $P/unstable/xdg-decoration/xdg-decoration-unstable-v1.xml $G/xdg-decoration-unstable-v1-protocol.c
wayland-scanner server-header server-decoration.xml $G/server-decoration-server-protocol.h
wayland-scanner private-code  server-decoration.xml $G/server-decoration-protocol.c
[ -f keymap_us.h ] || { gcc -O1 -o $G/gen_keymap gen_keymap.c $(pkg-config --cflags --libs xkbcommon); $G/gen_keymap us > keymap_us.h; }
gcc -O2 -Wall -I$G -I. -o ../monis-wayland monis-wayland.c $G/xdg-shell-protocol.c $G/xdg-decoration-unstable-v1-protocol.c $G/server-decoration-protocol.c $(pkg-config --cflags --libs wayland-server)
gcc -O2 -Wall -DHOST_FAKE -I$G -I. -o $G/monis-wayland-fake monis-wayland.c $G/xdg-shell-protocol.c $G/xdg-decoration-unstable-v1-protocol.c $G/server-decoration-protocol.c $(pkg-config --cflags --libs wayland-server)
strip ../monis-wayland
ls -l ../monis-wayland
wayland-scanner client-header $P/stable/xdg-shell/xdg-shell.xml $G/xdg-shell-client-protocol.h
gcc -O2 -Wall -I$G -o ../wl-demo wl-demo.c $G/xdg-shell-protocol.c $(pkg-config --cflags --libs wayland-client) -lm
strip ../wl-demo
gcc -O2 -Wall -o ../gtk-hello gtk-hello.c $(pkg-config --cflags --libs gtk+-3.0)
strip ../gtk-hello
gcc -O2 -Wall -o ../mmapcheck mmapcheck.c && strip ../mmapcheck
gcc -O2 -Wall -o ../pixtest pixtest.c $(pkg-config --cflags --libs gtk+-3.0) && strip ../pixtest
