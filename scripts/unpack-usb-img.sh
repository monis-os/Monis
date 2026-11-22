#!/bin/sh
set -e
mkdir -p build
echo "Unpacking release/monis-usb.img.gz.part-* -> build/monis-usb.img ..."
cat release/monis-usb.img.gz.part-* | gzip -dc > build/monis-usb.img
ls -lh build/monis-usb.img
echo "Done: build/monis-usb.img is ready to boot in QEMU or flash to USB."
