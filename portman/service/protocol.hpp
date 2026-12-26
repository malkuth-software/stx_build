// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
#pragma once

#include "stxlib/buffer.hpp"
#include "stxlib/optional.hpp"
#include "stxlib/path.hpp"
#include "stxlib/result.hpp"
#include "stxlib/types.hpp"
#include "stxlib/view.hpp"

namespace portman {

inline constexpr stxlib::usize header_bytes = 16;
inline constexpr stxlib::usize submit_limit = 16U * 1024U * 1024U;
inline constexpr stxlib::usize word_limit = 1024U * 1024U;
inline constexpr stxlib::usize stream_limit = 32U * 1024U * 1024U;
inline constexpr stxlib::u32 entry_limit = 16384;
inline constexpr stxlib::u32 timeout_limit_ms = 3600000;
inline constexpr stxlib::u32 inherit_environment = stxlib::u32_max;

struct RequestId final {
    stxlib::u64 value{0};
};

enum class Kind : stxlib::u16 {
    submit = 1, cancel = 2, stop = 3, acknowledge = 4, statistics = 5,
    accepted = 128, complete = 129, ping = 130, counters = 131
};
enum class Tool : stxlib::u32 {
    clang = 0, clangxx = 1, clang_cl = 2, clang_cpp = 3, llc = 4, ld_lld = 5
};
enum class Tag : stxlib::u32 {
    exited = 0, signalled = 1, refused = 2, cancelled = 3, timed_out = 4, failed = 5
};
enum class Reason : stxlib::u32 {
    malformed = 1, limit = 2, encoding = 3, directory = 4, environment = 5,
    tool = 6, deadline = 7, memory = 8, launch = 9, io = 10, wait = 11,
    cancelled = 12, timed_out = 13, internal = 14
};

struct Counters final {
    stxlib::u64 submissions{0};
    stxlib::u64 launches{0};
    stxlib::u64 completions{0};
    stxlib::u64 cancellations{0};
    stxlib::u64 timeouts{0};
    stxlib::u64 refusals{0};
};

// Check the host's absolute spelling without resolving components or rewriting bytes.
[[nodiscard]] bool absolute_directory(stxlib::PathText path) noexcept;

// Own the submission and its table of counted words. No borrow survives a
// move or destruction. A move transfers both allocations and empties the source.
class Job final {
public:
    Job(const Job&) = delete;
    Job& operator=(const Job&) = delete;
    Job(Job&& other) noexcept;
    Job& operator=(Job&&) = delete;

    [[nodiscard]] Tool tool() const noexcept { return tool_; }
    [[nodiscard]] stxlib::u32 timeout_ms() const noexcept { return timeout_ms_; }
    [[nodiscard]] stxlib::PathText directory() const& noexcept { return directory_; }
    stxlib::PathText directory() const&& = delete;
    [[nodiscard]] stxlib::View<stxlib::PathText> arguments() const& noexcept { return arguments_; }
    stxlib::View<stxlib::PathText> arguments() const&& = delete;
    // Null means inherit. A present, zero-length view means an empty environment.
    [[nodiscard]] const stxlib::View<stxlib::PathText>* environment() const& noexcept {
        return environment_.value();
    }
    const stxlib::View<stxlib::PathText>* environment() const&& = delete;
    [[nodiscard]] stxlib::View<stxlib::Byte> input() const& noexcept { return input_; }
    stxlib::View<stxlib::Byte> input() const&& = delete;

private:
    friend class Frame;
    Job() noexcept = default;

    stxlib::Buffer<stxlib::Byte> bytes_{};
    stxlib::Buffer<stxlib::PathText> words_{};
    Tool tool_{Tool::clang};
    stxlib::u32 timeout_ms_{0};
    stxlib::PathText directory_{};
    stxlib::View<stxlib::PathText> arguments_{};
    stxlib::Optional<stxlib::View<stxlib::PathText>> environment_{};
    stxlib::View<stxlib::Byte> input_{};
};

class Frame final {
public:
    Frame(const Frame&) = delete;
    Frame& operator=(const Frame&) = delete;
    Frame(Frame&&) noexcept = default;
    Frame& operator=(Frame&&) = delete;

    const Kind kind;
    const RequestId id;
    // Returns zero outside an acknowledgement. Zero is not a valid sequence.
    [[nodiscard]] stxlib::u64 sequence() const noexcept;
    // Consume a submit exactly once. A failed result's ErrorRecord::code()
    // encodes Reason. Unvalidated payload bytes never reach the executor.
    [[nodiscard]] stxlib::OperationResult<Job> job() && noexcept;

private:
    friend class Decoder;
    Frame(Kind operation, RequestId request, stxlib::Buffer<stxlib::Byte>&& payload) noexcept;
    stxlib::Buffer<stxlib::Byte> payload_{};
};

enum class Step : stxlib::u8 { more, ready, malformed, exhausted };

// Incremental input. A fatal framing or allocation failure ends the session.
// A framed but invalid submission instead yields a failed Frame::job().
// The session enforces strictly increasing submit IDs, admission and cancellation.
class Decoder final {
public:
    Decoder() noexcept = default;
    Decoder(const Decoder&) = delete;
    Decoder& operator=(const Decoder&) = delete;

