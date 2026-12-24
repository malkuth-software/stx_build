# The MIR build yard

The build yard is the layout, the control group and the tools through which every program of MIR is built, tested and run on the build host. MIR.Boot owns it. This document is its contract for the integrators of the other programs; the tools themselves are in `mir/boot/yard/`.

## The build host and its rules

The build host is the owner's Intel NUC, reached from the laptop with `ssh linux_build` (user `fable`, non-interactive `sudo`): four cores and eight threads, 61 GiB of memory, x86-64 Linux, and AVX-512, which MIR must never use. Its eight logical processors are also pinned by two continuous-integration runner slots belonging to another project (CPUs `0,1,4,5` and `2,3,6,7`, 24 GiB each). These rules are absolute there:

- Never print or read a process's command line: no `ps` with arguments, no `/proc/*/cmdline`, no `systemctl status` on any `gf-*` unit. A runner's command line carries credentials.
- Stop only processes this program started.
- Touch nothing under `/srv/gf-cache`, `/srv/gf-mirror`, `/home/gfci`, `~/tapeout` or any `gf-*` unit, except to read.
- Compile nothing on the laptop.

The yard adds these:

- Every job of MIR on the host (compile, link, test, oracle run, measurement, the receiving side of `mirror`, every `run-on`) runs through `~/mir/bin/slot`, and so inside `mir.slice`.
- No measurement runs beside a build: a measurement runs under `slot --measure`, which holds both build slots.
- Only MIR.Boot's integrator runs `pause` and `resume`.
- A program builds against its parents as published on `main`, from `~/mir/main/`, never against another integrator's `src/`.
- A program's `src/` is written only by `mirror`, from that program's integrator tree; its `out/` only by that program's builds; `main/` only by `mirror --main`.
- Nothing compares times across hosts. The laptop's clock drifts from the others by up to an hour; every copy compares content.

## Layout

`~/mir/` is `$MIR_YARD` (default `$HOME/mir`); every tool on the host derives its paths from `MIR_YARD`.

| Path | Holds | Written by |
|---|---|---|
| `~/mir/seed/` | the pinned seed: compiler, runtimes, sysroots, the wrappers in `seed/bin/`; read-only once written | MIR.Boot's seed module (`mir/boot/SEED.md`) |
| `~/mir/main/mir/` | stx_build's `mir/` at one commit of `main`: the published parents of every program | `mirror --main` |
| `~/mir/main/MAIN` | that commit, one line of 40 hexadecimal digits | `mirror --main` |
| `~/mir/<program>/src/mir/` | a mirror of `mir/` in that program's integrator tree | `mirror` |
| `~/mir/<program>/src/MIRROR` | the mirrored head, below; absent while a mirror is incomplete | `mirror` |
| `~/mir/<program>/out/` | that program's build outputs | that program's builds, under `slot` |
| `~/mir/corpus/` | the pinned corpus and its oracle answers | MIR.Boot's corpus module (`mir/boot/CORPUS.md`) |
| `~/mir/bin/` | `slot`, `pause`, `resume`, `run-on`, `mirror` | `mir/boot/yard/install.sh` |
| `~/mir/run/` | the slot queue (`queue.lock`, `queue.count`, `ticket.<n>`), the slots (`slot.0`, `slot.1`, and `slot.<k>.unit` naming the unit last admitted to each) and the release files `released-<host>` | `slot`; release files by MIR.Boot's integrator |
| `~/mir/log/slot.log` | one line per job | `slot` |
| `~/mir/log/pause.log` | one line per pause and resume | `pause`, `resume` |
| `/etc/systemd/system/mir.slice` | the slice unit | `mir/boot/yard/install.sh` |

`<program>` is the program's lower-case name (`core`, `boot`, `order`, …); `seed`, `main`, `corpus`, `bin`, `run` and `log` are not program names. `MIRROR` holds three lines: `head <commit>` (the tree's `git rev-parse HEAD`), `uncommitted yes|no` (whether `mir/` in the tree had tracked changes or untracked files), and `laptop-utc <time> (laptop clock; …)`, the laptop's UTC time, which is not comparable with any other host's.

## mir.slice

