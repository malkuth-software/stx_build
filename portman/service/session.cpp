// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception

#include "session.hpp"
#include "execution.hpp"
#include "protocol.hpp"
#include "transport.hpp"

#include "stxlib/channels.hpp"
#include "stxlib/clocks.hpp"
#include "stxlib/optional.hpp"
#include "stxlib/threads.hpp"

namespace portman {
namespace {

using stxlib::Byte;
using stxlib::Context;
using stxlib::Duration;
using stxlib::IntervalTime;
using stxlib::OperationResult;
using stxlib::Optional;
using stxlib::ScopedLock;
using stxlib::StopSignal;
using stxlib::Thread;
using stxlib::View;
using stxlib::WaitResult;
using stxlib::u32;
using stxlib::u64;
using stxlib::usize;
using stxlib::portman::Transport;

constexpr Duration ping_period = Duration::seconds(1);
constexpr Duration acknowledgement_limit = Duration::seconds(5);
constexpr Duration write_limit = Duration::seconds(15);

// One connection has three independent blocking operations. A worker owns
// the child, a reader feeds one decoder, and the writer alone touches the
// reply stream. The session owner admits jobs, decides deadlines, and waits
// on this exchange. Never run a pipe operation, cancel, or join under mutex.
enum class Link : stxlib::u8 { live, stopped, eof, malformed, lost, failed };

struct Task final {
    const Job& job;
    Context context;

    explicit Task(const Job& request) noexcept
        : job(request), context(IntervalTime::now().after(Duration::milliseconds(request.timeout_ms()))) {}
};

struct Exchange final {
    const Tools& tools;
    Transport& transport;
    stxlib::Mutex mutex{};
    stxlib::ConditionVariable changed{};

    // Under mutex. A single admission credit is taken on receipt of a
    // submission. Its return is the commitment of a terminal reply. The
    // next admission waits until the current physical write succeeds.
    Link link{Link::live};
    bool reserved{false};
    Optional<Frame> incoming{};
    Optional<Reply> outgoing{};
    // Borrowed from the Session until the worker publishes its outcome.
    Task* task{nullptr};
    Optional<Execution> outcome{};

