// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
// Independent wire fixtures. No process or host libraries are invoked.
#include "../service/protocol.hpp"

namespace {

using portman::Counters;
using portman::Decoder;
using portman::Frame;
using portman::Job;
using portman::Kind;
using portman::Reason;
using portman::Reply;
using portman::RequestId;
using portman::Step;
using portman::Tag;
using portman::Terminal;
using portman::Tool;
using stxlib::Buffer;
using stxlib::Byte;
using stxlib::OperationResult;
using stxlib::PathText;
using stxlib::View;
using stxlib::u32;
using stxlib::u64;
using stxlib::usize;

constexpr RequestId request{0x0807060504030201ULL};
constexpr Byte submission[] = {
    68, 0, 0, 0, 1, 0, 1, 0, 1, 2, 3, 4, 5, 6, 7, 8,
    5, 0, 0, 0, 3, 2, 1, 0, 3, 0, 0, 0, 2, 0, 0, 0,
    8, 0, 0, 0,
#if defined(_WIN32)
    'C', ':', '/', '.', '.', '/', 'b', '/',
#else
    '/', 'a', '/', '.', '.', '/', 'b', '/',
#endif
    0, 0, 0, 0,
    4, 0, 0, 0, '-', 'D', '=', 'a',
    2, 0, 0, 0, 0xc2, 0xa3,
    5, 0, 0, 0, 'X', '=', 'a', '=', 'b',
    2, 0, 0, 0, 'Y', '=',
    3, 0, 0, 0, 0, 0xff, 0
};
static_assert(sizeof(submission) == 84);
constexpr Byte controls[] = {
    0, 0, 0, 0, 1, 0, 2, 0, 1, 2, 3, 4, 5, 6, 7, 8,
    8, 0, 0, 0, 1, 0, 4, 0, 0, 0, 0, 0, 0, 0, 0, 0,
    8, 7, 6, 5, 4, 3, 2, 1,
    0, 0, 0, 0, 1, 0, 5, 0, 0, 0, 0, 0, 0, 0, 0, 0,
    0, 0, 0, 0, 1, 0, 3, 0, 0, 0, 0, 0, 0, 0, 0, 0
};

[[nodiscard]] bool same(const View<Byte> left, const View<Byte> right) noexcept {
    if (left.count() != right.count()) return false;
    if (left.empty()) return true;
    const int order = __builtin_memcmp(left.data(), right.data(), left.count());
    return order == 0;
}

[[nodiscard]] bool check_job(const Job& job) noexcept {
    if (job.tool() != Tool::ld_lld || job.timeout_ms() != 0x010203U) return false;
#if defined(_WIN32)
    if (job.directory() != PathText("C:/../b/")) return false;
#else
    if (job.directory() != PathText("/a/../b/")) return false;
#endif
    const View<PathText> words = job.arguments();
    if (words.count() != 3 || !words[0].empty() || words[1] != PathText("-D=a")) return false;
    if (words[2] != PathText("\xc2\xa3")) return false;
    const View<PathText>* const env = job.environment();
    if (env == nullptr || (*env).count() != 2) return false;
    if ((*env)[0] != PathText("X=a=b") || (*env)[1] != PathText("Y=")) return false;
    constexpr Byte bytes[] = {0, 0xff, 0};
    const bool exact = same(job.input(), View<Byte>(bytes));
    return exact;
}

[[nodiscard]] bool split_frames() noexcept {
    const View<Byte> message(submission);
    Decoder decoder{};
    for (usize split = 0; split <= message.count(); ++split) {
        usize used = 0;
        const Step step = decoder.consume(message.first(split), used);
        if (used != split || decoder.at_boundary() != (split == 0)) return false;
        if (split == message.count()) {
            if (step != Step::ready) return false;
        } else {
            if (step != Step::more) return false;
            if (decoder.consume(message.from(split), used) != Step::ready) return false;
            if (used != message.count() - split) return false;
        }
        if (decoder.consume(message, used) != Step::ready || used != 0) return false;
        Frame frame = decoder.take();
        if (!decoder.at_boundary() || frame.kind != Kind::submit || frame.id.value != request.value) return false;
        OperationResult<Job> decoded = static_cast<Frame&&>(frame).job();
        if (decoded.failed()) return false;
        Job job = static_cast<OperationResult<Job>&&>(decoded).take_value();
        Job moved(static_cast<Job&&>(job));
        if (!job.arguments().empty() || !job.input().empty() || job.environment() != nullptr) return false;
        if (!check_job(moved)) return false;
    }
    // Receive two control headers and their immediately following frames from
    // a single buffer. Each call must stop precisely at its own boundary.
    View<Byte> incoming(controls);
    constexpr Kind kinds[] = {Kind::cancel, Kind::acknowledge, Kind::statistics, Kind::stop};
    for (const Kind kind : kinds) {
        usize used = 0;
        if (decoder.consume(incoming, used) != Step::ready) return false;
        if (used != (kind == Kind::acknowledge ? 24U : 16U)) return false;
        const Frame frame = decoder.take();
        if (frame.kind != kind) return false;
        if (frame.id.value != (kind == Kind::cancel ? request.value : 0)) return false;
        const u64 sequence = kind == Kind::acknowledge ? 0x0102030405060708ULL : 0;
        if (frame.sequence() != sequence) return false;
        incoming = incoming.from(used);
    }
    return incoming.empty() && decoder.at_boundary();
}

[[nodiscard]] bool reject_header(const View<Byte> bytes) noexcept {
    Decoder decoder{};
    usize count = 0;
    if (decoder.consume(bytes, count) != Step::malformed || count != bytes.count()) return false;
    // No attempt at resynchronization even if the next bytes look valid.
    if (decoder.consume(View<Byte>(submission), count) != Step::malformed) return false;
    return count == 0;
}

[[nodiscard]] bool controls_rejected() noexcept {
    constexpr Byte invalid[][16] = {
        {0,0,0,0, 2,0, 1,0, 1}, // version
        {0,0,0,0, 1,0, 1,0},    // submission with no identity
        {0,0,0,0, 1,0, 2,0},    // cancellation with no identity
        {0,0,0,0, 1,0, 3,0, 1}, // session operation with a job identity
        {0,0,0,0, 1,0, 4,0},    // absent acknowledgement payload
        {1,0,0,0, 1,0, 5,0},
        {0,0,0,0, 1,0, 128,0, 1},
        {0,0,0,0, 1,0, 255,255},
        {1,0,0,1, 1,0, 1,0, 1}  // 16 MiB plus one
    };
    for (const Byte (&bytes)[16] : invalid) {
        if (!reject_header(View<Byte>(bytes))) return false;
    }
    constexpr Byte missing[24] = {8,0,0,0, 1,0, 4,0};
    const bool rejected = reject_header(View<Byte>(missing));
    return rejected;
}

[[nodiscard]] bool refused(const View<Byte> data, const Reason reason) noexcept {
    Decoder decoder{};
    usize used = 0;
    if (decoder.consume(data, used) != Step::ready || used != data.count()) return false;
    Frame frame = decoder.take();
    const OperationResult<Job> result = static_cast<Frame&&>(frame).job();
    if (result.succeeded()) return false;
    return (*result.error()).code() == static_cast<u32>(reason);
}

[[nodiscard]] bool invalid_submissions() noexcept {
    // Truncate the payload at every byte, with a valid shorter outer header.
    Byte bytes[sizeof(submission) + 1]{};
    __builtin_memcpy(bytes, submission, sizeof(submission));
    for (usize count = 16; count < sizeof(submission); ++count) {
        bytes[0] = static_cast<Byte>(count - 16);
        if (!refused(View<Byte>(bytes, count), Reason::malformed)) return false;
    }
    bytes[0] = sizeof(bytes) - 16;
    if (!refused(View<Byte>(bytes), Reason::malformed)) return false;

    struct Fault final {
        usize offset;
        Byte change;
        Reason reason;
    };
    constexpr Fault faults[] = {
        {16, 6, Reason::tool}, {23, 1, Reason::deadline}, {25, 65, Reason::limit},
        {29, 65, Reason::limit}, {35, 255, Reason::malformed}, {36, '.', Reason::directory},
        {52, 0, Reason::encoding}, {61, 0, Reason::encoding}, {60, 0xc0, Reason::encoding},
        {66, '=', Reason::environment}, {67, 0, Reason::encoding},
        {76, 'x', Reason::environment}, {77, 0, Reason::malformed}
    };
    for (const Fault& fault : faults) {
        __builtin_memcpy(bytes, submission, sizeof(submission));
        bytes[fault.offset] = fault.change;
        if (!refused(View<Byte>(bytes, sizeof(submission)), fault.reason)) return false;
    }
    __builtin_memcpy(bytes, submission, sizeof(submission));
    __builtin_memset(bytes + 20, 0, 4);
    const bool rejected = refused(View<Byte>(bytes, sizeof(submission)), Reason::deadline);
    return rejected;
}

[[nodiscard]] bool empty_request(const bool inherit) noexcept {
    Byte bytes[48]{};
    __builtin_memcpy(bytes, submission, 44);
    bytes[0] = 32;
    __builtin_memset(bytes + 24, 0, 8);
    if (inherit) __builtin_memset(bytes + 28, 0xff, 4);
    Decoder decoder{};
    for (usize offset = 0; offset < sizeof(bytes); ++offset) {
        usize used = 0;
        const Step actual = decoder.consume(View<Byte>(bytes + offset, 1), used);
        const Step expected = offset + 1 == sizeof(bytes) ? Step::ready : Step::more;
        if (actual != expected || used != 1) return false;
    }
    Frame frame = decoder.take();
    OperationResult<Job> result = static_cast<Frame&&>(frame).job();
    if (result.failed()) return false;
    const Job job = static_cast<OperationResult<Job>&&>(result).take_value();
    if (!job.input().empty() || !job.arguments().empty()) return false;
    const View<PathText>* const env = job.environment();
    if (inherit) return env == nullptr;
    return env != nullptr && (*env).empty();
}

// One argument at the exact limit and one byte beyond. The 1 MiB input
// and the decoded job both live on the STXlib allocator.
[[nodiscard]] bool large_word(const bool extra) noexcept {
    constexpr usize prefix = 48;
    const usize count = portman::word_limit + (extra ? 1U : 0U);
    const usize total = prefix + count + 4;
    OperationResult<Buffer<Byte>> allocated = Buffer<Byte>::allocate_zeroed(total);
    if (allocated.failed()) return false;
    Buffer<Byte> storage = static_cast<OperationResult<Buffer<Byte>>&&>(allocated).take_value();
    Byte* const bytes = storage.mutable_view().data();
    __builtin_memcpy(bytes, submission, 44);
    // 36 bytes of fixed fields and counts plus 2^20 payload bytes.
    bytes[0] = static_cast<Byte>(total - 16);
    bytes[2] = 16;
    bytes[24] = 1;
    bytes[28] = 0;
    bytes[44] = static_cast<Byte>(count);
    bytes[46] = 16;
    __builtin_memset(bytes + prefix, 'q', count);
    if (extra) return refused(storage.view(), Reason::limit);
    Decoder decoder{};
    usize used = 0;
    if (decoder.consume(storage.view(), used) != Step::ready || used != total) return false;
    storage.release();
    Frame frame = decoder.take();
    OperationResult<Job> result = static_cast<Frame&&>(frame).job();
    if (result.failed()) return false;
    const Job job = static_cast<OperationResult<Job>&&>(result).take_value();
    const View<PathText> args = job.arguments();
    return args.count() == 1 && args[0].count() == count && args[0].data()[count - 1] == 'q';
}

[[nodiscard]] bool matches(const Reply& reply, const View<Byte> expected) noexcept {
    usize offset = 0;
    for (usize index = 0; index < Reply::parts; ++index) {
        const View<Byte> part = reply.part(index);
        if (part.count() > expected.count() - offset) return false;
        const View<Byte> remaining = expected.from(offset);
        if (!same(part, remaining.first(part.count()))) return false;
        offset += part.count();
    }
    return offset == expected.count() && reply.part(Reply::parts).empty();
}

[[nodiscard]] bool messages() noexcept {
    constexpr Byte accepted[] = {0,0,0,0, 1,0, 128,0, 1,2,3,4,5,6,7,8};
    if (!matches(Reply::accepted(request), View<Byte>(accepted))) return false;
    constexpr Byte ping[24] = {8,0,0,0, 1,0, 130,0, 0,0,0,0,0,0,0,0, 1,2,3,4,5,6,7,8};
    if (!matches(Reply::ping(request.value), View<Byte>(ping))) return false;
    constexpr Counters counters{.submissions = request.value, .launches = 2, .completions = 3,
                                .cancellations = 4, .timeouts = 5, .refusals = 6};
    constexpr Byte summary[64] = {
        48,0,0,0, 1,0, 131,0, 0,0,0,0,0,0,0,0, 1,2,3,4,5,6,7,8,
        2,0,0,0,0,0,0,0, 3,0,0,0,0,0,0,0, 4,0,0,0,0,0,0,0, 5,0,0,0,0,0,0,0, 6
    };
    if (!matches(Reply::counters(counters), View<Byte>(summary))) return false;
    constexpr Byte refused_job[24] = {8,0,0,0, 1,0, 129,0, 1,2,3,4,5,6,7,8, 2,0,0,0, 4};
    const Reply refusal = Reply::complete(request, Terminal::refused(Reason::directory));
    if (!matches(refusal, View<Byte>(refused_job))) return false;
    constexpr Byte signal[32] = {16,0,0,0, 1,0, 129,0, 1,2,3,4,5,6,7,8, 1,0,0,0, 9};
    const Reply signalled = Reply::complete(request, Terminal::signalled(9, Buffer<Byte>{}, Buffer<Byte>{}));
    if (!matches(signalled, View<Byte>(signal))) return false;
    const Terminal cancelled = Terminal::cancelled();
    if (cancelled.tag() != Tag::cancelled || cancelled.code() != 12) return false;
    const Terminal expired = Terminal::timed_out();
    if (expired.tag() != Tag::timed_out || expired.code() != 13) return false;
    const Terminal failed = Terminal::failed(Reason::launch);
    return failed.tag() == Tag::failed && failed.code() == 9 && failed.output().empty() && failed.error().empty();
}

[[nodiscard]] bool captured_output() noexcept {
    OperationResult<Buffer<Byte>> first = Buffer<Byte>::allocate_zeroed(2);
    OperationResult<Buffer<Byte>> second = Buffer<Byte>::allocate_zeroed(3);
    if (first.failed() || second.failed()) return false;
    Buffer<Byte> out = static_cast<OperationResult<Buffer<Byte>>&&>(first).take_value();
    Buffer<Byte> err = static_cast<OperationResult<Buffer<Byte>>&&>(second).take_value();
    out[0] = 0xff;
    err[1] = 0x80;
    err[2] = 0x0a;
    Terminal terminal = Terminal::exited(0xf1234567U, static_cast<Buffer<Byte>&&>(out),
                                          static_cast<Buffer<Byte>&&>(err));
    if (!out.empty() || !err.empty()) return false;
    Reply reply = Reply::complete(request, static_cast<Terminal&&>(terminal));
    if (!terminal.output().empty() || !terminal.error().empty()) return false;
    const Reply moved(static_cast<Reply&&>(reply));
    constexpr Byte expected[] = {
        21,0,0,0, 1,0, 129,0, 1,2,3,4,5,6,7,8, 0,0,0,0, 0x67,0x45,0x23,0xf1,
        2,0,0,0, 0xff,0, 3,0,0,0, 0,0x80,0x0a
    };
    const bool exact = matches(moved, View<Byte>(expected));
    return exact;
}

[[nodiscard]] bool large_streams() noexcept {
    {
        OperationResult<Buffer<Byte>> huge = Buffer<Byte>::allocate_zeroed(portman::stream_limit + 1);
        if (huge.failed()) return false;
        Buffer<Byte> output = static_cast<OperationResult<Buffer<Byte>>&&>(huge).take_value();
        const Terminal terminal = Terminal::exited(0, static_cast<Buffer<Byte>&&>(output), Buffer<Byte>{});
        if (terminal.tag() != Tag::failed || terminal.code() != 2 || output.empty()) return false;
    }
    OperationResult<Buffer<Byte>> first = Buffer<Byte>::allocate_zeroed(portman::stream_limit);
    OperationResult<Buffer<Byte>> second = Buffer<Byte>::allocate_zeroed(portman::stream_limit);
    if (first.failed() || second.failed()) return false;
    Buffer<Byte> out = static_cast<OperationResult<Buffer<Byte>>&&>(first).take_value();
    Buffer<Byte> err = static_cast<OperationResult<Buffer<Byte>>&&>(second).take_value();
    Terminal terminal = Terminal::signalled(15, static_cast<Buffer<Byte>&&>(out), static_cast<Buffer<Byte>&&>(err));
    const Reply reply = Reply::complete(request, static_cast<Terminal&&>(terminal));
    const View<Byte> prefix = reply.part(0);
    if (prefix.count() != 28 || prefix[0] != 16 || prefix[3] != 4 || prefix[27] != 2) return false;
    if (reply.part(1).count() != portman::stream_limit || reply.part(3).count() != portman::stream_limit) return false;
    constexpr Byte length[] = {0, 0, 0, 2};
    const bool exact = same(reply.part(2), View<Byte>(length));
    return exact;
}

} // namespace

int main() {
    if (!split_frames()) return 1;
    if (!controls_rejected()) return 2;
    if (!invalid_submissions()) return 3;
    if (!empty_request(true)) return 4;
    if (!empty_request(false)) return 5;
    if (!large_word(false)) return 6;
    if (!large_word(true)) return 7;
    if (!messages()) return 8;
    if (!captured_output()) return 9;
    if (!large_streams()) return 10;
    return 0;
}
