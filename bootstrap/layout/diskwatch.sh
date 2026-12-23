#!/bin/zsh
# diskwatch.sh LIMIT_GB TREE CMD... : run CMD; if free space on TREE's volume falls below LIMIT_GB
# while it runs, stop it (and every process naming TREE), delete TREE and exit 3.
G=$1; T=$2; shift 2
"$@" & P=$!
while kill -0 $P 2>/dev/null; do
  free=$(df -k ${T:h} | tail -1 | awk '{print $4}')
  if [ $free -lt $((G*1024*1024)) ]; then
    echo "$(date) free ${free} KiB below ${G} GB: stopping and deleting $T"
    pkill -TERM -P $P; kill -TERM $P; pkill -TERM -f "$T"; sleep 5; pkill -KILL -f "$T"
    rm -rf $T; exit 3
  fi
  sleep 10
done
wait $P
