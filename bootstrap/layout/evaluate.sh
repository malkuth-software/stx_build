#!/bin/zsh
# evaluate.sh ROOT TREE NAME [keep] : relink TREE's clang-23 with ROOT/orders/NAME.order, read the real
# placement from the link map, and count far touches over every ROOT/traces/*.seg.
# Runs the link under LAYOUT_GUARD (stopped while the measure lock is held).
# Writes ROOT/eval/NAME.parts; the binary is kept in ROOT/bins/NAME only with "keep".
R=$1; T=$2; N=$3
mkdir -p $R/eval $R/bins/$N
cd $R
python3 ${LAYOUT_GUARD:?set LAYOUT_GUARD to the build guard} logs/relink-$N.log src/relink.sh $T $R/bins/$N/clang-23 order $R/orders/$N.order || exit 1
python3 src/layout.py honoured stock.json orders/$N.ids bins/$N/clang-23.map > eval/$N.honoured.json
python3 src/layout.py starts stock.json bins/$N/clang-23.map eval/$N.start > /dev/null
for s in traces/*.seg; do echo "\"$(basename $s .seg)\":$(src/fetch count $s eval/$N.start),"; done > eval/$N.parts
rm -f bins/$N/clang-23.map
[ "$4" = keep ] || rm -rf bins/$N
