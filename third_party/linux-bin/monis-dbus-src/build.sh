#!/bin/bash
# Builds third_party/linux-bin/monis-dbus (static, runs under the Monis Linux layer). Needs gcc.
set -e
cd "$(dirname "$0")"
gcc -O2 -Wall -Wextra -Wno-unused-parameter -static -o ../monis-dbus monis-dbus.c
strip ../monis-dbus
ls -l ../monis-dbus
