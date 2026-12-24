// MIR.Core module 9, `thread`: the parking lot, Lock, Once and WorkerGroup.

#include "mir/core/thread.hpp"

namespace mir::core {

static_assert(is_power_of_two(parking_buckets), "the bucket is the hash's low bits");

namespace {

// ---- The parking lot -----------------------------------------------------

// Waiter states, written by the waker and read by the waiter.
constexpr u32 waiter_queued = 0;   // in its bucket's queue
constexpr u32 waiter_chosen = 1;   // dequeued by a waker, which has yet to unpark it
constexpr u32 waiter_released = 2; // the waker's unpark has returned: the node is the waiter's again

// One waiting thread, on that thread's stack for the length of its wait.
// `word`, `previous` and `next` are read and written only under the
// bucket's lock while the node is queued; after a waker dequeues it, the
// waker alone reads it until it stores waiter_released, and from then on the
// waiter alone.
struct WaitNode {
    const Atomic<u32>* word;
    WaitNode* previous;
    WaitNode* next;
    os::Parker parker;
    Atomic<u32> state;
};

// A spin word (0 free, 1 held) and the FIFO of the bucket's waiters, on a
// cache line of its own. The spin lock is held only for a few pointer
// writes and never across a call that blocks.
struct alignas(64) Bucket {
    Atomic<u32> spin;
    WaitNode* head;
    WaitNode* tail;
};

// The table, zero (all buckets free and empty) by constant initialization.
Bucket buckets[parking_buckets] = {};

// The longest backoff, in loads of the spin word between attempts.
constexpr u32 bucket_backoff_limit = 1024;

[[nodiscard]] Bucket& bucket_of(const Atomic<u32>& word) {
    u64 address = static_cast<u64>(reinterpret_cast<uptr>(&word));
    u64 index = table_hash_u64(address) & static_cast<u64>(parking_buckets - 1);
    return buckets[index];
}

// Test-and-test-and-set with exponential backoff. The parking lot cannot
// park on itself, so a contended bucket is waited for by spinning: each
// round reads the word a doubling number of times (to bucket_backoff_limit)
// before the next exchange attempt. No pause instruction is available
// without inline assembly, which the dialect does not admit; the reads are
// the pause.
void bucket_lock(Bucket& bucket) {
    u32 backoff = 1;
    while (true) {
        if (bucket.spin.load(MemoryOrder::relaxed) == 0) {
            u32 expected = 0;
            if (bucket.spin.compare_exchange(expected, 1, MemoryOrder::acquire, MemoryOrder::relaxed)) {
                return;
            }
        }
        for (u32 i = 0; i < backoff; ++i) {
            if (bucket.spin.load(MemoryOrder::relaxed) == 0) {
                break;
            }
        }
        if (backoff < bucket_backoff_limit) {
            backoff = backoff * 2;
        }
    }
}

void bucket_unlock(Bucket& bucket) {
    bucket.spin.store(0, MemoryOrder::release);
}

// Under the bucket's lock.
void enqueue(Bucket& bucket, WaitNode& node) {
    node.previous = bucket.tail;
    node.next = nullptr;
    if (bucket.tail != nullptr) {
        (*bucket.tail).next = &node;
    } else {
        bucket.head = &node;
    }
    bucket.tail = &node;
}

// Under the bucket's lock.
void dequeue(Bucket& bucket, WaitNode& node) {
    if (node.previous != nullptr) {
        (*node.previous).next = node.next;
    } else {
        bucket.head = node.next;
    }
    if (node.next != nullptr) {
        (*node.next).previous = node.previous;
    } else {
        bucket.tail = node.previous;
    }
    node.previous = nullptr;
    node.next = nullptr;
}

// Dequeues up to `limit` waiters on `word` in queue order and returns them
// chained through `next`, each marked waiter_chosen. Under the bucket's lock.
[[nodiscard]] WaitNode* choose(Bucket& bucket, const Atomic<u32>& word, u32 limit) {
    WaitNode* chosen_head = nullptr;
    WaitNode* chosen_tail = nullptr;
    u32 chosen = 0;
    WaitNode* node = bucket.head;
    while (node != nullptr && chosen < limit) {
        WaitNode* following = (*node).next;
        if ((*node).word == &word) {
            dequeue(bucket, *node);
            (*node).state.store(waiter_chosen, MemoryOrder::relaxed);
            if (chosen_tail != nullptr) {
                (*chosen_tail).next = node;
            } else {
                chosen_head = node;
            }
            chosen_tail = node;
            chosen = chosen + 1;
        }
        node = following;
    }
    return chosen_head;
}

// Unparks every chosen waiter, after the bucket's lock is released (collect,
// then signal: no unpark happens under the spin lock).
//
// Why the parker outlives the unpark: a waiter leaves wait (and its node,
// parker included, goes out of scope) only after it loads waiter_released
// with acquire. This function stores waiter_released with release only
// after os::unpark has returned, and it reads `next` before that store. So
// every access to a node, its parker included, happens before the waiter
// destroys it, and nothing touches the node after the store.
void release_chosen(WaitNode* chosen) {
    WaitNode* node = chosen;
    while (node != nullptr) {
        WaitNode* following = (*node).next;
        os::unpark((*node).parker);
        (*node).state.store(waiter_released, MemoryOrder::release);
        node = following;
    }
}

void wake(const Atomic<u32>& word, u32 limit) {
    Bucket& bucket = bucket_of(word);
    bucket_lock(bucket);
    WaitNode* chosen = choose(bucket, word, limit);
    bucket_unlock(bucket);
    release_chosen(chosen);
}

} // namespace

void wait(const Atomic<u32>& word, u32 expected) {
    Bucket& bucket = bucket_of(word);
    WaitNode node = {};
    node.word = &word;
    node.state.store(waiter_queued, MemoryOrder::relaxed);
    if (os::parker_init(node.parker) != Status::ok) {
        trap(Fault::system, MIR_SITE);
    }
    bucket_lock(bucket);
    // Relaxed is enough: every waker stores to the word before it takes this
    // bucket's lock (thread.hpp's rule). If the waker's critical section
    // comes first, its store happens before this load through the lock's
    // release and acquire, so the load sees the new value; if this one comes
    // first, the waker finds the node in the queue.
    if (word.load(MemoryOrder::relaxed) != expected) {
        bucket_unlock(bucket);
        os::parker_destroy(node.parker);
        return;
    }
    enqueue(bucket, node);
    bucket_unlock(bucket);
    // Queued: park until a waker has chosen this node and its unpark has
    // returned. While the node is chosen but not released, the unpark is
    // coming or already consumed, so the waiter must not park again: it
    // spins on the state for the few instructions left in the waker's
    // unpark.
    while (true) {
        u32 state = node.state.load(MemoryOrder::acquire);
        if (state == waiter_released) {
            break;
        }
        if (state == waiter_queued) {
            os::park(node.parker);
        }
    }
    os::parker_destroy(node.parker);
}

void wake_one(const Atomic<u32>& word) {
    wake(word, 1);
}

void wake_all(const Atomic<u32>& word) {
    wake(word, 0xffffffffU);
}

// ---- Lock ----------------------------------------------------------------

namespace {

// Rounds of reading the word before a contended lock parks: about the cost
// of a short critical section, counted, not timed.
constexpr u32 lock_spin_rounds = 100;

constexpr u32 lock_free = 0;
constexpr u32 lock_held = 1;
constexpr u32 lock_contended = 2;

} // namespace

void Lock::lock() {
    u32 expected = lock_free;
    if (word.compare_exchange(expected, lock_held, MemoryOrder::acquire, MemoryOrder::relaxed)) {
        return;
    }
    for (u32 round = 0; round < lock_spin_rounds; ++round) {
        u32 seen = word.load(MemoryOrder::relaxed);
        if (seen == lock_contended) {
            break;
        }
        if (seen == lock_free) {
            expected = lock_free;
            if (word.compare_exchange(expected, lock_held, MemoryOrder::acquire, MemoryOrder::relaxed)) {
                return;
            }
        }
    }
    // Marked contended from here on, so the holder's unlock wakes a waiter.
    // Taking the lock this way leaves it at 2 even when no one else waits,
    // which costs the next unlock one wake_one and nothing else.
    while (word.exchange(lock_contended, MemoryOrder::acquire) != lock_free) {
        wait(word, lock_contended);
    }
}

bool Lock::try_lock() {
    u32 expected = lock_free;
    return word.compare_exchange(expected, lock_held, MemoryOrder::acquire, MemoryOrder::relaxed);
}

void Lock::unlock() {
    u32 previous = word.exchange(lock_free, MemoryOrder::release);
    require(previous != lock_free, MIR_SITE);
    if (previous == lock_contended) {
        wake_one(word);
    }
}

void run_locked(Lock& lock, LockedBody body, void* context) {
    lock.lock();
    body(context);
    lock.unlock();
}

// ---- Once ----------------------------------------------------------------

namespace {

constexpr u32 once_not_started = 0;
constexpr u32 once_running = 1;
constexpr u32 once_done = 2;

} // namespace

void run_once(Once& once, OnceInitializer initializer, void* context) {
    if (once.word.load(MemoryOrder::acquire) == once_done) {
        return;
    }
    u32 expected = once_not_started;
    if (once.word.compare_exchange(expected, once_running, MemoryOrder::acquire, MemoryOrder::acquire)) {
        initializer(context);
        once.word.store(once_done, MemoryOrder::release);
        wake_all(once.word);
        return;
    }
    while (once.word.load(MemoryOrder::acquire) != once_done) {
        wait(once.word, once_running);
    }
}

// ---- WorkerGroup ---------------------------------------------------------

namespace {

// A worker's context is the address of its slot in WorkerGroup::starts; the
// slot holds the group's address, and the slot's index is the worker
// number. The start record therefore needs no storage beyond the published
// array, and the group must not move while its workers run.
void worker_entry(void* context) {
    void** slot = static_cast<void**>(context);
    WorkerGroup* group = static_cast<WorkerGroup*>(*slot);
    u32 worker = static_cast<u32>(slot - (*group).starts);
    (*group).function((*group).context, worker);
}

void make_empty(WorkerGroup& group) {
    group.count = 0;
    group.function = nullptr;
    group.context = nullptr;
}

} // namespace

Status WorkerGroup::start(u32 workers, WorkerFunction worker_function, void* worker_context, usize stack_bytes) {
    if (workers == 0 || workers > worker_group_limit || count != 0) {
        return Status::invalid;
    }
    function = worker_function;
    context = worker_context;
    for (u32 i = 0; i < workers; ++i) {
        starts[i] = this;
    }
    for (u32 i = 0; i < workers; ++i) {
        Result<os::Thread> started = os::thread_start(worker_entry, &starts[i], stack_bytes);
        if (started.status != Status::ok) {
            for (u32 k = 0; k < i; ++k) {
                Status joined = os::thread_join(threads[k]);
                if (joined != Status::ok) {
                    trap(Fault::system, MIR_SITE);
                }
            }
            make_empty(*this);
            return started.status;
        }
        threads[i] = started.value;
    }
    count = workers;
    return Status::ok;
}

Status WorkerGroup::join() {
    if (count == 0) {
        return Status::invalid;
    }
    Status first_failure = Status::ok;
    for (u32 i = 0; i < count; ++i) {
        Status joined = os::thread_join(threads[i]);
        if (joined != Status::ok && first_failure == Status::ok) {
            first_failure = joined;
        }
    }
    make_empty(*this);
    return first_failure;
}

} // namespace mir::core
