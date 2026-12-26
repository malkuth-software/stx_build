// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
#include "protocol.hpp"

#include "stxlib/require.hpp"
#include "stxlib/search.hpp"
#include "stxlib/text.hpp"

namespace portman {
namespace {

using stxlib::Buffer;
using stxlib::Byte;
using stxlib::OperationResult;
using stxlib::Optional;
using stxlib::PathText;
using stxlib::TextView;
using stxlib::View;
using stxlib::u16;
using stxlib::u32;
using stxlib::u64;
using stxlib::usize;

constexpr u16 version = 1;

// The wire is little endian even on hosts which lay out integers differently.
// Callers establish widths before these unaligned reads and writes.
[[nodiscard]] u16 read16(const Byte* const bytes) noexcept {
    const u32 high = static_cast<u32>(bytes[1]) << 8U;
    const u16 value = static_cast<u16>(high | bytes[0]);
    return value;
}

[[nodiscard]] u32 read32(const Byte* const bytes) noexcept {
    const u32 high = static_cast<u32>(read16(bytes + 2)) << 16U;
    const u32 value = high | read16(bytes);
    return value;
}

[[nodiscard]] u64 read64(const Byte* const bytes) noexcept {
    const u64 high = static_cast<u64>(read32(bytes + 4)) << 32U;
    const u64 value = high | read32(bytes);
    return value;
}

void store16(Byte* const bytes, const u16 value) noexcept {
    bytes[0] = static_cast<Byte>(value);
    bytes[1] = static_cast<Byte>(value >> 8U);
}

void store32(Byte* const bytes, const u32 value) noexcept {
    store16(bytes, static_cast<u16>(value));
    store16(bytes + 2, static_cast<u16>(value >> 16U));
}

void store64(Byte* const bytes, const u64 value) noexcept {
    store32(bytes, static_cast<u32>(value));
    store32(bytes + 4, static_cast<u32>(value >> 32U));
}

[[nodiscard]] bool admits_header(const Byte* const header) noexcept {
    if (read16(header + 4) != version) return false;
    const u32 count = read32(header);
    const Kind kind = static_cast<Kind>(read16(header + 6));
    const u64 id = read64(header + 8);
    switch (kind) {
    case Kind::submit: return id != 0 && count <= submit_limit;
    case Kind::cancel: return id != 0 && count == 0;
    case Kind::stop:
    case Kind::statistics: return id == 0 && count == 0;
    case Kind::acknowledge: return id == 0 && count == sizeof(u64);
    default: return false;
    }
}

// Copy a bounded prefix from a disjoint receive slice. Empty views may be null.
[[nodiscard]] usize transfer(Byte* const destination, const usize available, const View<Byte> input) noexcept {
    const usize size = input.count() < available ? input.count() : available;
    if (size != 0) __builtin_memcpy(destination, input.data(), size);
    return size;
}

[[nodiscard]] OperationResult<Job> refusal(const Reason reason) noexcept {
    stxlib::ErrorKind kind = stxlib::ErrorKind::invalid_argument;
    if (reason == Reason::memory) kind = stxlib::ErrorKind::out_of_memory;
    if (reason == Reason::limit) kind = stxlib::ErrorKind::limit_exceeded;
    const stxlib::ErrorDetail details{.code = static_cast<u32>(reason)};
    const stxlib::ErrorRecord error = stxlib::ErrorRecord::make(kind, "portman.submit", details);
    return OperationResult<Job>::failure(error);
}

// The reader and the fields it produces borrow the job's unchanged byte block.
// A refusal discards the entire reader and any partially filled word table.
class Reader final {
public:
    explicit Reader(const View<Byte> input) noexcept : rest_(input) {}

    [[nodiscard]] Optional<Reason> word(PathText& result) noexcept {
        View<Byte> data{};
        if (!field(data)) return Optional<Reason>::of(Reason::malformed);
        if (data.count() > word_limit) return Optional<Reason>::of(Reason::limit);
        if (data.empty()) {
            result = PathText{};
            return Optional<Reason>::none();
        }
        constexpr Byte zero[] = {0};
        if (stxlib::find_bytes(data, View<Byte>(zero)) != stxlib::not_found)
            return Optional<Reason>::of(Reason::encoding);
        const char* const bytes = reinterpret_cast<const char*>(data.data());
        const OperationResult<TextView> checked = stxlib::validate_utf8(bytes, data.count());
        if (checked.failed()) return Optional<Reason>::of(Reason::encoding);
        result = PathText(*checked.value());
        return Optional<Reason>::none();
    }

