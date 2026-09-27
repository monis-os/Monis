#!/bin/bash
set -e
cd /mnt/d/Monis
SP=/mnt/c/Users/kuted/AppData/Local/Temp/claude/D--Monis/8ca9e4e0-0b31-44f1-8a6a-27cedb262e7f/scratchpad
mkdir -p "$SP/hostbuild"
OUT="$SP/hostbuild"

DEFS='-DNDEBUG -DWITHOUT_ICONV_FILTER -D_ALIGNED=__attribute__((aligned))'
SHARED_INC="-Ithird_party/libwapcaplet/include -Ithird_party/libparserutils/include \
-Ithird_party/libutf8proc/include -Ithird_party/libnsutils/include \
-Ithird_party/libnspsl/include -Ithird_party/libhubbub/include \
-Ithird_party/libcss/include -Ithird_party/libnsgif/include \
-Ithird_party/libnsbmp/include -Ithird_party/libdom/include \
-Ithird_party/libsvgtiny/include \
-Ithird_party/libdom/bindings/hubbub \
-Ithird_party/libutf8proc/include/libutf8proc \
-Ithird_party/expat -Ithird_party/expat/lib \
-I. -Ithird_party/netsurf-shim"

CC="gcc -std=gnu11 -O0 -g -w"

compile() {
  # $1 = source file, $2 = extra (own-lib) include
  local f="$1" extra="$2"
  i=$((i+1))
  o="$OUT/o$i.o"
  $CC $extra $SHARED_INC $DEFS -c "$f" -o "$o" 2> "$OUT/err_$i.log" || { echo "FAIL: $f"; cat "$OUT/err_$i.log"; exit 1; }
  OBJS="$OBJS $o"
}

i=0
OBJS=""

for f in third_party/libsvgtiny/src/svgtiny.c third_party/libsvgtiny/src/svgtiny_gradient.c \
         third_party/libsvgtiny/src/svgtiny_list.c third_party/libsvgtiny/src/colors.c; do
  compile "$f" "-Ithird_party/libsvgtiny/src"
done

compile third_party/libdom/bindings/xml/expat_xmlparser.c "-Ithird_party/libdom/src"

for f in $(find third_party/libdom/src -name '*.c'); do
  compile "$f" "-Ithird_party/libdom/src"
done

for f in third_party/expat/lib/xmlparse.c third_party/expat/lib/xmlrole.c third_party/expat/lib/xmltok.c; do
  compile "$f" ""
done

compile third_party/libwapcaplet/src/libwapcaplet.c "-Ithird_party/libwapcaplet/src"

for f in $(find third_party/libparserutils/src -name '*.c'); do
  compile "$f" "-Ithird_party/libparserutils/src"
done

echo "=== compiling svghost.c ==="
compile "$SP/svghost.c" ""

echo "=== linking ==="
$CC $OBJS -lm -o "$OUT/svghost"

echo "BUILD OK"
