#!/bin/zsh
# tally.sh OUTDIR NAME ROUNDS SEED name=path ... : count compilers with tally.py under the measure lock.
#
# Waits until the lock is free and no foreign compiler, linker or ninja is running (for
# TALLY_QUIET seconds, 15), takes the lock atomically, runs tally.py, releases it. Writes
# OUTDIR/logs/NAME.jsonl (records), NAME.txt (tally_stats.py against the first compiler) and NAME.done.
# Env: TALLY_LOCK (the shared lock file, required), TALLY_LAB (required), TALLY_COPIES (3),
# TALLY_FIXED (set: one placement per run, the old judge), FILES, PAR.
O=$1; N=$2; K=$3; E=$4; shift 4
J=${0:A:h}
LOCK=${TALLY_LOCK:?set TALLY_LOCK to the shared measure lock}
: ${TALLY_LAB:?set TALLY_LAB}
export PATH=/opt/homebrew/bin:/usr/bin:/bin:/usr/sbin:/sbin PYTHONDONTWRITEBYTECODE=1 TALLY_ROOT=$O TALLY_LAB
mkdir -p $O/logs $O/tmp; export TMPDIR=$O/tmp
# foreign: a running (not stopped) compiler, linker or ninja outside OUTDIR; a shell naming one is not
foreign() { ps -axo stat=,comm= | awk '$1 !~ /^T/ {print $2}' | grep -v "$O" | grep -v /opt/homebrew/ | awk -F/ '{print $NF}' | grep -qE "^(ninja|clang|ld)"; }
while true; do
  quiet=0
  while [ $quiet -lt ${TALLY_QUIET:-15} ]; do
    if [ -e $LOCK ] || foreign; then quiet=0; echo "$(date) waiting: lock=$([ -e $LOCK ] && cat $LOCK)" >> $O/logs/wait.log; else quiet=$((quiet+15)); fi
    sleep 15
  done
  ( set -o noclobber; echo "tally $O $N $(date)" > $LOCK ) 2>/dev/null && break
done
trap 'rm -f $LOCK' EXIT INT TERM HUP
echo "$(date) lock taken, starting $N" >> $O/logs/wait.log
A=(--copies ${TALLY_COPIES:-3}); [ -n "$TALLY_FIXED" ] && A+=(--fixed)
python3 $J/tally.py $O/logs/$N.jsonl $K $E $A "$@" > $O/logs/$N.out 2>&1
python3 $J/tally_stats.py $O/logs/$N.jsonl ${${1%%=*}} > $O/logs/$N.txt; echo done > $O/logs/$N.done
echo "$(date) lock released" >> $O/logs/wait.log
