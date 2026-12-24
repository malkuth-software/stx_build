#!/bin/zsh
# downorder.sh : round two of rounds.py (d-base, --shaping demands) with the stock order passed at
# the link, in R/pw beside the existing round one. Then reduce the tree to a kit, read d's own
# function sizes from its link map, regroup the recorded calls by them (call-chain clustering,
# 256 KiB cap) and relink d with that order.
# Needs env: R, STOCK, PATCHES, GUARD, BOOTINDEX, ORDER (the stock order file in the repository).
set -e
W=$R/pw; st() { echo "$(date) $*" >> $R/logs/downorder.status; }
[ -d $W/round-2 ] && mv $W/round-2 $W/round-2-noorder-$(date +%s)
mkdir -p $W/feedback; cp -c $BOOTINDEX $W/feedback/index.bin
cd $R/pt2/bootstrap
st round2; $R/src/diskwatch.sh 6 $W/tree python3 $GUARD $R/logs/round2o.log python3 -B tools/rounds.py 2 $R/pb/src $STOCK $W --candidate $PATCHES/d-base/clang-23 --shaping demands --order-file $ORDER
python3 -c "import json;print('round two product',json.load(open('$W/round-2/run.json'))['products']['clang-23'])" >> $R/logs/downorder.status
T=$W/round-2/tree
python3 $R/src/kit.py $T $W/tree >> $R/logs/downorder.status
rm -f $W/feedback/index.bin
mkdir -p $R/bins/d-order $R/bins/d-own $R/orders/d
python3 $GUARD $R/logs/kit-d.log $R/src/relinkkit.sh $T $R/bins/d-order/clang-23 -
cmp $R/bins/d-order/clang-23 $T/bin/clang-23 && st "kit relink reproduces round two's clang-23"
# d's own sizes and natural placement, from d linked without an order (that is d's product, cb1c613c)
mkdir -p $R/bins/d; python3 $GUARD $R/logs/kit-dnone.log $R/src/relinkkit.sh $T $R/bins/d/clang-23 none
shasum -a 256 $R/bins/d/clang-23 >> $R/logs/downorder.status
nm -n -m $R/bins/d/clang-23 | grep "(__TEXT,__text)" > $R/d.nm
python3 $R/src/layout.py table $R/bins/d/clang-23.map $R/d.nm $R/d.json >> $R/logs/downorder.status
python3 $R/src/layout.py remap $R/stock.json $R/keep/edges.json $R/d.json $R/d-edges.json >> $R/logs/downorder.status
python3 $R/src/layout.py order $R/d.json $R/d-edges.json $R/orders/d/c3-262144 >> $R/logs/downorder.status
python3 $GUARD $R/logs/kit-down.log $R/src/relinkkit.sh $T $R/bins/d-own/clang-23 $R/orders/d/c3-262144.order
mkdir -p $R/tmp/again; python3 $GUARD $R/logs/kit-down2.log $R/src/relinkkit.sh $T $R/tmp/again/clang-23 $R/orders/d/c3-262144.order
shasum -a 256 $R/bins/d-order/clang-23 $R/bins/d-own/clang-23 $R/tmp/again/clang-23 $R/orders/d/c3-262144.order >> $R/logs/downorder.status
python3 $R/src/layout.py coverage $R/d.json $R/d-edges.json $R/orders/d/c3-262144.order $R/bins/d-own/clang-23.map >> $R/logs/downorder.status
rm -rf $R/tmp/again $R/bins/*/clang-23.map $R/bins/*/clang-23.cmd
st done
