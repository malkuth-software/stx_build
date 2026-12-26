// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
#pragma once

namespace stxlib::portman {
class Transport;
}

namespace portman {

class Tools;

enum class Exit : int {
    success = 0,
    invocation = 2,
    protocol = 3,
    disconnected = 4,
    service = 5,
};

// Serve one private connection. Both arguments stay at their original
// addresses. All activity, including outstanding child cleanup, ends
// before return. The transport is spent on every path.
[[nodiscard]] Exit serve(const Tools& tools, stxlib::portman::Transport& transport) noexcept;

} // namespace portman
