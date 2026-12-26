// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception

#include "transport.hpp"

#include "hosted/io_blocking.hpp"
#include "stxlib/pipes.hpp"

namespace stxlib::portman {

// Use the same cancellable operations as BlockingEdge. A successful enqueue
// alone cannot tell the service that the client has accepted a reply.
struct Transport::State final {
    io::blocking::Call input{};
    io::blocking::Call output{};

    State() noexcept = default;
    State(const State&) = delete;
    State& operator=(const State&) = delete;

    ~State() {
        STXLIB_EARLY_EXIT_WHOLE("Both threads have joined or startup failed before either could run");
        io::blocking::close_handle(input);
        STXLIB_EARLY_EXIT_WHOLE("The writer has ended and has no outstanding borrow");
        io::blocking::close_handle(output);
        STXLIB_EARLY_EXIT_WHOLE("Only this destructor retains the input cancellation state");
        io::blocking::close(input);
        STXLIB_EARLY_EXIT_WHOLE("Only this destructor retains the output cancellation state");
        io::blocking::close(output);
    }
};

Transport::Transport(Unique<State>&& state) noexcept : state_(static_cast<Unique<State>&&>(state)) {}

OperationResult<Transport> Transport::claim() noexcept {
    OperationResult<Unique<State>> allocated = Unique<State>::make();
    if (allocated.failed()) return OperationResult<Transport>::failure(*allocated.error());
    Unique<State> owner = static_cast<OperationResult<Unique<State>>&&>(allocated).take_value();
    OperationResult<ProtocolStreams> opened = claim_protocol_streams();
    if (opened.failed()) return OperationResult<Transport>::failure(*opened.error());
    ProtocolStreams& streams = *opened.value();

    // The backend adopts the handle even when it cannot create a wake pipe.
    const i64 input = streams.input.release();
    STXLIB_EARLY_EXIT_WHOLE("Unpublished handles are owned by this setup operation");
    const OperationStatus readied = io::blocking::open((*owner).input, input);
    if (readied.failed()) return OperationResult<Transport>::failure(*readied.error());
    const i64 output = streams.output.release();
    STXLIB_EARLY_EXIT_WHOLE("The pair cannot be observed until both directions are ready");
    const OperationStatus prepared = io::blocking::open((*owner).output, output);
    if (prepared.failed()) return OperationResult<Transport>::failure(*prepared.error());
    Transport pair(static_cast<Unique<State>&&>(owner));
    return OperationResult<Transport>::success(static_cast<Transport&&>(pair));
}

OperationStatus Transport::bind_reader() noexcept {
    STXLIB_EARLY_EXIT_WHOLE("Only the reading thread binds this call");
    const OperationStatus bound = io::blocking::bind_thread((*state_).input);
    return bound;
}

OperationStatus Transport::bind_writer() noexcept {
    STXLIB_EARLY_EXIT_WHOLE("Only the writing thread binds this call");
    const OperationStatus bound = io::blocking::bind_thread((*state_).output);
    return bound;
}

OperationResult<usize> Transport::read(const MutableView<Byte> destination) noexcept {
    if (destination.count() == 0) {
        const ErrorRecord empty = ErrorRecord::make(ErrorKind::invalid_argument, "portman.read");
        return OperationResult<usize>::failure(empty);
    }
    STXLIB_EARLY_EXIT_WHOLE("No session lock is held and the caller owns the writable extent");
    const io::blocking::Step step = io::blocking::read((*state_).input, destination);
    if (step.kind == io::blocking::Step::Kind::ended) return OperationResult<usize>::success(0);
    if (step.kind == io::blocking::Step::Kind::bytes && step.count != 0 && step.count <= destination.count()) {
        return OperationResult<usize>::success(step.count);
    }
    const ErrorRecord failure = ErrorRecord::make(ErrorKind::io_failure, "portman.read");
    return OperationResult<usize>::failure(failure);
}

bool Transport::write(const View<Byte> source) noexcept {
    usize sent = 0;
    while (sent < source.count()) {
        const View<Byte> suffix(source.data() + sent, source.count() - sent);
        STXLIB_EARLY_EXIT_WHOLE("The writer owns this stream and holds no lock");
        const io::blocking::Step step = io::blocking::write((*state_).output, suffix);
        if (step.kind != io::blocking::Step::Kind::bytes || step.count == 0 || step.count > suffix.count()) {
            return false;
        }
        sent += step.count;
    }
    return true;
}

void Transport::interrupt() noexcept {
    STXLIB_EARLY_EXIT_WHOLE("The session has stopped admission and still owns both directions");
    io::blocking::cancel((*state_).input);
    STXLIB_EARLY_EXIT_WHOLE("The output thread still has a valid owner");
    io::blocking::cancel((*state_).output);
}

} // namespace stxlib::portman