All work of MIR on the host runs in the system slice `mir.slice`, whose control group is `/sys/fs/cgroup/mir.slice`, a sibling of `user.slice` and `system.slice` under the root. cgroup v2 divides processor time only among siblings, and the CI runners sit under `user.slice` (`cpu.weight` 100), so the slice is placed at the level where MIR meets them. It has `CPUWeight=idle`: it receives processor time only when no sibling wants it, and there is no `AllowedCPUs`, so MIR still uses every idle processor. `MemoryHigh=8G` throttles and reclaims the slice above 8 GiB; at `MemoryMax=10G` the kernel kills inside the slice, never outside it, so the slice and both 24 GiB runner slots fit in the host's 61 GiB. `TasksMax=4096`. The root device's scheduler is `mq-deadline`, under which an I/O weight has no effect, so the slice sets none.

## Tools

Every host tool reads `MIR_YARD`. Every failure exits non-zero with one line on standard error, prefixed by the tool's name, naming what failed and what it left behind.

### slot

```text
~/mir/bin/slot [--measure] [--] command...
```

`slot` admits jobs in exact arrival order to two build slots and runs each admitted command as a transient system service in `mir.slice`. A build takes the lower free slot; `--measure` waits until it holds both, so a measurement never runs beside a build. A job behind the head of the queue waits even when a slot is free: order is strict, and a measurement at the head is never overtaken.

The command runs as `mir-slot-<ticket>.service`, started by `sudo systemd-run --uid=fable --gid=fable --slice=mir.slice --unit=mir-slot-<ticket> --collect --wait --pipe --quiet --same-dir`. It keeps the caller's working directory and standard streams. Its environment is exactly:

| Variable | Value |
|---|---|
| `MIR_SLOT` | `0`, `1` or `measure` |
| `MIR_JOBS` | `4` in a build slot, `8` in a measurement; a job sizes its parallelism by it |
| `MIR_YARD` | the yard |
| `HOME` | the caller's |
| `PATH` | `/usr/bin:/bin` |
| each variable named in `MIR_PASS` | its value in the caller, if it is set there |

`MIR_PASS` is a space-separated list of variable names the caller sets, for example `MIR_PASS='LANG TMPDIR' ~/mir/bin/slot -- …`; it may not name the five fixed variables. Because the service resolves nothing through the caller's `PATH`, `slot` makes the command an absolute path before it starts it; a command that runs the seed names it by its absolute path, `~/mir/seed/bin/clang++`.

`slot` exits with the command's status as `systemd-run --wait` reports it, and with 125 for its own failures, before or around the command. A command started under `slot` that calls `slot` again is refused with 125, since it would wait for a slot it holds; a tool that may run either way checks `MIR_SLOT`, as `run-on` and the corpus tools do.

The job survives the end of the session that started it: `slot` ignores `SIGHUP`, and the unit belongs to the system manager. `SIGINT`, `SIGQUIT` and `SIGTERM` to `slot` stop the unit with `sudo systemctl stop`; `slot` exits once `systemd-run` reports the end. If `slot` itself dies while its unit runs, the next job admitted to that slot waits until the unit named in `run/slot.<k>.unit` is no longer active, so two jobs never share a slot. A job's standard streams are the session's, so a job that must outlive its session writes its output to a file and is started detached: `ssh linux_build 'nohup ~/mir/bin/slot -- <command> >~/mir/log/<name>.log 2>&1 </dev/null &'`.

A job admitted while the slice is frozen holds its slot and starts at `resume`; a job already running freezes where it is.

Each job appends one line to `~/mir/log/slot.log`:

```text
ticket=<n> slot=<0|1|measure> start=<UTC> end=<UTC> status=<exit status> command=<first word>
```

The line names the command's first word only, never its arguments.

The queue is a ticket queue in `~/mir/run/`. A ticket is issued from `queue.count` under an exclusive `flock` on `queue.lock`; each waiter holds an exclusive lock on its own `ticket.<n>` until it is admitted, and waits on the lock of the nearest smaller ticket. A ticket is admitted when every smaller ticket has been served or its holder is dead, liveness being the ticket file's lock, never a reading of any process. The admitted ticket takes its slot locks (`slot.0`, `slot.1`), waits for the unit last recorded in each to end, records its own, then removes its ticket file and releases its lock, which wakes its successor.

### pause and resume

```text
~/mir/bin/pause
~/mir/bin/resume
```

