# The MIR build yard

The build yard is the layout, the control group and the tools through which every program of MIR is built, tested and run on the build host. MIR.Boot owns it. This document is its contract for the integrators of the other programs; the tools themselves are in `mir/boot/yard/`.

## The build host and its rules

The build host is the owner's Intel NUC, reached from the laptop with `ssh linux_build` (user `fable`, non-interactive `sudo`): four cores and eight threads, 61 GiB of memory, x86-64 Linux, and AVX-512, which MIR must never use. Its eight logical processors are also pinned by two continuous-integration runner slots belonging to another project (CPUs `0,1,4,5` and `2,3,6,7`, 24 GiB each). These rules are absolute there:

- Never print or read a process's command line: no `ps` with arguments, no `/proc/*/cmdline`, no `systemctl status` on any `gf-*` unit. A runner's command line carries credentials.
- Stop only processes this program started.
- Touch nothing under `/srv/gf-cache`, `/srv/gf-mirror`, `/home/gfci`, `~/tapeout` or any `gf-*` unit, except to read.
- Compile nothing on the laptop.

The yard adds these:

- Every job of MIR on the host (compile, link, test, oracle run, measurement) runs through `~/mir/bin/slot`, and so inside `mir.slice`.
- No measurement runs beside a build: a measurement runs under `slot --measure`, which holds both build slots.
- Only MIR.Boot's integrator runs `pause` and `resume`.
- A program's `src/` is written only by `mirror`, from that program's integrator tree; its `out/` only by that program's builds.
- Nothing compares times across hosts. The laptop's clock drifts from the others by up to an hour; every copy compares content.

## Layout

`~/mir/` is `$MIR_YARD` (default `$HOME/mir`); every tool on the host derives its paths from `MIR_YARD`.

| Path | Holds | Written by |
|---|---|---|
| `~/mir/seed/` | the pinned seed: compiler, runtimes, sysroots, the wrappers in `seed/bin/`; read-only once written | MIR.Boot's seed module (`mir/boot/seed/install.sh`) |
| `~/mir/<program>/src/mir/` | a mirror of `mir/` in that program's integrator tree | `mirror` |
| `~/mir/<program>/src/MIRROR` | the mirrored head, below; absent while a mirror is incomplete | `mirror` |
| `~/mir/<program>/out/` | that program's build outputs | that program's builds, under `slot` |
| `~/mir/corpus/` | the pinned corpus and its oracle answers | MIR.Boot's corpus module |
| `~/mir/bin/` | `slot`, `pause`, `resume`, `run-on`, `mirror` | `mir/boot/yard/install.sh` |
| `~/mir/run/` | the slot queue (`queue.lock`, `queue.count`, `ticket.<n>`, `slot.0`, `slot.1`) and the release files `released-<host>` | `slot`; release files by MIR.Boot's integrator |
| `~/mir/log/slot.log` | one line per job | `slot` |
| `~/mir/log/pause.log` | one line per pause and resume | `pause`, `resume` |
| `~/.config/systemd/user/mir.slice` | the slice unit | `mir/boot/yard/install.sh` |

`<program>` is the program's lower-case name (`core`, `boot`, `order`, …); `seed`, `corpus`, `bin`, `run` and `log` are not program names. `MIRROR` holds three lines: `head <commit>` (the tree's `git rev-parse HEAD`), `uncommitted yes|no` (whether `mir/` in the tree had tracked changes or untracked files), and `laptop-utc <time> (laptop clock; …)`, the laptop's UTC time, which is not comparable with any other host's.

## mir.slice

All work of MIR on the host runs in the systemd user slice `mir.slice` of user `fable`'s manager (`user@1000.service`), whose control group is `/sys/fs/cgroup/user.slice/user-1000.slice/user@1000.service/mir.slice`. It has `CPUWeight=10`, `IOWeight=10`, `MemoryHigh=10G`, `MemoryMax=12G` and `TasksMax=4096`. Against a unit at the default weight of 100, MIR receives one eleventh of contended processor time and disk; there is no `AllowedCPUs`, so MIR still uses every idle processor. Above 10 GiB the slice is throttled and reclaimed; at 12 GiB the kernel kills inside the slice, never outside it. The ceiling is set so that the slice and the two runner slots (24 GiB each) fit in the host's 61 GiB together. Linger is enabled for `fable` (`loginctl enable-linger fable`), so the user manager and the slice outlive every ssh session.

## Tools