    void end(const Link reason) noexcept {
        {
            ScopedLock lock(mutex);
            if (link == Link::live) link = reason;
        }
        changed.notify_all();
    }
};

// ---- Reader ----

bool input_free(const void* const context) noexcept {
    const Exchange& exchange = *static_cast<const Exchange*>(context);
    return exchange.link != Link::live || exchange.incoming.absent();
}

[[nodiscard]] bool deliver(Exchange& exchange, Frame&& frame) noexcept {
    if (frame.kind == Kind::stop) {
        exchange.end(Link::stopped);
        return false;
    }
    bool accepted = false;
    {
        ScopedLock lock(exchange.mutex);
        // The controller releases the slot or shuts down this connection.
        exchange.changed.wait(lock, &input_free, &exchange);
        if (exchange.link != Link::live) return false;
        const bool needs_idle = frame.kind == Kind::submit || frame.kind == Kind::statistics;
        if (exchange.reserved && needs_idle) {
            exchange.link = Link::malformed;
        } else {
            if (frame.kind == Kind::submit) exchange.reserved = true;
            exchange.incoming.set(static_cast<Frame&&>(frame));
            accepted = true;
        }
    }
    exchange.changed.notify_all();
    return accepted;
}

void read_requests(const StopSignal&, void* const context) noexcept {
    Exchange& exchange = *static_cast<Exchange*>(context);
    if (exchange.transport.bind_reader().failed()) {
        exchange.end(Link::failed);
        return;
    }
    Decoder decoder{};
    Byte bytes[16384]{};
    const stxlib::MutableView<Byte> buffer(bytes);
    for (;;) {
        const OperationResult<usize> received = exchange.transport.read(buffer);
        if (received.failed()) {
            exchange.end(Link::lost);
            return;
        }
        const usize count = *received.value();
        if (count == 0) {
            exchange.end(decoder.at_boundary() ? Link::eof : Link::malformed);
            return;
        }
        View<Byte> rest(bytes, count);
        while (!rest.empty()) {
            usize used = 0;
            const Step step = decoder.consume(rest, used);
            switch (step) {
            case Step::ready:
                if (!deliver(exchange, decoder.take())) return;
                break;
            case Step::more:
                break;
            case Step::exhausted:
                exchange.end(Link::failed);
                return;
            case Step::malformed:
            default:
                exchange.end(Link::malformed);
                return;
            }
            rest = rest.from(used);
        }
    }
}

// ---- Writer ----

bool has_output(const void* const context) noexcept {
    const Exchange& exchange = *static_cast<const Exchange*>(context);
    return exchange.link != Link::live || exchange.outgoing.present();
}

[[nodiscard]] bool write_parts(Transport& transport, const Reply& reply) noexcept {
    for (usize i = 0; i < Reply::parts; ++i) {
        const View<Byte> part = reply.part(i);
        if (!part.empty() && !transport.write(part)) return false;
    }
    return true;
}

void write_replies(const StopSignal&, void* const context) noexcept {
    Exchange& exchange = *static_cast<Exchange*>(context);
    if (exchange.transport.bind_writer().failed()) {
        exchange.end(Link::failed);
        return;
    }
    for (;;) {
        const Reply* reply = nullptr;
        {
            ScopedLock lock(exchange.mutex);
            exchange.changed.wait(lock, &has_output, &exchange);
            if (exchange.link != Link::live) return;
            // Sole remover. The producer never replaces an occupied slot.
            reply = exchange.outgoing.value();
        }
        if (!write_parts(exchange.transport, *reply)) {
            exchange.end(Link::lost);
            return;
        }
        Optional<Reply> retired{};
        {
            ScopedLock lock(exchange.mutex);
            retired.set(exchange.outgoing.take());
        }
        exchange.changed.notify_all();
        // Release large captured buffers outside the exchange lock.
        retired.reset();
    }
}

bool output_sent(const void* const context) noexcept {
    const Exchange& exchange = *static_cast<const Exchange*>(context);
    return exchange.link != Link::live || exchange.outgoing.absent();
}

[[nodiscard]] bool send(Exchange& exchange, Reply reply, const bool terminal, const Duration bound) noexcept {
    const IntervalTime deadline = IntervalTime::now().after(bound);
    ScopedLock lock(exchange.mutex);
    if (exchange.link != Link::live) return false;
    exchange.outgoing.set(static_cast<Reply&&>(reply));
    if (terminal) exchange.reserved = false;
    exchange.changed.notify_all();
    // The writer retires the slot only after the last byte reached the
    // pipe. On timeout the owner interrupts it before destroying the slot.
    const WaitResult result = exchange.changed.wait_until(lock, &output_sent, &exchange, deadline);
    if (result == WaitResult::timed_out) {
        exchange.link = Link::lost;
        exchange.changed.notify_all();
    }
    return exchange.link == Link::live;
}

// ---- Execution worker ----

bool has_task(const void* const context) noexcept {
    const Exchange& exchange = *static_cast<const Exchange*>(context);
    return exchange.link != Link::live || exchange.task != nullptr;
}

void execute_jobs(const StopSignal&, void* const context) noexcept {
    Exchange& exchange = *static_cast<Exchange*>(context);
    for (;;) {
        const Task* task = nullptr;
        {
            ScopedLock lock(exchange.mutex);
            exchange.changed.wait(lock, &has_task, &exchange);
            task = exchange.task;
            // Once accepted, a task must retire even on disconnect. The
            // controller cancels its context and waits for that retirement.
            if (task == nullptr) return;
        }
        Execution result = execute(exchange.tools, (*task).job, (*task).context);
        {
            ScopedLock lock(exchange.mutex);
            exchange.task = nullptr;
            exchange.outcome.set(static_cast<Execution&&>(result));
        }
        exchange.changed.notify_all();
    }
}

bool has_event(const void* const context) noexcept {
    const Exchange& exchange = *static_cast<const Exchange*>(context);
    return exchange.link != Link::live || exchange.incoming.present() || exchange.outcome.present();
}

bool has_outcome(const void* const context) noexcept {
    const Exchange& exchange = *static_cast<const Exchange*>(context);
    return exchange.outcome.present();
}

// ---- Single owner of admission, cancellation and terminal decisions ----

enum class Event : stxlib::u8 { ended, input, elapsed, finished };

class Session final {
public:
    explicit Session(Exchange& exchange) noexcept : exchange_(exchange) {}
    void run() noexcept;

private:
    [[nodiscard]] Event next(IntervalTime deadline) noexcept;
    [[nodiscard]] Frame receive() noexcept;
    [[nodiscard]] bool acknowledge(const Frame& frame) noexcept;
    [[nodiscard]] bool active(Task& task) noexcept;
    [[nodiscard]] bool submit(Frame&& frame) noexcept;
    [[nodiscard]] bool finish(Terminal terminal) noexcept;