    // Read at most one frame. Set consumed on every return. No retained
    // borrow. The caller's input and consumed must be disjoint.
    [[nodiscard]] Step consume(stxlib::View<stxlib::Byte> input, stxlib::usize& consumed) noexcept;
    [[nodiscard]] bool at_boundary() const noexcept { return filled_ == 0; }
    // Requires ready. Give the payload to its new owner and start the next header.
    [[nodiscard]] Frame take() noexcept;

private:
    [[nodiscard]] Step advance(stxlib::View<stxlib::Byte> input, stxlib::usize& consumed) noexcept;
    Step step_{Step::more};
    stxlib::Byte header_[header_bytes]{};
    stxlib::usize filled_{0};
    stxlib::Buffer<stxlib::Byte> payload_{};
};

class Terminal final {
public:
    Terminal(const Terminal&) = delete;
    Terminal& operator=(const Terminal&) = delete;
    Terminal(Terminal&& other) noexcept;
    Terminal& operator=(Terminal&&) = delete;
    ~Terminal();

    // Each stream is a separate owner. Above stream_limit the result is
    // failed(limit) and neither buffer is taken.
    [[nodiscard]] static Terminal exited(stxlib::u32 code, stxlib::Buffer<stxlib::Byte>&& output,
                                         stxlib::Buffer<stxlib::Byte>&& error) noexcept;
    [[nodiscard]] static Terminal signalled(stxlib::u32 code, stxlib::Buffer<stxlib::Byte>&& output,
                                            stxlib::Buffer<stxlib::Byte>&& error) noexcept;
    [[nodiscard]] static Terminal refused(Reason reason) noexcept;
    [[nodiscard]] static Terminal cancelled() noexcept;
    [[nodiscard]] static Terminal timed_out() noexcept;
    [[nodiscard]] static Terminal failed(Reason reason) noexcept;

    [[nodiscard]] Tag tag() const noexcept { return tag_; }
    [[nodiscard]] stxlib::u32 code() const noexcept;
    // Borrow until this result is moved or destroyed. Empty on a service error.
    [[nodiscard]] stxlib::View<stxlib::Byte> output() const& noexcept;
    stxlib::View<stxlib::Byte> output() const&& = delete;
    [[nodiscard]] stxlib::View<stxlib::Byte> error() const& noexcept;
    stxlib::View<stxlib::Byte> error() const&& = delete;

private:
    struct Finished final {
        stxlib::u32 code;
        stxlib::Buffer<stxlib::Byte> output;
        stxlib::Buffer<stxlib::Byte> error;
    };
    union State {
        Finished finished;
        Reason reason;
        explicit State(Finished&& result) noexcept;
        explicit State(Reason failure) noexcept;
        ~State() {}
    };

    Terminal(Tag tag, Finished&& result) noexcept;
    Terminal(Tag tag, Reason reason) noexcept;
    [[nodiscard]] bool finished() const noexcept;

    Tag tag_;
    State state_;
};

// An owning scatter-write. Send parts 0 through 3 once, in order, skipping
// empty parts. Views expire when the reply moves or dies. A completion
// takes the terminal's buffers directly, without a second output-sized copy.
class Reply final {
public:
    static constexpr stxlib::usize parts = 4;
    Reply(const Reply&) = delete;
    Reply& operator=(const Reply&) = delete;
    Reply(Reply&&) noexcept = default;
    Reply& operator=(Reply&&) = delete;

    [[nodiscard]] static Reply accepted(RequestId id) noexcept;
    [[nodiscard]] static Reply complete(RequestId id, Terminal&& terminal) noexcept;
    [[nodiscard]] static Reply ping(stxlib::u64 sequence) noexcept;
    [[nodiscard]] static Reply counters(const Counters& values) noexcept;
    [[nodiscard]] stxlib::View<stxlib::Byte> part(stxlib::usize index) const& noexcept;
    stxlib::View<stxlib::Byte> part(stxlib::usize index) const&& = delete;

private:
    Reply(Kind kind, RequestId id, stxlib::u32 payload_size) noexcept;

    stxlib::Byte prefix_[header_bytes + 6 * sizeof(stxlib::u64)]{};
    stxlib::usize prefix_size_{header_bytes};
    stxlib::Optional<Terminal> terminal_{};
    stxlib::Byte error_size_[4]{};
};

} // namespace portman
