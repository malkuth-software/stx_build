# Clang3 service

SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception

Run a resident controller for **one trusted client** over two private pipes. The controller keeps open its protocol endpoints, worker, tool lookup table and accounting. Each compilation gets a fresh compiler process. No previous command, source, object, environment or compiler result is reused. Keep a direct invocation for interactive jobs, non-UTF-8 arguments, descriptor passing or output that must arrive incrementally.

The client has the authority of the invoking user. A compiler can load plugins, access files and run other tools. The fixed alias table controls which entry point starts each job. It provides no sandbox. Keep the absolute tool directory and its contents stable throughout a session. The service refuses aliases that resolve to its own executable. It starts no network listener, daemon or shared socket.

## Build and test

Use a separate Portman source root prepared **with** the child-process fork. From the STX.Build root on a build worker, set the same absolute input paths as in the [compiler recipe](../README.md). Use an unused work prefix and coordinate build and test access through the worker's shared measurement lock. Set `BIN` to the absolute directory containing the compiler binaries under test. The STXlib source root must include both the [child-process patch](../forks/README.md) and the additive `src/hosted/portman` files.

```sh
python3 -B portman/forge.py prepare --kind portman --service \
  --archive "$LLVM_ARCHIVE" --stxlib "$STXLIB" --out "$WORK/service-source"
cmake -G Ninja -S portman/service -B "$WORK/service" \
  -DPORTMAN_STXLIB_ROOT="$WORK/service-source/stxlib" \
  -DCMAKE_CXX_COMPILER="$BIN/clang++" -DCMAKE_BUILD_TYPE=Release \
  -DSTXLIB_ALLOCATOR=stx_minmallocpp -DBUILD_TESTING=ON
cmake --build "$WORK/service" -j4
ctest --test-dir "$WORK/service" --output-on-failure --no-tests=error
```

Run the [client](../client/README.md) and the independent exchange tests against the actual compiler. The in-tree verifier acquires the measurement lock itself. Give it an absent output directory.

```sh
python3 -B portman/tests/service/verify.py --service "$WORK/service/clang3-service" \
  --bin "$BIN" --out "$WORK/service-check" --lock "$LOCK"
```

Repeat in another build tree with a matching compiler and sanitizer runtimes, `-DSTXLIB_ALLOCATOR=host` and `-DCMAKE_CXX_FLAGS="-O1 -g -fno-omit-frame-pointer -fsanitize=address,undefined -fno-sanitize-recover=all"`. Use a debug or custom configuration that preserves those flags. Exercise the child fork tests separately. The protocol and execution unit tests require no installed tool directory. Retain compiler and service identities separately in the results.

The build uses one static STXlib state per executable. The fork compiles the transport inside the boundary library, where it can use the same interruptible host calls as STXlib's blocking edge. Completion of a write here means all bytes have reached the pipe. No borrowed caller storage survives the write. The service leaves the allocator and target libraries of compiler outputs untouched.

## Invocation

```text
clang3-service --bin ABSOLUTE_TOOL_DIRECTORY
```

Supply an existing absolute POSIX path without parent segments or a Windows drive-rooted path with forward slashes. Use standard input for requests, standard output for protocol records and standard error for startup diagnostics. A child receives only its submitted input and separate output pipes. Give it the desired environment explicitly or allow it to inherit the server's environment. No shell parses the request.

| Exit | Session outcome |
|---|---|
| 0 | Explicit stop, or clean boundary EOF while idle |
| 2 | Invalid startup arguments or installation selection |
| 3 | Malformed or incomplete frame, bad control sequence or overlapping submissions |
| 4 | Disconnected client, active EOF, unanswered heartbeat or stalled write |
| 5 | A session resource or child cleanup failed |

The compiler's exit status belongs to the job reply. An ordinary compiler error leaves the session available for the next job.

## Wire version 1

Use unsigned integers in little-endian order. Every frame starts with the 16-byte sequence `payload_size:u32  version:u16  kind:u16  id:u64`. The size counts only the payload. Every counted string is a byte length `u32` followed by exactly that many bytes. Send neither padding nor terminators. The maximum submission is 16 MiB. Directory, argument and environment words are well-formed UTF-8 without NUL, each at most 1 MiB. Input and output streams contain arbitrary bytes.

| Kind | ID | Payload in order |
|---|---|---|
| 1 submit | Positive, strictly increasing | Four u32 fields for tool, timeout in ms, argument count and environment count. Then the counted directory, argument words, environment entries and counted stdin. |
| 2 cancel | Job | Empty |
| 3 stop | 0 | Empty |
| 4 acknowledge | 0 | The u64 ping sequence |
| 5 statistics | 0 | Empty, while idle |
| 128 accepted | Job | Empty |
| 129 complete | Job | u32 tag and u32 code. Tags 0 and 1 append counted stdout then counted stderr. |
| 130 ping | 0 | Positive monotone u64 sequence |
| 131 counters | 0 | Six u64 totals for submissions, launches, delivered completions, cancellations, timeouts and refusals |

Tools in index order from zero are `clang`, `clang++`, `clang-cl`, `clang-cpp`, `llc` and `ld.lld`. Windows installations use the matching executable suffix. Omit the program name from the argument vector. Supply at most 16,384 arguments and 16,384 environment entries. The environment count 0xffffffff selects inheritance with no entries. Zero selects a genuinely empty environment. Otherwise each entry is a counted NAME=value word with a nonempty name. Supply an absolute working directory. The operating system can refuse a request below the wire limits.

Use a job timeout of 1 to 3,600,000 milliseconds. A valid submission reserves one attempt. The controller emits acceptance before releasing that attempt to the worker. A refusal before launch still consumes the ID and receives a terminal without acceptance. Each captured stream is limited to 32 MiB. The largest completion payload is 64 MiB plus 16 bytes.

| Tag | Meaning of code |
|---|---|
| 0 | Compiler exit status |
| 1 | Terminating signal number |
| 2 | Refusal reason |
| 3 | Cancelled, reason 12 |
| 4 | Deadline expired, reason 13 |
| 5 | Service failure reason |

Reason numbers are 1 malformed, 2 limit, 3 encoding, 4 directory, 5 environment, 6 tool, 7 deadline field, 8 memory, 9 launch, 10 I/O, 11 wait, 12 cancellation, 13 timeout and 14 internal. A wait failure closes the session after its terminal. An invalid outer header or truncated frame closes the session without trying to recover framing.

## Progress and shutdown

Drain the complete reply before submitting more work or requesting counters. While a job runs, acknowledge every ping promptly. The first ping is due after one second and the next one second after acknowledgement. The acknowledgement window is five seconds. Only one ping may be outstanding on an active job. A completion can cross its acknowledgement. One late acknowledgement of a retired sequence is harmless and cannot satisfy a newer ping. A late cancellation never changes a settled result. A future cancellation or replayed submission ends the session.

The writer has five seconds to deliver acceptance or a heartbeat and fifteen seconds for a terminal or statistics frame. On loss of the client, the controller cancels the active context. The execution worker alone terminates the child group and reaps its leader. Forced cleanup has a separate five-second wait. Explicit stop or an input disconnect during execution abandons the answer. No failure causes a second launch. A failed or partial delivery says nothing about which compiler effects have already occurred.

The transport consumes synchronous local pipes on the pinned STXlib backend. POSIX cancellation uses a wake pipe and sole-reader and sole-writer ownership. Windows uses cancellable synchronous calls. Availability and behavior on each host require the corresponding platform tests. Use the [qualification records](https://github.com/malkuth-software/notes/tree/stx_build/results/portman) for tested configurations.