    [[nodiscard]] bool final_input(View<Byte>& result) noexcept {
        if (!field(result)) return false;
        return rest_.empty();
    }

private:
    [[nodiscard]] bool field(View<Byte>& result) noexcept {
        if (rest_.count() < sizeof(u32)) return false;
        const u32 count = read32(rest_.data());
        const View<Byte> body = rest_.from(sizeof(u32));
        if (count > body.count()) return false;
        result = body.first(count);
        rest_ = body.from(count);
        return true;
    }

    View<Byte> rest_{};
};

[[nodiscard]] bool environment_entry(const PathText entry) noexcept {
    if (entry.empty()) return false;
    const Byte* const bytes = reinterpret_cast<const Byte*>(entry.data());
    const View<Byte> word(bytes, entry.count());
    constexpr Byte equal[] = {'='};
    const usize at = stxlib::find_bytes(word, View<Byte>(equal));
    return at != 0 && at != stxlib::not_found;
}

} // namespace

bool absolute_directory(const PathText path) noexcept {
    if (path.empty() || path.count() > word_limit) return false;
    const char* const text = path.data();
    constexpr Byte zero[] = {0};
    const View<Byte> bytes(reinterpret_cast<const Byte*>(text), path.count());
    if (stxlib::find_bytes(bytes, View<Byte>(zero)) != stxlib::not_found) return false;
#if defined(_WIN32)
    // A bare slash is relative to the current drive. Preserve drive roots
    // and UNC spellings including extended-length paths.
    if (path.count() < 3) return false;
    const bool unc = (text[0] == '\\' && text[1] == '\\') || (text[0] == '/' && text[1] == '/');
    const bool letter = (text[0] >= 'A' && text[0] <= 'Z') || (text[0] >= 'a' && text[0] <= 'z');
    const bool drive = letter && text[1] == ':' && (text[2] == '/' || text[2] == '\\');
    return unc || drive;
#else
    return text[0] == '/';
#endif
}

Step Decoder::consume(const View<Byte> input, usize& consumed) noexcept {
    consumed = 0;
    if (step_ == Step::more) step_ = advance(input, consumed);
    return step_;
}

Step Decoder::advance(const View<Byte> input, usize& consumed) noexcept {
    if (filled_ < header_bytes) {
        consumed = transfer(header_ + filled_, header_bytes - filled_, input);
        filled_ += consumed;
        if (filled_ < header_bytes) return Step::more;
        if (!admits_header(header_)) return Step::malformed;
        const u32 count = read32(header_);
        OperationResult<Buffer<Byte>> made = Buffer<Byte>::allocate_zeroed(count);
        if (made.failed()) return Step::exhausted;
        payload_ = static_cast<OperationResult<Buffer<Byte>>&&>(made).take_value();
    }
    const usize offset = filled_ - header_bytes;
    if (offset < payload_.count()) {
        const stxlib::MutableView<Byte> target = payload_.mutable_view();
        const View<Byte> rest = input.from(consumed);
        const usize received = transfer(target.data() + offset, target.count() - offset, rest);
        consumed += received;
        filled_ += received;
        if (received != target.count() - offset) return Step::more;
    }
    const Kind kind = static_cast<Kind>(read16(header_ + 6));
    if (kind == Kind::acknowledge) {
        const View<Byte> sequence = payload_.view();
        if (read64(sequence.data()) == 0) return Step::malformed;
    }
    return Step::ready;
}

Frame Decoder::take() noexcept {
    STXLIB_REQUIRE(step_ == Step::ready, "portman: no complete frame");
    const Kind kind = static_cast<Kind>(read16(header_ + 6));
    const RequestId id{read64(header_ + 8)};
    Frame result(kind, id, static_cast<Buffer<Byte>&&>(payload_));
    filled_ = 0;
    step_ = Step::more;
    return result;
}

Frame::Frame(const Kind operation, const RequestId request, Buffer<Byte>&& payload) noexcept
    : kind(operation), id(request), payload_(static_cast<Buffer<Byte>&&>(payload)) {}

u64 Frame::sequence() const noexcept {
    if (kind != Kind::acknowledge || payload_.count() != sizeof(u64)) return 0;
    const View<Byte> bytes = payload_.view();
    const u64 value = read64(bytes.data());
    return value;
}

Job::Job(Job&& other) noexcept
    : bytes_(static_cast<Buffer<Byte>&&>(other.bytes_)), words_(static_cast<Buffer<PathText>&&>(other.words_)),
      tool_(other.tool_), timeout_ms_(other.timeout_ms_), directory_(other.directory_),
      arguments_(other.arguments_), environment_(other.environment_), input_(other.input_) {
    other.directory_ = PathText{};
    other.arguments_ = View<PathText>{};
    other.environment_.reset();
    other.input_ = View<Byte>{};
    other.timeout_ms_ = 0;
}

OperationResult<Job> Frame::job() && noexcept {
    constexpr usize fixed = 4 * sizeof(u32);
    if (kind != Kind::submit || payload_.count() < fixed) return refusal(Reason::malformed);
    Job job{};
    job.bytes_ = static_cast<Buffer<Byte>&&>(payload_);
    const View<Byte> bytes = job.bytes_.view();
    const u32 driver = read32(bytes.data());
    const u32 timeout = read32(bytes.data() + 4);
    const u32 arguments = read32(bytes.data() + 8);
    const u32 environment = read32(bytes.data() + 12);
    if (driver > static_cast<u32>(Tool::ld_lld)) return refusal(Reason::tool);
    if (timeout == 0 || timeout > timeout_limit_ms) return refusal(Reason::deadline);
    const bool inherit = environment == inherit_environment;
    const u32 entries = inherit ? 0 : environment;
    if (arguments > entry_limit || entries > entry_limit) return refusal(Reason::limit);
    // Each word needs a length. Directory and stdin need a length each too.
    // Both counts are bounded before addition or conversion to storage units.
    static_assert(entry_limit <= (stxlib::u32_max - 2U) / 2U);
    const u32 count = arguments + entries;
    if (count + 2U > (bytes.count() - fixed) / sizeof(u32)) return refusal(Reason::malformed);

    Reader reader(bytes.from(fixed));
    const Optional<Reason> path_error = reader.word(job.directory_);
    if (path_error.present()) return refusal(*path_error.value());
    if (!absolute_directory(job.directory_)) return refusal(Reason::directory);

    OperationResult<Buffer<PathText>> words = Buffer<PathText>::allocate_zeroed(count);
    if (words.failed()) return refusal(Reason::memory);
    job.words_ = static_cast<OperationResult<Buffer<PathText>>&&>(words).take_value();
    for (u32 index = 0; index < arguments; ++index) {
        const Optional<Reason> error = reader.word(job.words_[index]);
        if (error.present()) return refusal(*error.value());
    }
    for (u32 index = arguments; index < count; ++index) {
        const Optional<Reason> error = reader.word(job.words_[index]);
        if (error.present()) return refusal(*error.value());
        if (!environment_entry(job.words_[index])) return refusal(Reason::environment);
    }
    if (!reader.final_input(job.input_)) return refusal(Reason::malformed);
    const View<PathText> table = job.words_.view();
    job.arguments_ = table.first(arguments);
    if (!inherit) job.environment_.set(table.from(arguments));
    job.timeout_ms_ = timeout;
    job.tool_ = static_cast<Tool>(driver);
    return OperationResult<Job>::success(static_cast<Job&&>(job));
}

Terminal::State::State(Finished&& result) noexcept : finished(static_cast<Finished&&>(result)) {}

Terminal::State::State(const Reason failure) noexcept : reason(failure) {}

Terminal::Terminal(const Tag tag, Finished&& result) noexcept : tag_(tag), state_(static_cast<Finished&&>(result)) {}

Terminal::Terminal(const Tag tag, const Reason reason) noexcept : tag_(tag), state_(reason) {}

Terminal::Terminal(Terminal&& other) noexcept
    : tag_(other.tag_), state_(other.finished() ? State(static_cast<Finished&&>(other.state_.finished))
                                               : State(other.state_.reason)) {}

Terminal::~Terminal() {
    if (finished()) state_.finished.~Finished();
}

bool Terminal::finished() const noexcept {
    return tag_ == Tag::exited || tag_ == Tag::signalled;
}

Terminal Terminal::exited(const u32 code, Buffer<Byte>&& output, Buffer<Byte>&& error) noexcept {
    if (&output == &error) return failed(Reason::internal);
    if (output.count() > stream_limit || error.count() > stream_limit) return failed(Reason::limit);
    Terminal result(Tag::exited, Finished{code, static_cast<Buffer<Byte>&&>(output), static_cast<Buffer<Byte>&&>(error)});
    return result;
}

Terminal Terminal::signalled(const u32 code, Buffer<Byte>&& output, Buffer<Byte>&& error) noexcept {
    if (&output == &error) return failed(Reason::internal);
    if (output.count() > stream_limit || error.count() > stream_limit) return failed(Reason::limit);
    Terminal result(Tag::signalled, Finished{code, static_cast<Buffer<Byte>&&>(output), static_cast<Buffer<Byte>&&>(error)});
    return result;
}

Terminal Terminal::refused(const Reason reason) noexcept {
    Terminal result(Tag::refused, reason);
    return result;
}

Terminal Terminal::cancelled() noexcept {
    Terminal result(Tag::cancelled, Reason::cancelled);
    return result;
}

Terminal Terminal::timed_out() noexcept {
    Terminal result(Tag::timed_out, Reason::timed_out);
    return result;
}

Terminal Terminal::failed(const Reason reason) noexcept {
    Terminal result(Tag::failed, reason);
    return result;
}

u32 Terminal::code() const noexcept {
    if (finished()) return state_.finished.code;
    const u32 reason = static_cast<u32>(state_.reason);
    return reason;
}

View<Byte> Terminal::output() const& noexcept {
    if (!finished()) return View<Byte>{};
    const View<Byte> result = state_.finished.output.view();
    return result;
}

View<Byte> Terminal::error() const& noexcept {
    if (!finished()) return View<Byte>{};
    const View<Byte> result = state_.finished.error.view();
    return result;
}

Reply::Reply(const Kind kind, const RequestId id, const u32 payload_size) noexcept {
    store32(prefix_, payload_size);
    store16(prefix_ + 4, version);
    store16(prefix_ + 6, static_cast<u16>(kind));
    store64(prefix_ + 8, id.value);
}

Reply Reply::accepted(const RequestId id) noexcept {
    STXLIB_REQUIRE(id.value != 0, "portman: missing job id");
    Reply result(Kind::accepted, id, 0);
    return result;
}

Reply Reply::complete(const RequestId id, Terminal&& terminal) noexcept {
    STXLIB_REQUIRE(id.value != 0, "portman: missing job id");
    const Tag tag = terminal.tag();
    const bool captured = tag == Tag::exited || tag == Tag::signalled;
    // Two words for the outcome, then (only on a process outcome) two
    // counted streams. Terminal bounds both buffers before ownership transfer.
    static_assert(stream_limit <= (stxlib::u32_max - 16U) / 2U);
    const usize out = terminal.output().count();
    const usize err = terminal.error().count();
    const usize bytes = captured ? 16U + out + err : 8U;
    Reply result(Kind::complete, id, static_cast<u32>(bytes));
    store32(result.prefix_ + header_bytes, static_cast<u32>(tag));
    store32(result.prefix_ + header_bytes + 4, terminal.code());
    result.prefix_size_ += 8;
    if (captured) {
        store32(result.prefix_ + result.prefix_size_, static_cast<u32>(out));
        result.prefix_size_ += 4;
        store32(result.error_size_, static_cast<u32>(err));
        result.terminal_.set(static_cast<Terminal&&>(terminal));
    }
    return result;
}

Reply Reply::ping(const u64 sequence) noexcept {
    STXLIB_REQUIRE(sequence != 0, "portman: missing ping sequence");
    Reply result(Kind::ping, RequestId{}, 8);
    store64(result.prefix_ + header_bytes, sequence);
    result.prefix_size_ += 8;
    return result;
}

Reply Reply::counters(const Counters& values) noexcept {
    Reply result(Kind::counters, RequestId{}, 48);
    Byte* const fields = result.prefix_ + header_bytes;
    store64(fields, values.submissions);
    store64(fields + 8, values.launches);
    store64(fields + 16, values.completions);
    store64(fields + 24, values.cancellations);
    store64(fields + 32, values.timeouts);
    store64(fields + 40, values.refusals);
    result.prefix_size_ += 48;
    return result;
}

View<Byte> Reply::part(const usize index) const& noexcept {
    if (index == 0) return View<Byte>(prefix_, prefix_size_);
    const Terminal* const captured = terminal_.value();
    if (captured == nullptr) return View<Byte>{};
    switch (index) {
    case 1: {
        const View<Byte> bytes = (*captured).output();
        return bytes;
    }
    case 2: return View<Byte>(error_size_);
    case 3: {
        const View<Byte> bytes = (*captured).error();
        return bytes;
    }
    default: return View<Byte>{};
    }
}

} // namespace portman
