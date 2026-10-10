#!/bin/bash
# WP-296 helper: build in the worktree (committed prebuilt Linux binaries get fresh mtimes first).
cd "$(dirname "$0")/.." || exit 1
for f in third_party/linux-bin/*; do
    case "$f" in *.c|*.cc|*.md|*-src) ;; *) touch "$f" ;; esac
done
make -j8 "$@"
