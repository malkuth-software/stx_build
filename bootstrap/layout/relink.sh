#!/bin/zsh
# relink.sh TREE OUT KIND [ORDER] : relink TREE/bin/clang-23 from TREE's own objects into OUT.
#   KIND same      the link command unchanged, with a link map at OUT.map
#   KIND rev       objects and archives in reverse order
#   KIND p2112     a 2064-byte padding object before the first object (ld rounds the shift to 2112)
#   KIND order     ld64 -order_file ORDER, with a link map at OUT.map
#   KIND order-p2112  the order with a 64-byte-aligned 2112-byte padding symbol placed first,
#                     so every ordered function moves by 2112 bytes
set -e
T=$1; O=$2; K=$3; F=$4
export PATH=/opt/homebrew/bin:/usr/bin:/bin:/usr/sbin:/sbin
cd $T
C=$(ninja -t commands bin/clang-23 | tail -1 | sed -e 's/^: && //' -e 's/ && :$//')
first=tools/clang/tools/driver/CMakeFiles/clang.dir/driver.cpp.o
case $K in
  same)  C=${C/ -o bin\/clang-23 / -o $O -Wl,-map,$O.map } ;;
  order) C=${C/ -o bin\/clang-23 / -o $O -Wl,-map,$O.map -Wl,-order_file,$F } ;;
  order-p2112) printf '.text\n.p2align 6\n.globl _priroda_layout_pad\n_priroda_layout_pad:\n.space 2112\n' > $O.pad.s
         /usr/bin/cc -c $O.pad.s -o $O.pad.o
         C=${C/ $first / $O.pad.o $first }
         { echo _priroda_layout_pad; cat $F; } > $O.order
         C=${C/ -o bin\/clang-23 / -o $O -Wl,-map,$O.map -Wl,-order_file,$O.order } ;;
  p2112) printf '.text\n.globl _priroda_layout_pad\n_priroda_layout_pad:\n.space 2064\n' > $O.pad.s
         /usr/bin/cc -c $O.pad.s -o $O.pad.o
         C=${C/ $first / $O.pad.o $first }
         C=${C/ -o bin\/clang-23 / -o $O } ;;
  rev)   C=$(python3 -c '
import sys
a=sys.argv[1].split(" ")
objs=[i for i,x in enumerate(a) if x.endswith(".o") or (x.startswith("lib/lib") and x.endswith(".a"))]
vals=[a[i] for i in objs][::-1]
for i,v in zip(objs,vals): a[i]=v
print(" ".join(a))' "$C")
         C=${C/ -o bin\/clang-23 / -o $O } ;;
  *) echo "unknown kind $K"; exit 2 ;;
esac
eval "$C"
