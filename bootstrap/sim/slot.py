#!/usr/bin/env python3
"""Run a command once this machine has room for it: slot.py COMMAND...

Every heavy step of the simulation goes through here, so builds and runs
started apart still share one limit. The machine also serves continuous
integration. While its runners are up the limit is two jobs, else seven. A
job that has started is left to finish. SLOT_DIR holds one lock per slot.
"""
import fcntl
import os
from pathlib import Path
import sys
import time

ALONE,SHARED=7,2
# By name only: a sandbox hides the ids of other users.
RUNNERS={'Runner.Listener','Runner.Worker'}


def shared():
    for entry in Path('/proc').iterdir():
        if not entry.name.isdigit(): continue
        try:
            if (entry/'comm').read_text().strip() in RUNNERS: return True
        except OSError:
            continue
    return False


def take(folder):
    folder.mkdir(parents=True,exist_ok=True)
    while True:
        for k in range(SHARED if shared() else ALONE):
            lock=open(folder/str(k),'w')
            try:
                fcntl.flock(lock,fcntl.LOCK_EX|fcntl.LOCK_NB)
                return lock
            except BlockingIOError:
                lock.close()
        time.sleep(1.0)


if __name__=='__main__':
    held=take(Path(os.environ['SLOT_DIR']))
    # The lock lives as long as the command that replaces this process.
    os.set_inheritable(held.fileno(),True)
    os.nice(max(0,15-os.nice(0)))
    os.execvp(sys.argv[1],sys.argv[1:])
