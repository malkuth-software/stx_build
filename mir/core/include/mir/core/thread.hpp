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

#include "mir/core/memory.hpp"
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

// Runs body(context) with `lock` held, and releases it on every exit of
// `body`. MIR has no type with a constructor or destructor (amendment
// dialect-selfhost-positive-list), so a lock held across statements is held
// by this named call, never by a scope object and never by a bare lock and
// unlock pair in ordinary code. `body` must not take `lock` again.
using LockedBody = void (*)(void* context);
void run_locked(Lock& lock, LockedBody body, void* context);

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

// ---- Queues (moved here from containers by amendment core-2) --------------------------------------------------------------------

// Bounded rings in arena storage. Capacity a power of two (trap otherwise). The producer and the
// consumer indices live on separate 64-byte lines.
// Capacity is at most 2^31. The ring's storage is the arena's; the queue
// record is shared by its threads by address (a copy is a different queue's
// indices over the same slots) and lives as long as they use it. The indices
// count pushes and pops modulo 2^32.
template <typename T>
struct SpscQueue {
    T* slots;
    u32 mask;
    alignas(64) Atomic<u32> head;   // written by the consumer
    alignas(64) Atomic<u32> tail;   // written by the producer
    [[nodiscard]] Status push(const T& value);   // producer only; `limit` when full
    [[nodiscard]] Result<T> pop();               // consumer only; `missing` when empty
};
template <typename T> [[nodiscard]] SpscQueue<T> spsc_queue_in(Arena& arena, u32 capacity);

// Bounded; each slot carries a sequence number (Vyukov's bounded queue restricted to one consumer).
// A producer never waits for another thread: a full queue is `limit` at once.
// Capacity is at most 2^31. Ownership and sharing as SpscQueue. Slot p mod
// capacity holds sequence p when free for the push of number p, p + 1 once
// that push is published, and p + capacity once popped. A push claimed but not
// yet published makes the queue look full to the push a lap later and empty
// to the consumer; neither waits.
template <typename T>
struct MpscQueue {
    struct Slot { Atomic<u32> sequence; T value; };
    Slot* slots;
    u32 mask;
    alignas(64) Atomic<u32> tail;   // claimed by producers
    alignas(64) u32 head;           // the consumer's own
    [[nodiscard]] Status push(const T& value);   // any thread; `limit` when full
    [[nodiscard]] Result<T> pop();               // the consumer only; `missing` when empty or the next slot is not yet published
};
template <typename T> [[nodiscard]] MpscQueue<T> mpsc_queue_in(Arena& arena, u32 capacity);


// ---- Definitions: SpscQueue ----------------------------------------------------

// The producer owns `tail` and reads `head` with acquire, so a slot it reuses
// has been read by the consumer; it publishes a slot by storing `tail` with
// release. The consumer mirrors it.
template <typename T>
Status SpscQueue<T>::push(const T& value) {
    u32 position = tail.load(MemoryOrder::relaxed);
    u32 consumed = head.load(MemoryOrder::acquire);
    if (position - consumed > mask) {
        return Status::limit;
    }
    __builtin_memcpy(slots + (position & mask), &value, sizeof(T));
    tail.store(position + 1, MemoryOrder::release);
    return Status::ok;
}

template <typename T>
Result<T> SpscQueue<T>::pop() {
    u32 position = head.load(MemoryOrder::relaxed);
    u32 produced = tail.load(MemoryOrder::acquire);
    if (position == produced) {
        return failure<T>(Status::missing);
    }
    T value = {};
    __builtin_memcpy(&value, slots + (position & mask), sizeof(T));
    head.store(position + 1, MemoryOrder::release);
    return success(value);
}

template <typename T>
SpscQueue<T> spsc_queue_in(Arena& arena, u32 capacity) {
    require(is_power_of_two(capacity) && capacity <= 0x80000000u, MIR_SITE);
    T* slots = arena.take_array<T>(capacity);
    SpscQueue<T> queue = {slots, capacity - 1, {0}, {0}};
    return queue;
}

// ---- Definitions: MpscQueue ----------------------------------------------------

// The base's compare-exchange is the strong form; a weak one would only add
// spurious failures to the same retry.
template <typename T>
Status MpscQueue<T>::push(const T& value) {
    u32 position = tail.load(MemoryOrder::relaxed);
    for (;;) {
        Slot& slot = slots[position & mask];
        u32 sequence = slot.sequence.load(MemoryOrder::acquire);
        i32 difference = static_cast<i32>(sequence - position);
        if (difference == 0) {
            // On failure `position` receives the current tail.
            if (tail.compare_exchange(position, position + 1, MemoryOrder::relaxed, MemoryOrder::relaxed)) {
                __builtin_memcpy(&slot.value, &value, sizeof(T));
                slot.sequence.store(position + 1, MemoryOrder::release);
                return Status::ok;
            }
        } else if (difference < 0) {
            return Status::limit;
        } else {
            position = tail.load(MemoryOrder::relaxed);
        }
    }
}

template <typename T>
Result<T> MpscQueue<T>::pop() {
    Slot& slot = slots[head & mask];
    u32 sequence = slot.sequence.load(MemoryOrder::acquire);
    if (sequence != head + 1) {
        return failure<T>(Status::missing);
    }
    T value = {};
    __builtin_memcpy(&value, &slot.value, sizeof(T));
    slot.sequence.store(head + mask + 1, MemoryOrder::release);
    head += 1;
    return success(value);
}

template <typename T>
MpscQueue<T> mpsc_queue_in(Arena& arena, u32 capacity) {
    using Slot = typename MpscQueue<T>::Slot;
    require(is_power_of_two(capacity) && capacity <= 0x80000000u, MIR_SITE);
    Slot* slots = arena.take_array<Slot>(capacity);
    for (u32 index = 0; index < capacity; index += 1) {
        Slot initial = {};
        initial.sequence.raw = index;
        __builtin_memcpy(slots + index, &initial, sizeof(Slot));
    }
    MpscQueue<T> queue = {slots, capacity - 1, {0}, 0};
    return queue;
}

} // namespace mir::core
