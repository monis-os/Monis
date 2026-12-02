#!/bin/sh
# Installs everything needed to build and run Monis on Debian/Ubuntu (WSL works).
set -e
sudo apt-get update
sudo apt-get install -y build-essential nasm grub-pc-bin grub-common xorriso mtools qemu-system-x86
echo "Toolchain ready. Run 'make run' in the Monis folder."
