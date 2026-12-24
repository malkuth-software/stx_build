#!/bin/zsh
# fullbuild.sh NAME : one full build of R/pb/src by R/bins/NAME/clang-23, no switches, in the same
# work folder and paths as round one (R/pw), by the patches tools' rounds.py stage 1 with a seed
# whose bin/clang-23 is NAME and whose lib is stock's. Its outputs are compared with round one's
# manifest; then the tree is deleted and round one's records are put back.
# Needs env: R, STOCK, GUARD.
set -e
N=$1; W=$R/pw; X=$R/seed-$N
st() { echo "$(date) $*" >> $R/logs/fullbuild-$N.status; }
mkdir -p $X/bin; cp $R/bins/$N/clang-23 $X/bin/clang-23; ln -sfn $STOCK/lib $X/lib
mv $W/round-1 $W/round-1-base; mv $W/driver $W/driver-base
cd $R/pt/bootstrap
st build; python3 $GUARD $R/logs/fullbuild-$N.log python3 -B tools/rounds.py 1 $R/pb/src $X $W
python3 $R/src/manifest.py $W round-1 $R/keep/full-$N.json >> $R/logs/fullbuild-$N.status
python3 $R/src/manifest.py compare $R/keep/round1.json $R/keep/full-$N.json >> $R/logs/fullbuild-$N.status
python3 -c "
import json,sys
a=json.load(open('$W/round-1-base/run.json')); b=json.load(open('$W/round-1/run.json'))
print('commands equal',a['commands_sha256']==b['commands_sha256'],'driver',b['driver_sha256'][:16],'clang-23',b['products']['clang-23'][:16],'ninja s',round(b['ninja_ns']/1e9,1))" >> $R/logs/fullbuild-$N.status
rm -rf $W/round-1/tree
mv $W/round-1 $W/round-1-$N; mv $W/driver $W/driver-$N
mv $W/round-1-base $W/round-1; mv $W/driver-base $W/driver
rm -rf $X
st done
