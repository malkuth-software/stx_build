// MIR.Core module 9, `thread`: tests of the parking lot, Lock, Once and
// WorkerGroup on real threads.
//
// Classes of fault covered: a lost or misdirected wake (a waiter woken by a
// store and a wake; a wait on a word that already differs; FIFO order on
// one word; two words in one bucket not waking each other), broken mutual
// exclusion (eight threads, a million additions each, to a plain counter),
// a Once run more than once or observed before its effects, and
// WorkerGroup's numbering and its refusals before any thread starts.
//
// Every test that waits is bounded by a watchdog thread that traps after
// watchdog_seconds, measured with os::monotonic_ns, so a lost wake fails the
// run instead of hanging it; no clock value reaches an output. Where a test
// needs a thread to have reached its wait, it gives the thread settle_ns
// after the thread announces itself: a thread slower than that makes the
// test fail, never pass wrongly.

#include "mir/core/test.hpp"
#include "mir/core/thread.hpp"

namespace mir::core {
namespace {

constexpr u64 nanoseconds_per_second = 1000000000ULL;
constexpr u64 watchdog_seconds = 30;
constexpr u64 settle_ns = 50000000ULL; // 50 ms

// ---- Watchdog and pacing -------------------------------------------------

struct Watchdog {
    Atomic<u32> done;
    u64 deadline_ns;
    os::Thread thread;
};

void watchdog_body(void* context) {
    Watchdog* dog = static_cast<Watchdog*>(context);
    while (true) {
        // Many cheap reads of the flag between clock reads.
        for (u32 i = 0; i < 100000; ++i) {
            if ((*dog).done.load(MemoryOrder::acquire) != 0) {
                return;
            }
        }
        if (os::monotonic_ns() > (*dog).deadline_ns) {
            trap(Fault::invariant, MIR_SITE);
        }
    }
}

[[nodiscard]] bool watchdog_start(Test& test, Watchdog& dog) {
    dog.done.store(0, MemoryOrder::relaxed);
    dog.deadline_ns = os::monotonic_ns() + watchdog_seconds * nanoseconds_per_second;
    Result<os::Thread> started = os::thread_start(watchdog_body, &dog, 0);
    MIR_CHECK(test, started.status == Status::ok);
    dog.thread = started.value;
    return started.status == Status::ok;
}

void watchdog_stop(Test& test, Watchdog& dog) {
    dog.done.store(1, MemoryOrder::release);
    MIR_CHECK(test, os::thread_join(dog.thread) == Status::ok);
}

// Spins until `flag` holds `value`; the watchdog bounds it.
void await_value(const Atomic<u32>& flag, u32 value) {
    while (flag.load(MemoryOrder::acquire) != value) {
    }
}

void settle() {
    u64 start = os::monotonic_ns();
    while (os::monotonic_ns() - start < settle_ns) {
    }
}

// ---- Lock ----------------------------------------------------------------

constexpr u32 lock_threads = 8;
constexpr u32 lock_additions = 1000000;

struct Counted {
    Lock lock;
    u64 total; // guarded by `lock`
};

void add_one(void* context) {
    Counted* counted = static_cast<Counted*>(context);
    (*counted).total = (*counted).total + 1;
}

void add_under_lock(void* context) {
    Counted* counted = static_cast<Counted*>(context);
    for (u32 i = 0; i < lock_additions; ++i) {
        run_locked((*counted).lock, add_one, counted);
    }
}

struct LockedProbe {
    Lock* lock;
    bool refused;
};

// Inside run_locked: the lock refuses a second taker.
void probe_lock_held(void* context) {
    LockedProbe* probe = static_cast<LockedProbe*>(context);
    (*probe).refused = !(*(*probe).lock).try_lock();
}

void test_lock_exclusion(Test& test) {
    Watchdog dog = {};
    if (!watchdog_start(test, dog)) {
        return;
    }
    Counted counted = {{{0}}, 0};
    os::Thread threads[lock_threads];
    u32 started = 0;
    for (u32 i = 0; i < lock_threads; ++i) {
        Result<os::Thread> made = os::thread_start(add_under_lock, &counted, 0);
        MIR_CHECK(test, made.status == Status::ok);
        if (made.status != Status::ok) {
            break;
        }
        threads[i] = made.value;
        started = started + 1;
    }
    for (u32 i = 0; i < started; ++i) {
        MIR_CHECK(test, os::thread_join(threads[i]) == Status::ok);
    }
    MIR_CHECK(test, started == lock_threads);
    MIR_CHECK(test, counted.total == static_cast<u64>(started) * lock_additions);
    MIR_CHECK(test, counted.lock.word.load(MemoryOrder::relaxed) == 0);
    watchdog_stop(test, dog);
}

void test_try_lock(Test& test) {
    Lock lock = {{0}};
    MIR_CHECK(test, lock.try_lock());
    MIR_CHECK(test, !lock.try_lock());
    lock.unlock();
    lock.lock();
    MIR_CHECK(test, !lock.try_lock());
    lock.unlock();
    LockedProbe probe = {&lock, false};
    run_locked(lock, probe_lock_held, &probe);
    MIR_CHECK(test, probe.refused);
    MIR_CHECK(test, lock.try_lock());
    lock.unlock();
    MIR_CHECK(test, lock.word.load(MemoryOrder::relaxed) == 0);
}

// ---- Once ----------------------------------------------------------------

constexpr u32 once_threads = 8;

struct OnceRace {
    Once once;
    Atomic<u32> runs;       // initializer calls
    u32 value;              // written by the initializer only
    Atomic<u32> ready;      // threads at the start line
    u32 seen[once_threads]; // the value each thread read after run_once
};

struct OnceRunner {
    OnceRace* race;
    u32 index;
};

void once_initializer(void* context) {
    OnceRace* race = static_cast<OnceRace*>(context);
    (void)(*race).runs.fetch_add(1, MemoryOrder::relaxed);
    // Long enough for the other racers to arrive and wait.
    settle();
    (*race).value = 42;
}

void once_body(void* context) {
    OnceRunner* runner = static_cast<OnceRunner*>(context);
    OnceRace* race = (*runner).race;
    (void)(*race).ready.fetch_add(1, MemoryOrder::acquire_release);
    await_value((*race).ready, once_threads);
    run_once((*race).once, once_initializer, race);
    (*race).seen[(*runner).index] = (*race).value;
}

void test_run_once(Test& test) {
    Watchdog dog = {};
    if (!watchdog_start(test, dog)) {
        return;
    }
    OnceRace race = {};
    OnceRunner runners[once_threads];
    os::Thread threads[once_threads];
    u32 started = 0;
    for (u32 i = 0; i < once_threads; ++i) {
        runners[i].race = &race;
        runners[i].index = i;
        race.seen[i] = 0;
        Result<os::Thread> made = os::thread_start(once_body, &runners[i], 0);
        MIR_CHECK(test, made.status == Status::ok);
        if (made.status != Status::ok) {
            break;
        }
        threads[i] = made.value;
        started = started + 1;
    }
    // A failed start leaves the others waiting at the start line: fill it.
    while (race.ready.load(MemoryOrder::acquire) < started) {
    }
    if (started != once_threads) {
        race.ready.store(once_threads, MemoryOrder::release);
    }
    for (u32 i = 0; i < started; ++i) {
        MIR_CHECK(test, os::thread_join(threads[i]) == Status::ok);
    }
    MIR_CHECK(test, race.runs.load(MemoryOrder::relaxed) == 1);
    for (u32 i = 0; i < started; ++i) {
        MIR_CHECK(test, race.seen[i] == 42);
    }
    // Done: a later call does not run it.
    run_once(race.once, once_initializer, &race);
    MIR_CHECK(test, race.runs.load(MemoryOrder::relaxed) == 1);
    MIR_CHECK(test, race.once.word.load(MemoryOrder::relaxed) == 2);
    watchdog_stop(test, dog);
}

// ---- The parking lot -----------------------------------------------------

// One waiter: announces itself, waits while `word` is 0, and records the
// order in which it returned.
struct Waiter {
    const Atomic<u32>* word;
    Atomic<u32> arrived;
    Atomic<u32> done;
    Atomic<u32>* returned; // shared counter of returns, or null
    u32 position;          // this waiter's return position, written before `done`
};

void waiter_body(void* context) {
    Waiter* waiter = static_cast<Waiter*>(context);
    (*waiter).arrived.store(1, MemoryOrder::release);
    while ((*(*waiter).word).load(MemoryOrder::acquire) == 0) {
        wait(*(*waiter).word, 0);
    }
    if ((*waiter).returned != nullptr) {
        (*waiter).position = (*(*waiter).returned).fetch_add(1, MemoryOrder::acquire_release);
    }
    (*waiter).done.store(1, MemoryOrder::release);
}


[[nodiscard]] Waiter waiter_on(const Atomic<u32>& word, Atomic<u32>* returned) {
    Waiter waiter = {&word, {0}, {0}, returned, 0};
    return waiter;
}

// Starts `waiter` and gives it time to reach its wait.
[[nodiscard]] bool start_waiter(Test& test, Waiter& waiter, os::Thread& thread) {
    Result<os::Thread> made = os::thread_start(waiter_body, &waiter, 0);
    MIR_CHECK(test, made.status == Status::ok);
    if (made.status != Status::ok) {
        return false;
    }
    thread = made.value;
    await_value(waiter.arrived, 1);
    settle();
    return true;
}

void test_wait_woken_by_store(Test& test) {
    Watchdog dog = {};
    if (!watchdog_start(test, dog)) {
        return;
    }
    Atomic<u32> word = {0};
    Waiter waiter = waiter_on(word, nullptr);
    os::Thread thread = {0};
    if (start_waiter(test, waiter, thread)) {
        MIR_CHECK(test, waiter.done.load(MemoryOrder::acquire) == 0);
        word.store(1, MemoryOrder::release);
        wake_one(word);
        MIR_CHECK(test, os::thread_join(thread) == Status::ok);
        MIR_CHECK(test, waiter.done.load(MemoryOrder::acquire) == 1);
    }
    watchdog_stop(test, dog);
}

void test_wait_on_changed_word(Test& test) {
    Watchdog dog = {};
    if (!watchdog_start(test, dog)) {
        return;
    }
    // Wakes with no waiter are lost and return at once.
    Atomic<u32> word = {0};
    wake_one(word);
    wake_all(word);
    // The word already differs from `expected`: no block, whatever wakes
    // came before.
    word.store(1, MemoryOrder::release);
    wait(word, 0);
    wait(word, 2);
    MIR_CHECK(test, word.load(MemoryOrder::relaxed) == 1);
    watchdog_stop(test, dog);
}

constexpr u32 fifo_waiters = 3;

void test_wake_order(Test& test) {
    Watchdog dog = {};
    if (!watchdog_start(test, dog)) {
        return;
    }
    Atomic<u32> word = {0};
    Atomic<u32> returned = {0};
    Waiter waiters[fifo_waiters] = {waiter_on(word, &returned), waiter_on(word, &returned), waiter_on(word, &returned)};
    os::Thread threads[fifo_waiters];
    u32 started = 0;
    for (u32 i = 0; i < fifo_waiters; ++i) {
        if (!start_waiter(test, waiters[i], threads[i])) {
            break;
        }
        started = started + 1;
    }
    // Enqueued 0, 1, 2 (each had settle_ns before the next started); the
    // word changes once, then one wake at a time, each awaited.
    word.store(1, MemoryOrder::release);
    for (u32 k = 0; k < started; ++k) {
        wake_one(word);
        await_value(returned, k + 1);
    }
    for (u32 i = 0; i < started; ++i) {
        MIR_CHECK(test, os::thread_join(threads[i]) == Status::ok);
        MIR_CHECK(test, waiters[i].position == i);
    }
    MIR_CHECK(test, started == fifo_waiters);
    watchdog_stop(test, dog);
}

// Words for the collision test: more words than buckets, so two share one.
Atomic<u32> collision_words[parking_buckets + 1] = {};

// The bucket of a word, by thread.hpp's stated formulation.
[[nodiscard]] u64 bucket_index(const Atomic<u32>& word) {
    u64 address = static_cast<u64>(reinterpret_cast<uptr>(&word));
    return table_hash_u64(address) & static_cast<u64>(parking_buckets - 1);
}

void test_bucket_collision(Test& test) {
    // Two words in one bucket, found by search (one exists by pigeonhole).
    u32 first = 0;
    u32 second = 0;
    bool found = false;
    for (u32 i = 0; i <= parking_buckets && !found; ++i) {
        for (u32 j = i + 1; j <= parking_buckets && !found; ++j) {
            if (bucket_index(collision_words[i]) == bucket_index(collision_words[j])) {
                first = i;
                second = j;
                found = true;
            }
        }
    }
    MIR_CHECK(test, found);
    if (!found) {
        return;
    }
    Watchdog dog = {};
    if (!watchdog_start(test, dog)) {
        return;
    }
    Atomic<u32>& a = collision_words[first];
    Atomic<u32>& b = collision_words[second];
    a.store(0, MemoryOrder::relaxed);
    b.store(0, MemoryOrder::relaxed);
    Waiter on_a = waiter_on(a, nullptr);
    Waiter on_b = waiter_on(b, nullptr);
    os::Thread thread_a = {0};
    os::Thread thread_b = {0};
    bool started_a = start_waiter(test, on_a, thread_a);
    bool started_b = started_a && start_waiter(test, on_b, thread_b);
    if (started_b) {
        // Waking b wakes b's waiter only.
        b.store(1, MemoryOrder::release);
        wake_one(b);
        await_value(on_b.done, 1);
        MIR_CHECK(test, os::thread_join(thread_b) == Status::ok);
        wake_all(b);
        settle();
        MIR_CHECK(test, on_a.done.load(MemoryOrder::acquire) == 0);
    }
    if (started_a) {
        a.store(1, MemoryOrder::release);
        wake_all(a);
        MIR_CHECK(test, os::thread_join(thread_a) == Status::ok);
        MIR_CHECK(test, on_a.done.load(MemoryOrder::acquire) == 1);
    }
    watchdog_stop(test, dog);
}

// ---- WorkerGroup ---------------------------------------------------------

// Each worker writes its number plus one into its own slot.
void record_worker(void* context, u32 worker) {
    u32* slots = static_cast<u32*>(context);
    slots[worker] = worker + 1;
}

void test_worker_group(Test& test) {
    Watchdog dog = {};
    if (!watchdog_start(test, dog)) {
        return;
    }
    u32 processors = minimum(os::processor_count(), worker_group_limit);
    const u32 counts[] = {1, processors};
    for (const u32 count : counts) {
        u32 slots[worker_group_limit];
        for (u32 i = 0; i < worker_group_limit; ++i) {
            slots[i] = 0;
        }
        WorkerGroup group = {};
        MIR_CHECK(test, group.start(count, record_worker, slots, 0) == Status::ok);
        MIR_CHECK(test, group.count == count);
        MIR_CHECK(test, group.join() == Status::ok);
        MIR_CHECK(test, group.count == 0);
        bool numbered = true;
        for (u32 i = 0; i < worker_group_limit; ++i) {
            u32 expected = 0;
            if (i < count) {
                expected = i + 1;
            }
            numbered = numbered && slots[i] == expected;
        }
        MIR_CHECK(test, numbered);
    }
    watchdog_stop(test, dog);
}

void test_worker_group_refusals(Test& test) {
    u32 slots[worker_group_limit];
    for (u32 i = 0; i < worker_group_limit; ++i) {
        slots[i] = 0;
    }
    WorkerGroup group = {};
    // Refused before any thread starts: no slot is written.
    MIR_CHECK(test, group.start(0, record_worker, slots, 0) == Status::invalid);
    MIR_CHECK(test, group.start(worker_group_limit + 1, record_worker, slots, 0) == Status::invalid);
    MIR_CHECK(test, group.count == 0);
    MIR_CHECK(test, group.join() == Status::invalid);
    bool untouched = true;
    for (u32 i = 0; i < worker_group_limit; ++i) {
        untouched = untouched && slots[i] == 0;
    }
    MIR_CHECK(test, untouched);
    // A started group refuses a second start until joined.
    MIR_CHECK(test, group.start(1, record_worker, slots, 0) == Status::ok);
    MIR_CHECK(test, group.start(1, record_worker, slots, 0) == Status::invalid);
    MIR_CHECK(test, group.join() == Status::ok);
    MIR_CHECK(test, slots[0] == 1);
}

const TestCase thread_cases[] = {
    {"thread_lock_exclusion", test_lock_exclusion},
    {"thread_try_lock", test_try_lock},
    {"thread_run_once", test_run_once},
    {"thread_wait_woken_by_store", test_wait_woken_by_store},
    {"thread_wait_on_changed_word", test_wait_on_changed_word},
    {"thread_wake_order", test_wake_order},
    {"thread_bucket_collision", test_bucket_collision},
    {"thread_worker_group", test_worker_group},
    {"thread_worker_group_refusals", test_worker_group_refusals},
};

} // namespace

extern const Span<const TestCase> thread_tests = {thread_cases, sizeof(thread_cases) / sizeof(thread_cases[0])};

} // namespace mir::core