Every host tool reads `MIR_YARD` and defaults `XDG_RUNTIME_DIR` to `/run/user/<uid>`. Every failure exits non-zero with one line on standard error, prefixed by the tool's name, naming what failed and what it left behind.

### slot

```text
~/mir/bin/slot [--measure] [--] command...
```

`slot` admits jobs in exact arrival order to two build slots and runs each admitted command inside `mir.slice`. A build takes the lower free slot; `--measure` waits until it holds both, so a measurement never runs beside a build. A job behind the head of the queue waits even when a slot is free: order is strict, and a measurement at the head is never overtaken.

While the command runs, `MIR_SLOT` is `0`, `1` or `measure` and `MIR_JOBS` is `4` for a build slot and `8` for a measurement; a build sizes its parallelism by `MIR_JOBS`. The command runs as the transient scope `mir-slot-<ticket>.scope` under `mir.slice` (`systemd-run --user --scope`), in place: it keeps the caller's working directory, environment and standard streams, and slot exits with its status (128+n when it ends by signal n). Slot's own failures, before or around the command, exit 125. A command started under `slot` that calls `slot` again is refused with 125, since it would wait for a slot it holds; a tool that may run either way checks `MIR_SLOT`, as `run-on` does.

A signal to `slot` while its command runs sends `SIGTERM` to every process of the job's scope, a second one `SIGKILL`; slot releases the slot only when the job is gone. A signal while it queues withdraws its ticket. The kernel releases every lock of a holder that dies, so a killed `slot` never leaves a slot taken.

A job admitted while the slice is frozen holds its slot and starts at `resume`; a job already running freezes where it is.

Each job appends one line to `~/mir/log/slot.log`:

```text
ticket=<n> slot=<0|1|measure> start=<UTC> end=<UTC> status=<exit status> command=<first word>
```

The line names the command's first word only, never its arguments.

The queue is a ticket queue in `~/mir/run/`. A ticket is issued from `queue.count` under an exclusive `flock` on `queue.lock`; each waiter holds an exclusive lock on its own `ticket.<n>` until it is admitted, and waits on the lock of the nearest smaller ticket. A ticket is admitted when every smaller ticket has been served or its holder is dead, liveness being the ticket file's lock, never a reading of any process. The admitted ticket takes its slot locks (`slot.0`, `slot.1`), then removes its ticket file and releases its lock, which wakes its successor.

### pause and resume

```text
~/mir/bin/pause
~/mir/bin/resume
```