`pause` runs `sudo systemctl start mir.slice` (so that an inactive slice has a control group, and a freeze also holds every job that arrives later), then `sudo systemctl freeze mir.slice`, which freezes every unit in the slice, waits until `/sys/fs/cgroup/mir.slice/cgroup.events` reports `frozen 1`, records the event in `~/mir/log/pause.log` and prints `mir.slice frozen`. `resume` runs `sudo systemctl thaw mir.slice`, waits until no control group under the slice reports `frozen 1`, records the event and prints `mir.slice thawed`. Both exit 0 on success and 1 on failure; both are idempotent. Neither lists, reads, signals or names any process. A frozen job keeps its memory and its slot.

### mirror

```text
mirror <program> <tree>
mirror --main <commit> [--tree <tree>]
```

`mirror` runs on the laptop, from any checkout that contains `mir/boot/yard/mirror` (a copy is also installed as `~/mir/bin/mirror`), under `/bin/sh`, bash and zsh, with macOS openrsync and GNU rsync. `MIR_HOST_YARD` (default `mir`, relative to the host's home) names the yard on the host. Exit status 0 when the copy is complete, 1 otherwise.

`mirror <program> <tree>` copies `<tree>/mir/` to `linux_build:~/mir/<program>/src/mir/` with `rsync -rlpc --delete`: content is compared by checksum, never by time, nothing under `mir/` is excluded, and files the tree no longer has are deleted. The receiving `rsync` runs on the host as a job of `slot` (`--rsync-path='mir/bin/slot -- rsync'`). It creates `src/` and `out/` on the host, removes `src/MIRROR` before the copy and writes it after. It refuses a program name that is not a lower-case word or that names a fixed folder of the yard, and a tree without `mir/`. An integrator mirrors before every build: `mirror core ~/Developer/work/stx_build/trees/core`.

`mirror --main <commit>` publishes the parents. It takes `git archive <commit> mir` from the integrator tree given by `--tree` (default: the git top level of the current directory), refusing a commit that is not an ancestor of `origin/main` as that tree has fetched it, and unpacks it on the host into `~/mir/main.new/` as a job of `slot --measure`, writes the commit into `MAIN`, and renames the tree over `~/mir/main/`. Holding both slots, it runs while no build runs, so no build sees a half-written or absent `main/`. It is the only writer of `~/mir/main/`; MIR.Boot's integrator runs it when `main` advances.

### run-on

```text
~/mir/bin/run-on <host> <program> [--data-root <dir>] [--data <path>]... [--env NAME=VALUE]... [inputs...] [-- arguments...]
```

`run-on` runs one program on a host that can execute it, as a job of `slot` (called outside one, it re-executes itself under `slot`, passing `MIR_KEEP` and `TMPDIR` through `MIR_PASS`). It stages a fresh directory named by the program's SHA-256 holding the program, each input under its base name, `data/` with each `--data` file at its path relative to `--data-root` (default: the working directory; a relative `--data` path is relative to the data root, an absolute one must lie inside it), and `tmp/`, empty. It runs the program there, with that directory as its working directory, the arguments verbatim, `MIR_TEST_DATA` naming `data/`, `MIR_TEST_TMP` naming `tmp/`, and each `--env NAME=VALUE` set; it passes the program's standard input, output and error through unchanged and exits with its status. Names of the program, inputs and data path components are limited to `[A-Za-z0-9._+-]` (not beginning with `.` or `-`) and must be distinct; `data` and `tmp` are taken. The directory is removed afterwards unless `MIR_KEEP=1`. A directory that already exists, from a concurrent run of the same program or a kept one, is refused. Run-on's own failures exit 125. A test of a manifest is run with its declared data as seedbuild delivers it: `--data-root ~/mir/<program>/src/mir/<program> --data <manifest-relative path>` for each `data` line.

| Host | Programs | How | Directory | Release file |
|---|---|---|---|---|
| `emu-aarch64` | AArch64 Linux | on the build host, `/usr/bin/qemu-aarch64` with `QEMU_LD_PREFIX=~/mir/seed/sysroots/linux-arm64` | `${TMPDIR:-/tmp}/mir-run/<digest>` | none |
| `m4mini` | Mach-O | `ssh m4mini`, `scp -r` of the staged directory | `/tmp/mir-run/<digest>` | `~/mir/run/released-m4mini` |
| `raven-win` | Windows AArch64 | `ssh raven-win` (commands run in `cmd.exe`), `scp -r` of the staged directory | `%TEMP%\mir-run\<digest>` | `~/mir/run/released-raven-win` |
| `windows-x64` | Windows x86-64 | refused: no host is connected | — | — |

Emulated AArch64 runs are functional evidence only, never a measurement. A remote host is used only while its release file exists; MIR.Boot's integrator creates it when the owner releases that host to MIR and removes it when the owner withdraws it. On RAVEN a program without `.exe` is copied as `<name>.exe`, the variables are set with `set "NAME=VALUE"`, and arguments and `--env` words are limited to words that survive double quotes in `cmd.exe` unchanged: letters, digits, space and `_ . , : / = + @ - \`, not ending in `\`. On a remote host the exit status is the one ssh returns: the low eight bits of the program's, and 255 also for a failed connection.

### install.sh

```text
~/mir/boot/src/mir/boot/yard/install.sh
```

MIR.Boot's integrator runs it on the host as `fable`, from the mirrored tree. It creates `~/mir/` with `corpus/`, `bin/`, `run/` and `log/`, installs the tools into `~/mir/bin/` by rename (a running tool keeps its own copy), installs `/etc/systemd/system/mir.slice` with `sudo`, runs `sudo systemctl daemon-reload`, and removes the earlier user-level `~/.config/systemd/user/mir.slice`, refusing while that slice still holds tasks. It touches no other unit and starts nothing. It is idempotent.

## The pause protocol

Any of the owner's sessions may ask for a pause at any moment. MIR.Boot's integrator runs `ssh linux_build '~/mir/bin/pause'` at once, without finishing or checking anything first, and runs `resume` only when told. Every other integrator's jobs freeze or queue meanwhile; no one else runs `pause` or `resume`. A request from the owner's other sessions that conflicts with a pause goes to the Coordinator.

## Measurements

A measurement runs under `slot --measure` and therefore alone among MIR's jobs. AVX-512 is never used, in a build or in a measured program.

## The seed and compiling one file

The seed is installed at `~/mir/seed/` and described by `mir/boot/seed.lock`; its layout and wrappers are documented in `mir/boot/SEED.md`. The compiler is launched through the wrapper `~/mir/seed/bin/clang++`, which runs the seed with its own C++ library and an empty environment. `seed.lock` states, per target, the exact compile words in its `compile <target> <word>...` records and the exact link words in its `link <target> <word>...` records (`x86_64-linux`, `aarch64-linux`, and the macOS and Windows targets), with sysroot and resource directory spelled out; a command takes the words of its target from there and nothing from the environment. Programs are built by `seedbuild` (`mir/boot/MANIFEST.md`); one file is compiled by hand under `slot` with the compile words of the target and the MIR dialect's flags:

```sh
mirror core ~/Developer/work/stx_build/trees/core
ssh linux_build 'cd ~/mir/core/out && ~/mir/bin/slot -- ~/mir/seed/bin/clang++ <words of "compile x86_64-linux" in seed.lock> -std=c++20 -fno-exceptions -fno-rtti -fno-threadsafe-statics -nostdinc -nostdinc++ -ffp-contract=off -fno-fast-math -fvisibility=hidden -Wall -Wextra -Werror -ffile-prefix-map=$HOME/mir/core/src=/mir -I ~/mir/core/src/mir/core/include -c ~/mir/core/src/mir/core/src/<file>.cpp -o <file>.o'
```

The single quotes make `~` and `$HOME` expand on the host. An AArch64 object takes the `compile aarch64-linux` words instead (a link adds the `link <target>` words), and an AArch64 program is then run with `~/mir/bin/run-on emu-aarch64 <program>`.

## Build host facts

- `/usr/gnemul/qemu-aarch64`, qemu-user's compiled-in default interpreter prefix, does not exist. A dynamically linked AArch64 program started through binfmt without `QEMU_LD_PREFIX` in its environment therefore cannot find its loader. `run-on emu-aarch64` and `seedbuild test` set `QEMU_LD_PREFIX`; a test that spawns an AArch64 child passes `QEMU_LD_PREFIX` through to it.
- The root device's I/O scheduler is `mq-deadline`; there is no BFQ and no `io.cost`, so no I/O weight applies.
- The root control group holds `system.slice`, `user.slice` (`cpu.weight` 100, holding the CI runners) and `mir.slice`.
- Linger is enabled for `fable`.
