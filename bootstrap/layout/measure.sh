#!/bin/zsh
# measure.sh ROOT LAB NAME ROUNDS SEED COMPILER... : wait until no lock and no foreign compile for
# LAYOUT_QUIET seconds (180), take the measure lock atomically, run judge.py over ROOT/bins/COMPILER/clang-23, release.
R=$1; L=$2; N=$3; K=$4; E=$5; shift 5
LOCK=${LAYOUT_LOCK:?set LAYOUT_LOCK to the shared measure lock}
export PATH=/opt/homebrew/bin:/usr/bin:/bin:/usr/sbin:/sbin PYTHONDONTWRITEBYTECODE=1 TMPDIR=$R/tmp LAYOUT_ROOT=$R LAYOUT_LAB=$L
cd $R
# foreign: a running (not stopped) compiler, linker or ninja outside R; a shell or guard naming one is not
foreign() { ps -axo stat=,comm= | awk '$1 !~ /^T/ {print $2}' | grep -v "$R" | grep -v /opt/homebrew/ | awk -F/ '{print $NF}' | grep -qE "^(ninja|clang|ld)"; }
while true; do
  quiet=0
  while [ $quiet -lt ${LAYOUT_QUIET:-180} ]; do
    if [ -e $LOCK ] || foreign; then quiet=0; echo "$(date) waiting: lock=$([ -e $LOCK ] && cat $LOCK)" >> logs/wait.log; else quiet=$((quiet+15)); fi
    sleep 15
  done
  ( set -o noclobber; echo "layout $R $N $(date)" > $LOCK ) 2>/dev/null && break
done
trap 'rm -f $LOCK' EXIT INT TERM HUP
echo "$(date) lock taken, starting $N" >> logs/wait.log
C=(); for n in "$@"; do C+=($n=$R/bins/$n/clang-23); done
python3 src/judge.py logs/$N.jsonl $K $E $C > logs/$N.out 2>&1
python3 src/stats.py logs/$N.jsonl stock > logs/$N.txt; echo done > logs/$N.done
echo "$(date) lock released" >> logs/wait.log
