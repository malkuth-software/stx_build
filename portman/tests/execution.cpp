// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
// No compiler is needed here. Use the test executable (a regular file) as
// the installation directory so no child name below it can resolve.
#include "execution.hpp"
#include "stxlib/desktop.hpp"

namespace {

using stxlib::Byte;
using stxlib::Context;
using stxlib::OperationResult;
using stxlib::Path;
using stxlib::u32;
using portman::Execution;
using portman::Job;
using portman::Reason;
using portman::Tag;
using portman::Tools;

#if defined(_WIN32)
constexpr Byte directory_bytes = 3;
constexpr stxlib::TextView parent_directory = "C:/test/../bin";
#else
constexpr Byte directory_bytes = 1;
constexpr stxlib::TextView parent_directory = "/test/../bin";
#endif

// Submit ID 1, clang, 30 seconds, no arguments or environment, root cwd,
// empty stdin. Decode exactly as a job from a live session.
constexpr Byte request[] = {
    24 + directory_bytes, 0, 0, 0, 1, 0, 1, 0, 1, 0, 0, 0, 0, 0, 0, 0,
    0, 0, 0, 0, 0x30, 0x75, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
    directory_bytes, 0, 0, 0,
#if defined(_WIN32)
    'C', ':',
#endif
    '/', 0, 0, 0, 0,
};
static_assert(sizeof(request) == portman::header_bytes + 24 + directory_bytes);

[[nodiscard]] bool no_launch(const Tools& tools, const Job& job, const Context& context, const Tag tag,
                             const Reason reason) noexcept {
    Execution attempt = portman::execute(tools, job, context);
    if (attempt.launched()) return false;
    const portman::Terminal reply = static_cast<Execution&&>(attempt).take_terminal();
    if (reply.tag() != tag || reply.code() != static_cast<u32>(reason)) return false;
    return reply.output().empty() && reply.error().empty();
}

} // namespace

int main() {
    if (Tools::open("").succeeded()) return 1;
    if (Tools::open("bin").succeeded()) return 2;
    if (Tools::open(parent_directory).succeeded()) return 3;
    const OperationResult<Path> executable = stxlib::current_executable();
    if (executable.failed()) return 4;
    const stxlib::PathText name = (*executable.value()).text();
    if (!name.is_unicode()) return 5;
    OperationResult<Tools> opened = Tools::open(name.unicode());
    if (opened.failed()) return 6;
    Tools& source = *opened.value();
    const Tools tools = static_cast<Tools&&>(source);

    portman::Decoder decoder{};
    stxlib::usize consumed = 0;
    const portman::Step step = decoder.consume(stxlib::View<Byte>(request), consumed);
    if (step != portman::Step::ready || consumed != sizeof(request)) return 7;
    portman::Frame frame = decoder.take();
    const OperationResult<Job> parsed = static_cast<portman::Frame&&>(frame).job();
    if (parsed.failed()) return 8;
    const Job& job = *parsed.value();

    Context cancelled{};
    cancelled.cancel();
    if (!no_launch(tools, job, cancelled, Tag::cancelled, Reason::cancelled)) return 9;
    const Context expired(stxlib::IntervalTime::now());
    if (!no_launch(tools, job, expired, Tag::timed_out, Reason::timed_out)) return 10;
    const Context live{};
    if (!no_launch(source, job, live, Tag::failed, Reason::tool)) return 11;
    if (!no_launch(tools, job, live, Tag::failed, Reason::launch)) return 12;
    return 0;
}