    Exchange& exchange_;
    Counters counters_{};
    RequestId last_{};
    u64 sequence_{0};
    Optional<u64> outstanding_{};
    // A completed job can have one acknowledgement still in transit.
    // Its sequence can neither satisfy nor delay the next heartbeat.
    Optional<u64> retired_{};
};

Event Session::next(const IntervalTime deadline) noexcept {
    ScopedLock lock(exchange_.mutex);
    if (deadline.count_nanoseconds() == stxlib::i64_max) {
        exchange_.changed.wait(lock, &has_event, &exchange_);
    } else {
        const WaitResult result = exchange_.changed.wait_until(lock, &has_event, &exchange_, deadline);
        if (result == WaitResult::timed_out) return Event::elapsed;
    }
    if (exchange_.link != Link::live) return Event::ended;
    if (exchange_.outcome.present()) return Event::finished;
    return Event::input;
}

Frame Session::receive() noexcept {
    ScopedLock lock(exchange_.mutex);
    Frame frame = exchange_.incoming.take();
    exchange_.changed.notify_all();
    return frame;
}

bool Session::acknowledge(const Frame& frame) noexcept {
    const u64 received = frame.sequence();
    if (retired_.present() && received == *retired_.value()) {
        retired_.reset();
        return true;
    }
    if (outstanding_.absent() || received != *outstanding_.value()) {
        exchange_.end(Link::malformed);
        return false;
    }
    outstanding_.reset();
    return true;
}

bool Session::active(Task& task) noexcept {
    {
        ScopedLock lock(exchange_.mutex);
        if (exchange_.link != Link::live) return false;
        exchange_.task = &task;
    }
    exchange_.changed.notify_all();
    IntervalTime due = IntervalTime::now().after(ping_period);
    bool connected = true;
    bool cancelled = false;
    for (;;) {
        const Event event = next(due);
        if (event == Event::finished) break;
        if (event == Event::ended) {
            connected = false;
            break;
        }
        if (event == Event::input) {
            const Frame control = receive();
            if (control.kind == Kind::acknowledge) {
                const bool current = outstanding_.present() && control.sequence() == *outstanding_.value();
                if (!acknowledge(control)) {
                    connected = false;
                    break;
                }
                if (current) due = IntervalTime::now().after(ping_period);
                continue;
            }
            if (control.kind != Kind::cancel || control.id.value > last_.value) {
                exchange_.end(Link::malformed);
                connected = false;
                break;
            }
            if (control.id.value == last_.value && !cancelled && !task.context.done()) {
                task.context.cancel();
                cancelled = true;
            }
            // Late cancels cannot postpone a heartbeat indefinitely.
            if (IntervalTime::now() < due) continue;
        }
        if (outstanding_.present() || sequence_ == stxlib::u64_max) {
            exchange_.end(Link::lost);
            connected = false;
            break;
        }
        ++sequence_;
        outstanding_.set(sequence_);
        if (!send(exchange_, Reply::ping(sequence_), false, acknowledgement_limit)) {
            connected = false;
            break;
        }
        due = IntervalTime::now().after(acknowledgement_limit);
    }

    if (!connected) task.context.cancel();
    Optional<Execution> settled{};
    {
        ScopedLock lock(exchange_.mutex);
        // The worker has the job deadline plus bounded group cleanup.
        // Its publication releases the last borrow of this stack task.
        exchange_.changed.wait(lock, &has_outcome, &exchange_);
        settled.set(exchange_.outcome.take());
    }
    if (!connected) return false;
    Execution& answer = *settled.value();
    if (answer.launched()) ++counters_.launches;
    Terminal terminal = static_cast<Execution&&>(answer).take_terminal();
    const Tag tag = terminal.tag();
    const bool broken = tag == Tag::failed && terminal.code() == static_cast<u32>(Reason::wait);
    if (broken) {
        static_cast<void>(finish(static_cast<Terminal&&>(terminal)));
        exchange_.end(Link::failed);
        return false;
    }
    // Execution errors and a deadline already observed by the worker remain
    // visible. Cancellation preempts a child result only until publication.
    if (cancelled && (tag == Tag::exited || tag == Tag::signalled)) return finish(Terminal::cancelled());
    return finish(static_cast<Terminal&&>(terminal));
}

bool Session::finish(Terminal terminal) noexcept {
    // One terminal at most per positive, strictly increasing ID. Every
    // counter is bounded by the number of submissions, hence by u64_max.
    if (outstanding_.present()) retired_.set(outstanding_.take());
    const Tag tag = terminal.tag();
    Reply reply = Reply::complete(last_, static_cast<Terminal&&>(terminal));
    if (!send(exchange_, static_cast<Reply&&>(reply), true, write_limit)) return false;
    ++counters_.completions;
    switch (tag) {
    case Tag::refused:
        ++counters_.refusals;
        break;
    case Tag::timed_out:
        ++counters_.timeouts;
        break;
    case Tag::cancelled:
        ++counters_.cancellations;
        break;
    default:
        break;
    }
    return true;
}

bool Session::submit(Frame&& frame) noexcept {
    if (frame.id.value <= last_.value) {
        exchange_.end(Link::malformed);
        return false;
    }
    last_ = frame.id;
    ++counters_.submissions;
    OperationResult<Job> decoded = static_cast<Frame&&>(frame).job();
    if (decoded.failed()) {
        const Reason reason = static_cast<Reason>((*decoded.error()).code());
        if (reason == Reason::memory) return finish(Terminal::failed(reason));
        return finish(Terminal::refused(reason));
    }
    Task task(*decoded.value());
    if (!send(exchange_, Reply::accepted(last_), false, acknowledgement_limit)) return false;
    return active(task);
}

void Session::run() noexcept {
    constexpr IntervalTime idle = IntervalTime::from_nanoseconds(stxlib::i64_max);
    while (next(idle) == Event::input) {
        Frame frame = receive();
        switch (frame.kind) {
        case Kind::submit:
            if (!submit(static_cast<Frame&&>(frame))) return;
            break;
        case Kind::statistics:
            if (!send(exchange_, Reply::counters(counters_), false, write_limit)) return;
            break;
        case Kind::acknowledge:
            // A ping and a terminal may be in flight together.
            if (!acknowledge(frame)) return;
            break;
        case Kind::cancel:
            if (frame.id.value <= last_.value) break;
            [[fallthrough]];
        default:
            exchange_.end(Link::malformed);
            return;
        }
    }
}

[[nodiscard]] Exit status(const Exchange& exchange) noexcept {
    switch (exchange.link) {
    case Link::stopped:
        return Exit::success;
    case Link::eof:
        if (exchange.reserved) return Exit::disconnected;
        return Exit::success;
    case Link::malformed:
        return Exit::protocol;
    case Link::lost:
        return Exit::disconnected;
    default:
        return Exit::service;
    }
}

[[nodiscard]] bool start(Thread& thread, Thread::Entry entry, Exchange& exchange) noexcept {
    OperationResult<Thread> started = Thread::start(entry, &exchange);
    if (started.failed()) return false;
    thread = static_cast<OperationResult<Thread>&&>(started).take_value();
    return true;
}

} // namespace

Exit serve(const Tools& tools, Transport& transport) noexcept {
    Exchange exchange{tools, transport};
    Thread worker{};
    Thread writer{};
    Thread reader{};
    const bool ready = start(worker, &execute_jobs, exchange) && start(writer, &write_replies, exchange) &&
                       start(reader, &read_requests, exchange);
    if (ready) {
        Session session(exchange);
        session.run();
    }
    exchange.end(Link::failed);
    transport.interrupt();
    static_cast<void>(reader.join());
    static_cast<void>(writer.join());
    static_cast<void>(worker.join());
    return status(exchange);
}

} // namespace portman
