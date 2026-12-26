// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
#pragma once

#include "protocol.hpp"

#include "stxlib/channels.hpp"
#include "stxlib/files.hpp"
#include "stxlib/path.hpp"
#include "stxlib/result.hpp"
#include "stxlib/text_view.hpp"

namespace portman {

class Execution;

// Six names in a trusted installation that remains stable for this session.
// A missing tool is a failure of the job selecting it, not of the other five.
class Tools final {
public:
    // Own the resolved names. On failure nothing escapes this call.
    [[nodiscard]] static stxlib::OperationResult<Tools> open(stxlib::TextView absolute_bin) noexcept;

    Tools(const Tools&) = delete;
    Tools& operator=(const Tools&) = delete;
    Tools(Tools&&) noexcept = default;
    Tools& operator=(Tools&&) = delete;

private:
    Tools() noexcept = default;
    static constexpr stxlib::usize count = 6;
    stxlib::Path programs_[count]{};
    stxlib::FileIdentity controller_{};

    friend Execution execute(const Tools&, const Job&, const stxlib::Context&) noexcept;
};

// Account a successful start even if the child later timed out or failed.
class Execution final {
public:
    Execution(const Execution&) = delete;
    Execution& operator=(const Execution&) = delete;
    Execution(Execution&&) noexcept = default;
    Execution& operator=(Execution&&) = delete;

    [[nodiscard]] bool launched() const noexcept { return launched_; }
    [[nodiscard]] Terminal take_terminal() && noexcept {
        Terminal result = static_cast<Terminal&&>(terminal_);
        return result;
    }

private:
    Execution(const bool launched, Terminal&& terminal) noexcept
        : launched_(launched), terminal_(static_cast<Terminal&&>(terminal)) {}

    bool launched_;
    Terminal terminal_;

    friend Execution execute(const Tools&, const Job&, const stxlib::Context&) noexcept;
};

// One synchronous attempt. Borrow the immutable tools and job until return.
// The session can cancel its live context from another thread. Its admission
// deadline and the job's execution limit both apply. Only this worker uses
// the Child. A wait failure requires session shutdown, never another attempt.
[[nodiscard]] Execution execute(const Tools& tools, const Job& job, const stxlib::Context& context) noexcept;

} // namespace portman
