#!/bin/zsh
# dproduct.sh : rounds one and two of the patches tools' rounds.py over the patched source in
# R/pb/src (round two: d-base with --shaping demands), keeping round two's objects only until the
# d product is relinked with the stock order. Round one's outputs are kept as a manifest.
# Needs env: R (this layout folder), STOCK, PATCHES (the patches folder), GUARD, BOOTINDEX.
set -e
cd $R/pt/bootstrap
W=$R/pw; O=$R/keep/c3-262144.order
st() { echo "$(date) $*" >> $R/logs/dproduct.status; }
[ -d $R/pb/tree ] && rm -rf $R/pb/tree
st round1; python3 $GUARD $R/logs/round1.log python3 -B tools/rounds.py 1 $R/pb/src $STOCK $W
python3 $R/src/manifest.py $W round-1 $R/keep/round1.json >> $R/logs/dproduct.status
grep -q c98839be5715b8c730be89301c003aced7832305c86dd2a1230335d7d4d5bede $W/round-1/run.json || { st "round one is not c98839be"; exit 1; }
rm -rf $W/round-1/tree
mkdir -p $W/feedback; cp -c $BOOTINDEX $W/feedback/index.bin
st round2; python3 $GUARD $R/logs/round2.log python3 -B tools/rounds.py 2 $R/pb/src $STOCK $W --candidate $PATCHES/d-base/clang-23 --shaping demands
grep -q cb1c613c6cf53e00e7dd0d5030c384635719ef93be2dfa243dc14b2f304e4d26 $W/round-2/run.json || { st "round two is not cb1c613c"; exit 1; }
T=$W/round-2/tree
# the link command names tree/…/Info.plist by its build-time path
ln -s round-2/tree $W/tree
mkdir -p $R/bins/d $R/bins/dmap $R/bins/d-order $R/bins/d-order-p2112 $R/tmp/again
cp $T/bin/clang-23 $R/bins/d/
python3 $GUARD $R/logs/r-dmap.log $R/src/relink.sh $T $R/bins/dmap/clang-23 same
cmp $R/bins/dmap/clang-23 $R/bins/d/clang-23 && st "d relinked unchanged reproduces"
python3 $R/src/layout.py coverage $R/stock.json $R/keep/edges.json $O $R/bins/dmap/clang-23.map >> $R/logs/dproduct.status
python3 $GUARD $R/logs/r-dorder.log $R/src/relink.sh $T $R/bins/d-order/clang-23 order $O
python3 $GUARD $R/logs/r-dorder2.log $R/src/relink.sh $T $R/tmp/again/clang-23 order $O
python3 $GUARD $R/logs/r-dorderp.log $R/src/relink.sh $T $R/bins/d-order-p2112/clang-23 order-p2112 $O
shasum -a 256 $R/bins/d/clang-23 $R/bins/d-order/clang-23 $R/tmp/again/clang-23 $R/bins/d-order-p2112/clang-23 >> $R/logs/dproduct.status
rm -rf $R/tmp/again $T; rm $W/tree
st done
