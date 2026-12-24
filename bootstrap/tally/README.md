# Counting compilers: the shared judge

`tally.sh` counts retired instructions and cycles of several Clang binaries compiling the same files. It is the judge for any cycle claim on the M4. Every coder uses it with their own copies of their compilers and their own output folder.

## Use

```sh
export TALLY_LOCK=<the shared measure lock> TALLY_LAB=<the lab folder that holds data/tier/stock>
<tally folder>/tally.sh OUTDIR NAME ROUNDS SEED base=/path/clang-23 other=/path/clang-23 ...
```

- **Arguments.** The first compiler is the base: `OUTDIR/logs/NAME.txt` reports every other one against it. Records are in `OUTDIR/logs/NAME.jsonl`. `NAME.done` appears at the end.
- **Waiting for the lock.** It waits until the lock is free and no compiler, linker or ninja of anyone else is running, then takes the lock and releases it at the end.
  - While a foreign compile runs, the next job waits.
  - A record during which one was seen is marked unclean and left out.
  - Builds under `guard.py` stop while the lock is held. A stopped process does not count as foreign.
- **Options.** `FILES` sets the files (default: the twelve judge files). `PAR` sets jobs at a time (2). `TALLY_COPIES` sets copies per compiler per round (3). `TALLY_FIXED=1` reproduces the old judge, which holds one placement for a whole run.
- **Several runs.** To compare runs, use `tally_spread.py BASE run1.jsonl run2.jsonl ...` (see below).

## What it varies inside a run, and why

A Clang binary's file pages are placed in physical memory once, when the file is written, and stay there. A run that reuses one file therefore measures one placement.

So every round, each compiler gets `TALLY_COPIES` fresh byte copies: new files written from the bytes, never APFS clones. The round's files rotate over the copies, and the copies are deleted when the round ends. The order of compilers is shuffled for each file in each round.

## What it records

Each record holds:
- **Counts:** instructions, cycles, and both on performance cores.
- **Time:** user time, runnable time and wall time.
- **Placement:** page-ins and the copy used.
- **Context:** the job that was running beside it, and the round's `pmset -g therm` note.
- **Output:** the SHA-256 of the object file. `tally_stats.py` reports whether every compiler produced identical outputs.

Besides the means, `tally_stats.py` prints:
- the spread between copies of one compiler;
- the share of cycles on performance cores;
- the clock, in cycles per unit of user time.

## The rule for one run

One run's standard error is enough only once the judge has passed the spread test: three separate runs of the same compilers, where `tally_spread.py` finds every compiler's cycle mean within what the reported standard errors allow (chi-square below its 95% point).

Until then, a cycle difference counts only if it repeats across separate runs. A pass holds for the machine and setup it was shown on. Repeat the test after anything that changes how runs differ: another machine, other files, or other parallelism.
