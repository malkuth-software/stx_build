// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
#pragma once

#include "stxlib/result.hpp"
#include "stxlib/unique.hpp"
#include "stxlib/view.hpp"

namespace stxlib::portman {

// Private to the compiler installation. The session owns this pair, binds
// each direction on its dedicated thread and joins both before destruction.
// Each call reports physical pipe progress. Interrupt is sticky and safe
// from any thread while the pair remains at its original address.
class Transport final {
public:
    [[nodiscard]] static OperationResult<Transport> claim() noexcept;
    Transport(const Transport&) = delete;
    Transport& operator=(const Transport&) = delete;
    Transport(Transport&&) noexcept = default;
    Transport& operator=(Transport&&) = delete;

    [[nodiscard]] OperationStatus bind_reader() noexcept;
    [[nodiscard]] OperationStatus bind_writer() noexcept;

    // Borrow for this call only. An empty destination is refused. On success
    // exactly the returned prefix was written, zero for end of stream.
    [[nodiscard]] OperationResult<usize> read(MutableView<Byte> destination) noexcept;
    // A failed write may have sent a prefix. The stream must then be abandoned.
    // The call consumes the view without retaining it.
    [[nodiscard]] bool write(View<Byte> source) noexcept;
    void interrupt() noexcept;

private:
    struct State;
    explicit Transport(Unique<State>&& state) noexcept;
    Unique<State> state_{};
};

} // namespace stxlib::portman
