#pragma once

// MIR.Core module 9, `thread`: the blocking vocabulary of MIR, built on the
// one blocking primitive os provides (os::Parker). A parking lot keyed by the
// address of a 32-bit word (wait, wake_one, wake_all); a one-word Lock that
// spins briefly and then parks; Once, a one-word initializer gate; and
// WorkerGroup, a fixed set of threads. Atomic<T> and MemoryOrder are in
// base.hpp.
//
// The parking lot: a word's bucket is table_hash_u64 of its address modulo
// parking_buckets. A bucket holds a spin lock and a FIFO of waiters, each
// waiter's node on its own stack. Rule for every waker: change the word
// first, then call wake_one or wake_all, which always take the bucket's
// lock; that ordering, with wait's test of the word under the same lock, is
// what makes a wake after a store never lost. Wakes on one word reach its
// waiters in the order they enqueued. Words that share a bucket share its
// lock and queue but never wake each other.

#include "mir/core/os.hpp"

namespace mir::core {

inline constexpr u32 parking_buckets = 256;
inline constexpr u32 worker_group_limit = 256;

// Blocks the calling thread while `word` holds `expected`; returns when woken or spuriously,
// so callers re-test their condition. The test of the word and the enqueue happen under the
// bucket's lock, so a wake that follows a store of a different value is never lost.
//
// Returns at once, without blocking, when `word` no longer holds `expected`
// at the test. Otherwise the caller is queued at the tail of the word's
// waiters and returns only after a wake_one or wake_all on the same word has
// chosen it (this implementation has no spurious return, but callers must
// not rely on that). `word` must stay alive until every waiter on it has
// returned. Calls nothing that waits; may be called from any thread.
void wait(const Atomic<u32>& word, u32 expected);

// Wakes the longest-waiting thread queued on `word`, if any. A wake with no
// waiter is lost: wakes are not counted, so a waiter re-tests the word.
void wake_one(const Atomic<u32>& word);

// Wakes every thread queued on `word` when the call takes the bucket lock,
// in queue order. Threads that enqueue after that are not woken by it.
void wake_all(const Atomic<u32>& word);

// 0 unlocked, 1 locked, 2 locked with possible waiters. Constant-initializable: Lock l = {{0}};
//
// Mutual exclusion with acquire on lock and release on unlock. Not recursive:
// a thread that locks a Lock it holds deadlocks. Unlock is called by the
// holder only. Not fair: a thread arriving while the lock is free may take it
// ahead of parked waiters. A Lock is not movable while any thread uses it.
struct Lock {
    Atomic<u32> word;
    void lock();
    [[nodiscard]] bool try_lock();
    void unlock();
};

// Holds `lock` for the life of the scope; the only way MIR code holds a Lock across statements.
// Locks in the constructor and unlocks in the destructor, on every exit of
// the scope. The Lock must outlive the LockHeld; declare the LockHeld after
// it. Never stored in an arena or a container.
class LockHeld {
public:
    explicit LockHeld(Lock& lock);
    ~LockHeld();
    LockHeld(const LockHeld&) = delete;
    LockHeld& operator=(const LockHeld&) = delete;
private:
    Lock& held;
};

// 0 not started, 1 running, 2 done. Constant-initializable: Once o = {{0}};
struct Once {
    Atomic<u32> word;
};
using OnceInitializer = void (*)(void* context);
// Runs initializer(context) exactly once across all callers of `once`; every caller returns
// after it has completed, with its effects visible (acquire on the done state).
//
// The first caller runs it on its own thread; later and concurrent callers
// block until it returns, and a caller arriving after it returned takes only
// one acquire load. The initializer must return (it cannot fail: it records
// any failure in its own context) and must not call run_once on the same
// Once, which would deadlock. Each caller's `initializer` and `context` are
// ignored except the winner's.
void run_once(Once& once, OnceInitializer initializer, void* context);

using WorkerFunction = void (*)(void* context, u32 worker);

// Owned by the thread that starts it, which alone calls start and join.
//
// A group is empty when zero-initialized (WorkerGroup g = {};), after join,
// and after a failed start; start requires an empty group. Every worker
// receives the same `context` and its own number; the group does not
// synchronize the workers with each other, and what they share through
// `context` is theirs to synchronize. Thread creation orders everything the
// starter wrote before start before each worker's first step; join orders
// every worker's writes before the starter's next step. The group must not
// move between start and join: each worker's start record (its slot in
// `starts`, holding the group's address, its index the worker number) points
// into it.
struct WorkerGroup {
    os::Thread threads[worker_group_limit];
    void* starts[worker_group_limit];   // reserved for the implementation's per-worker start records
    u32 count;
    WorkerFunction function;
    void* context;

    // Starts `count` (1..worker_group_limit) threads, worker numbers 0..count-1, each with
    // `stack_bytes` of stack. On failure the threads already started are joined and the
    // group is empty again.
    //
    // `invalid`, before any thread starts, for a count outside
    // 1..worker_group_limit or a group that is not empty; `limit` when the
    // system cannot start a thread.
    [[nodiscard]] Status start(u32 count, WorkerFunction function, void* context, usize stack_bytes);
    // Waits for every worker to return; the group is empty afterwards.
    //
    // `invalid` for an empty group. If a join fails, the others are still
    // joined and the first failure is returned.
    [[nodiscard]] Status join();
};

} // namespace mir::core