`pause` freezes `mir.slice` through the control-group freezer (`systemctl --user freeze mir.slice`, or else `1` written to the slice's `cgroup.freeze`), waits until the slice's `cgroup.events` reports `frozen 1`, records the event in `~/mir/log/pause.log` and prints `mir.slice frozen`. It starts the slice first if it is inactive, so a freeze also holds every job that arrives later. `resume` thaws it (`systemctl --user thaw mir.slice`, or else `0` written to every `cgroup.freeze` under the slice), waits until no control group under the slice reports `frozen 1`, records the event and prints `mir.slice thawed`. Both exit 0 on success and 1 on failure; both are idempotent. Neither lists, reads, signals or names any process. A frozen job keeps its memory and its slot.

### mirror

```text
mirror <program> <tree>
```

`mirror` runs on the laptop, from any checkout that contains `mir/boot/yard/mirror` (a copy is also installed as `~/mir/bin/mirror`). It copies `<tree>/mir/` to `linux_build:~/mir/<program>/src/mir/` with `rsync -rlpc --delete`: content is compared by checksum, never by time, nothing under `mir/` is excluded, and files the tree no longer has are deleted. It creates `src/` and `out/` on the host, removes `src/MIRROR` before the copy and writes it after. It refuses a program name that is not a lower-case word or that names a fixed folder of the yard, and a tree without `mir/`. It runs under `/bin/sh`, bash and zsh, with macOS openrsync and GNU rsync. `MIR_HOST_YARD` (default `mir`, relative to the host's home) names the yard on the host. Exit status 0 when the copy and `MIRROR` are complete, 1 otherwise.

A build always reads `~/mir/<program>/src/mir/`, so an integrator mirrors before every build: `mirror core ~/Developer/work/stx_build/trees/core`.

### run-on

```text
~/mir/bin/run-on <host> <program> [inputs...] [-- arguments...]
```

`run-on` runs on the build host and runs one program on a host that can execute it. It copies the program and its inputs into a fresh directory named by the program's SHA-256, runs the program there with that directory as its working directory and the arguments verbatim, passes its standard input, output and error through unchanged, and exits with its status. Inputs are regular files, found by the program under their base names; names are limited to `[A-Za-z0-9._+-]` and must be distinct. The directory is removed afterwards unless `MIR_KEEP=1`. A directory that already exists, from a concurrent run of the same program or a kept one, is refused. Run-on's own failures exit 125.

| Host | Programs | How | Directory | Release file |
|---|---|---|---|---|
| `emu-aarch64` | AArch64 Linux | on the build host, `/usr/bin/qemu-aarch64` with `QEMU_LD_PREFIX=~/mir/seed/sysroots/linux-arm64`, under `slot` (directly when already inside one) | `${TMPDIR:-/tmp}/mir-run/<digest>` | none |
| `m4mini` | Mach-O | `ssh m4mini`, `scp` | `/tmp/mir-run/<digest>` | `~/mir/run/released-m4mini` |
| `raven-win` | Windows AArch64 | `ssh raven-win` (commands run in `cmd.exe`), `scp` | `%TEMP%\mir-run\<digest>` | `~/mir/run/released-raven-win` |
| `windows-x64` | Windows x86-64 | refused: no host is connected | — | — |

Emulated AArch64 runs are functional evidence only, never a measurement. A remote host is used only while its release file exists; MIR.Boot's integrator creates it when the owner releases that host to MIR and removes it when the owner withdraws it. On RAVEN a program without `.exe` is copied as `<name>.exe`, and arguments are limited to words that survive double quotes in `cmd.exe` unchanged: letters, digits, space and `_ . , : / = + @ - \`, not ending in `\`. On a remote host the exit status is the one ssh returns: the low eight bits of the program's, and 255 also for a failed connection.

### install.sh

```text
~/mir/boot/src/mir/boot/yard/install.sh
```

MIR.Boot's integrator runs it on the host from the mirrored tree. It creates `~/mir/` with `corpus/`, `bin/`, `run/` and `log/`, installs the tools into `~/mir/bin/` by rename (a running tool keeps its own copy), installs `mir.slice` into `~/.config/systemd/user/` and runs `systemctl --user daemon-reload`. It touches no other unit and starts nothing. It is idempotent.

## The pause protocol

Any of the owner's sessions may ask for a pause at any moment. MIR.Boot's integrator runs `ssh linux_build '~/mir/bin/pause'` at once, without finishing or checking anything first, and runs `resume` only when told. Every other integrator's jobs freeze or queue meanwhile; no one else runs `pause` or `resume`. A request from the owner's other sessions that conflicts with a pause goes to the Coordinator.

## Measurements

A measurement runs under `slot --measure` and therefore alone among MIR's jobs. AVX-512 is never used, in a build or in a measured program.

## The seed and compiling before seedbuild

The seed is installed at `~/mir/seed/` and described by `mir/boot/seed.lock`; its layout and wrappers are documented in `mir/boot/SEED.md`. The compiler is launched through the wrapper `~/mir/seed/bin/clang++`, which runs the seed with its own C++ library and an empty environment. `seed.lock` states, per target, the exact compile words in its `compile <target> <word>...` records and the exact link words in its `link <target> <word>...` records (`x86_64-linux`, `aarch64-linux`, and the macOS and Windows targets), with sysroot and resource directory spelled out; a command takes the words of its target from there and nothing from the environment.

Until `seedbuild` exists, one file is compiled with the seed under `slot`, with the compile words of the target and the MIR dialect's flags:

```sh
mirror core ~/Developer/work/stx_build/trees/core
ssh linux_build 'cd ~/mir/core/out && ~/mir/bin/slot -- ~/mir/seed/bin/clang++ <words of "compile x86_64-linux" in seed.lock> -std=c++20 -fno-exceptions -fno-rtti -fno-threadsafe-statics -nostdinc -nostdinc++ -ffp-contract=off -fno-fast-math -fvisibility=hidden -Wall -Wextra -Werror -ffile-prefix-map=$HOME/mir/core/src=/mir -I ~/mir/core/src/mir/core/include -c ~/mir/core/src/mir/core/src/<file>.cpp -o <file>.o'
```

The single quotes make `~` and `$HOME` expand on the host. An AArch64 object takes the `compile aarch64-linux` words instead (a link adds the `link <target>` words), and an AArch64 program is then run with `~/mir/bin/run-on emu-aarch64 <program>`.
