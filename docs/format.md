# Price and input contract

## What a model can say

The instruction order is provided by the caller. An operation starts when its explicit inputs, control gate, memory requirements and start capacities permit. Starts never go backward. Independent work can overlap an earlier operation. All reads wait for earlier writes. Each store waits for prior memory accesses. This deliberately conservative memory order is not a hardware cache model. A branch holds later starts until its completion. The model never reports an actual speculative instruction or hardware misprediction.

A surviving call is a **drain** in this accounting contract. The current piece completes, the call takes its fixed charge, and the next piece starts with fresh service availability. This is the assumption that permits additive invocation prices. Inlining, tail-call conversion, cross-call overlap on a processor, alias changes, variable paths, recurrences, exceptions and state-dependent memory costs require different evidence. If a moved anchor changes the computation, encode the changed body and use the substitution interface. If the surrounding contract changes, re-encode the affected callers.

| Common ceiling | Arm64 | x86-64 |
|---|---:|---:|
| Integer or pointer values | 8 | 6 |
| Floating or 128-bit vector values | 8 | 4 |
| Total starts per tick | 2 | 4 |
| Memory starts per tick | 1 | 2 |
| Store starts per tick | 1 | 1 |
| Multiply or divide starts per tick | 1 | 1 |

Each input register that remains needed counts against the same budget as results. A last read frees its value before the new result is counted. An export stays live through the last gap. The peak and the values held **across the call** are separate observations. Unknown types spend the unresolved count. No spill penalty is silently added. Actual register aliasing, fixed operands and caller-save traffic require the backend. These are two architecture contracts with no per-CPU selection.

## stx.flow.1

A UTF-8 text file with ASCII identifiers. Blank lines and lines starting with # are ignored. Use decimal integers and spaces. IDs start at zero. The first line is `stx.flow.1`. Then repeat

```text
body LABEL CONTRACT EFFECT RESULT PARAMETERS
KIND BANK CHARGE [@CHILD] [INPUT ...]
end [OUTPUT]
```

- Labels use letters, numbers, underscore, period, dollar and hyphen. The body ID is its declaration ordinal. The label is descriptive.
- CONTRACT is a nonzero integer identifying a **user-verified** ABI, effect class, path and input context. High-bit identities are local to one image and cannot be compared across images. Effects are `independent` or `ordered`. A function with ordered effects cannot be bound as an independent call.
- Banks are `i` for integer or pointer, `v` for floating or vector, `u` for unresolved, and `-` for none. PARAMETERS is a run of banks or `-` for no parameters. Parameters receive the first value IDs. Each operation consumes one ID including a void result. Inputs must refer to earlier values. `_` is an immediate with no live range.
- OUTPUT is the returned value ID, omitted for a void body. Binding `@CHILD` requires an already defined callee and matching parameters. A bound site's own charge is the call overhead. The child's duration is added once. Use a separate body for each observed path, and keep an unresolved or recursive edge opaque.
- Ordinary kinds are `compute`, `mul`, `div`, `load`, `store`, `select` and `branch`. Charges are explicit. The inspector normally uses 1 for a transform or decision, 3 for a multiply, 12 for a divide, 8 for a load and 2 for a store. `marker` is a zero-charge structural event. `cut` is a zero-charge drain.
- `call` declares an independently movable modeled invocation. `fixed` and `opaque` are locked drains. `ordered` and `external` can move only across independent compute, multiply and select operations. They preserve memory, other calls, controls, divisions and markers. Every move must remain after all operands and before the first consumer.
- An `external` or `opaque` charge is the known component. The hidden cost remains an unknown additive term. It cancels for comparisons preserving the same invocations. A price containing unknowns is conditional. A lag edge that could skip unknown time or a body substitution with unknown internal terms is refused. A price never establishes language-level legality.

## Queries

Choose a root once in the library with `Program::select` or in the CLI with `query FILE ROOT`. The root's invocation multiplicities are computed in a reverse topological pass over the binding graph. The hot path never opens LLVM or replays a callee.

| Request | Meaning |
|---|---|
| `summary F` | Work classes, pressure, elapsed time and unknown count |
| `limits F I` | Inclusive first and last possible destination gaps for anchor I |
| `move F I G` | Move the same invocation to baseline gap G |
| `split F G D` | Insert a drain with duration D at G |
| `piece F G D` | Substitute an already priced between-call piece with the same interface |
| `retime F I D` | Change one positive duration to D, preserving the operation and constraints |
| `extend F I X` | Add X units to the current duration |
| `edge F I J X` | Require J to start after I finishes plus lag X, with I earlier than J |
| `replace F V` | Use the price of an equivalent, separately encoded body V |

A gap is numbered **before** an operation. Gap N follows the final site of an N-site body. Moving I to I or I+1 preserves the order. Queries do not compound. Re-encode a new baseline for interacting edits. A replacement compares immutable versions. A version which calls the old helper still invokes that old version.

The CSV ticker uses relative units. The balance is one unit per non-marker ordinary site plus the full fixed charges, minus the running finish. It rises when work fits under an already outstanding wait. It falls when a site adds more latency than its allowance. A zero-charge cut can drain without consuming an issue slot. The wait names the constraint that last advanced the launch date, with deterministic tie breaking. Drain wait, capacity wait, operand wait, memory ordering and control wait partition launch advances. Add local call charges, opaque charges and terminal wait to obtain elapsed time. Expanded work includes nested operations. Adding that work to elapsed time would double count it.

## The response to one change

Use `stx-priroda ticker FILE all` to read all traces from a single open image. The first column identifies the body. A numeric argument in place of `all` emits just that body with no extra column.

For a service with positive duration `D`, the ticker exposes two quantities in the local function. `hidden_extra` (H) is how much longer it can take before the finish moves. `recoverable` (R) is how much time could be saved even if that service took just one unit. The operation remains present. The resource and dependency rules stay unchanged. Zero-charge markers have no such response.

For a replacement duration `d` in the allowed positive range, the exact change in the modeled root is

```text
visits × max(−R, d − D − H)
```

The path through the result shifts by the duration change. All paths bypassing that result stay fixed. Their maximum explains why a reduction stops helping and an increase can initially be hidden. The stored information also handles a tie, where H and R can both be zero. Use signed arithmetic for the difference and check the product. The C++ price query checks the available headroom. For an unresolved service only the visible charge can be varied while the hidden term stays fixed. The rule applies to one change at a time.

## Storage

The version 3 image retains the tape and cached query geometry. It encodes IDs and slack as unsigned variable-length integers, stores a prior record reference for identical geometry, and retains each body contract and call bindings separately. It has a version, capacity checks and a transfer-damage checksum. The checksum provides no authentication. Read trusted inputs only. A malformed image or flow fails. Exclusive output creation refuses an existing file. A write failure can leave a partial output. A new file and an in-memory index are separate representations.

Limits are four million sites or parameters, sixteen million input occurrences, 262,144 bodies, a two MiB input line, 512 MiB for a flow or packed image, and one trillion ticks per site including any resolved child. Check these bounds when splitting large modules. Input numbers are model costs, not nanoseconds.
