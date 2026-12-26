# STXlib child-process fork

Portman changes use Apache-2.0 WITH LLVM-exception. The [STXlib notice](STXlib-LICENSE.txt) applies to the retained STXlib material. Keep it with copies of that material, including compiled distributions.

The optional [children.patch](children.patch) supplies the resident controller's subprocess operations. Apply it only to a fresh copy of [STXlib 2707e803](https://github.com/malkuth-software/stxlib/tree/2707e8038d01bd3ae8883514b607f138d9996a8b), using [forge](../forge.py) with `prepare --kind portman --service`. Rebuild every object that includes the changed child header, including the controller and all consumers of the altered data layout. Keep the resulting runtime private to that installation.

The starting point was STXlib's R8 work by Malkuth Software, revisions `0929a66f23d5485f563a21b8c96d7856b71b9667`, `240e9e2ce3c0a73b2ba2985f176db5cacd84efb2` and `75a124fb5b98d5f9f76b4164ebd68813592e16e7`, based on `0b2c5d509663c618682bf92ae175ec827aecf1ff`. The patch contains the required source and test changes. It needs no access to these development branches. Its ten postimages include the public child API and generated vocabulary, the portable implementation, the two hosted adapters and their shared declarations, the test executable and the corresponding contracts and proof status.

## Ownership and cancellation

- One execution worker owns the child from launch through collection. Supply a fixed absolute tool path and the intended arguments, directory and environment. Keep the program's alias intact. Child input bytes are copied at launch into STXlib-owned storage.
- Request `own_group` and `capture_apart`. Call `read_outputs` once with separate limits and a bounded context before waiting. Each output has a blocking reader on the STXlib I/O loop. A dedicated STXlib thread writes directly through the same cancellable hosted calls. This avoids an extra queue and distinguishes physical completion of the write from acceptance into an intermediate stream. A child may close both outputs before reading any input.
- A child may also stop reading early. POSIX uses STXlib's existing broken-pipe policy, established when the I/O loop starts. Windows uses the pipe-end result of its hosted writer. The writer closes its handle and reports completion on an ordinary peer close. The compiler's actual exit status and diagnostics survive. Cancellation interrupts a blocked physical write, stops the readers and joins the threads before returning the borrowed storage.
- Continue checking the job's context until the process ends. A timed-out wait leaves the leader owned. On cancellation, terminate the group before reaping the child. A completed wait revokes group termination, including when POSIX reports ECHILD. Require exclusive ownership of reaping and an unchanged child-signal disposition. POSIX refuses grouped startup with automatic reaping. Windows attaches the suspended child to a job before resuming. Descendants that leave the group or job fall outside this authority.
- No result here establishes general isolation from an untrusted caller. Only trusted compiler clients may use the service. The ordinary compiler retains its native interactive streams.

## Verification on a build worker

Set `STX` to the prepared private STXlib root, `BIN` to the bootstrap tools and `OUT` to a fresh build directory. Observe the shared build lock.

```sh
cmake -S "$STX" -B "$OUT" -G Ninja \
  -DCMAKE_CXX_COMPILER="$BIN/clang++" -DCMAKE_BUILD_TYPE=Release \
  -DSTXLIB_TESTS=ON -DSTXLIB_STATE_SHARED=OFF \
  -DSTXLIB_ALLOCATOR=stx_minmallocpp -DSTXLIB_MANAGED_SAFEPOINTS=OFF
cmake --build "$OUT" --target stxlib_children_tests -j4
ctest --test-dir "$OUT" -R '^stxlib_children_tests$' --timeout 180 --output-on-failure --no-tests=error
```

Repeat in a separate tree with a compiler carrying its sanitizer runtime, `-DSTXLIB_ALLOCATOR=host` and `-DCMAKE_CXX_FLAGS="-fsanitize=address,undefined -fno-sanitize-recover=all -fno-omit-frame-pointer"`. Use one allocator option per configuration. Run Windows tests on Windows. The fixtures cover output-first saturation, early input and output closure, a blocked input writer, binary stream limits, explicit environments, working directories, concurrent launches and group cancellation before reap. Runtime evidence belongs in the project qualification records.
