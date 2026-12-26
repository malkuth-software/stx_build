// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
#include "execution.hpp"

#include "stxlib/capabilities.hpp"
#include "stxlib/children.hpp"
#include "stxlib/clocks.hpp"
#include "stxlib/desktop.hpp"
#include "stxlib/search.hpp"

namespace portman {
namespace {

using stxlib::Child;
using stxlib::ChildEnd;
using stxlib::ChildOutputs;
using stxlib::Context;
using stxlib::ContextEnd;
using stxlib::Duration;
using stxlib::ErrorKind;
using stxlib::ErrorRecord;
using stxlib::FileIdentity;
using stxlib::HostCode;
using stxlib::IntervalTime;
using stxlib::OperationResult;
using stxlib::OperationStatus;
using stxlib::Path;
using stxlib::PathText;
using stxlib::TextView;
using stxlib::u32;
using stxlib::usize;

// Only these installation-relative names are selectable. The executable
// spelling distinguishes driver modes even where they share an inode.
#if defined(_WIN32)
constexpr TextView programs[] = {"clang.exe", "clang++.exe", "clang-cl.exe", "clang-cpp.exe", "llc.exe", "ld.lld.exe"};
#else
constexpr TextView programs[] = {"clang", "clang++", "clang-cl", "clang-cpp", "llc", "ld.lld"};
#endif

[[nodiscard]] OperationResult<Path> tool_directory(const TextView name) noexcept {
    // Normalizing ".." across a symlink could silently choose another installation.
    if (name.count() > stxlib::maximum_path_bytes || !absolute_directory(name) ||
        stxlib::contains(name, "/../") || stxlib::ends_with(name, "/..")) {
        const ErrorRecord invalid = ErrorRecord::make(ErrorKind::invalid_argument, "portman.tool_directory");
        return OperationResult<Path>::failure(invalid);
    }
#if defined(_WIN32)
    // The trusted --bin option uses STXlib's drive:/ spelling. Request words
    // are passed separately as PathText and never normalized here.
    // Path::parse would collapse a UNC prefix to a current-drive root.
    if (name.count() < 3 || name.data()[1] != ':' || name.data()[2] != '/') {
        const ErrorRecord invalid = ErrorRecord::make(ErrorKind::invalid_argument, "portman.tool_directory");
        return OperationResult<Path>::failure(invalid);
    }
    OperationResult<Path> result = Path::parse(name);
#else
    OperationResult<Path> result = Path::from_posix_name(name.data(), name.count());
#endif
    return result;
}

[[nodiscard]] Reason failure_reason(const ErrorRecord& error, const Reason fallback) noexcept {
    if (error.kind() == ErrorKind::out_of_memory) return Reason::memory;
    if (error.kind() == ErrorKind::limit_exceeded && error.code() == static_cast<u32>(HostCode::too_long)) {
        return Reason::limit;
    }
    return fallback;
}

[[nodiscard]] Terminal stopped(const ContextEnd cause) noexcept {
    switch (cause) {
    case ContextEnd::cancelled:
    case ContextEnd::shut_down:
        return Terminal::cancelled();
    case ContextEnd::deadline_passed:
        return Terminal::timed_out();
    default:
        return Terminal::failed(Reason::internal);
    }
}

// Reap only after group termination. R8 refuses both signals if an external
// waiter has already consumed the leader. If the OS refuses group teardown,
// still try the leader and report the loss of cleanup authority to the session.
[[nodiscard]] Terminal terminate(Child& child, Terminal cause) noexcept {
    const OperationStatus group = child.kill_group();
    if (group.failed()) {
        if ((*group.error()).code() == static_cast<u32>(HostCode::invalid_state)) {
            return Terminal::failed(Reason::wait);
        }
        static_cast<void>(child.kill());
    }
    const OperationResult<ChildEnd> reaped = child.wait(Duration::seconds(5));
    if (group.failed() || reaped.failed()) return Terminal::failed(Reason::wait);
    return cause;
}

[[nodiscard]] Terminal completed(const ChildEnd& end, ChildOutputs& streams) noexcept {
    using Bytes = stxlib::Buffer<stxlib::Byte>;
    const u32* const status = end.exit_status();
    if (status != nullptr) {
        Terminal result = Terminal::exited(*status, static_cast<Bytes&&>(streams.output),
                                          static_cast<Bytes&&>(streams.error));
        return result;
    }
    const u32* const number = end.signal();
    if (number == nullptr) return Terminal::failed(Reason::internal);
    Terminal result = Terminal::signalled(*number, static_cast<Bytes&&>(streams.output),
                                         static_cast<Bytes&&>(streams.error));
    return result;
}

[[nodiscard]] Terminal collect(Child& child, const Context& context) noexcept {
    // The compiler may fill stderr while reading stdin. Drain both pipes
    // before waiting, including when a descendant outlives the leader.
    OperationResult<ChildOutputs> streams = child.read_outputs(stream_limit, stream_limit, context);
    if (streams.failed()) {
        const ErrorRecord& error = *streams.error();
        if (error.kind() == ErrorKind::interrupted && context.done()) {
            return terminate(child, stopped(context.end()));
        }
        const Reason reason = failure_reason(error, Reason::io);
        return terminate(child, Terminal::failed(reason));
    }

    // The child can close its descriptors and keep running. Child::wait
    // has no cancellation token, so bound each wait by the remaining time
    // and a short cancellation interval. Never signal after a successful wait.
    constexpr Duration slice = Duration::milliseconds(10);
    const IntervalTime deadline = context.deadline();
    for (;;) {
        const ContextEnd cause = context.end();
        if (cause != ContextEnd::live) return terminate(child, stopped(cause));
        const Duration left = deadline.since(IntervalTime::now());
        if (left <= Duration()) return terminate(child, Terminal::timed_out());
        const Duration timeout = left < slice ? left : slice;
        const OperationResult<ChildEnd> waited = child.wait(timeout);
        if (waited.succeeded()) {
            const ContextEnd settled = context.end();
            if (settled != ContextEnd::live) return stopped(settled);
            return completed(*waited.value(), *streams.value());
        }
        const ErrorRecord& error = *waited.error();
        if (error.kind() != ErrorKind::limit_exceeded || error.code() != static_cast<u32>(HostCode::timed_out)) {
            return terminate(child, Terminal::failed(Reason::wait));
        }
    }
}

} // namespace

OperationResult<Tools> Tools::open(const TextView absolute_bin) noexcept {
    static_assert(sizeof(programs) / sizeof(programs[0]) == count);
    const OperationResult<Path> directory = tool_directory(absolute_bin);
    if (directory.failed()) return OperationResult<Tools>::failure(*directory.error());
    const OperationResult<Path> self = stxlib::current_executable();
    if (self.failed()) return OperationResult<Tools>::failure(*self.error());
    const OperationResult<FileIdentity> identity = stxlib::identify(*self.value());
    if (identity.failed()) return OperationResult<Tools>::failure(*identity.error());

    Tools tools{};
    tools.controller_ = *identity.value();
    const Path& root = *directory.value();
    for (usize index = 0; index < count; ++index) {
        const OperationResult<Path> name = Path::parse(programs[index]);
        if (name.failed()) return OperationResult<Tools>::failure(*name.error());
        OperationResult<Path> full = root.join(*name.value());
        if (full.failed()) return OperationResult<Tools>::failure(*full.error());
        tools.programs_[index] = static_cast<OperationResult<Path>&&>(full).take_value();
    }
    return OperationResult<Tools>::success(static_cast<Tools&&>(tools));
}

Execution execute(const Tools& tools, const Job& job, const Context& context) noexcept {
    if (context.depth() + 1 >= stxlib::context_depth_limit) return Execution(false, Terminal::failed(Reason::internal));
    const u32 milliseconds = job.timeout_ms();
    if (milliseconds == 0 || milliseconds > timeout_limit_ms) return Execution(false, Terminal::refused(Reason::deadline));
    const Duration limit = Duration::milliseconds(milliseconds);
    const IntervalTime deadline = IntervalTime::now().after(limit);
    const Context active(context, deadline);
    if (active.done()) return Execution(false, stopped(active.end()));

    const usize index = static_cast<usize>(job.tool());
    if (index >= Tools::count) return Execution(false, Terminal::refused(Reason::tool));
    const Path& program = tools.programs_[index];
    if (!program.is_absolute()) return Execution(false, Terminal::failed(Reason::tool));
    const OperationResult<FileIdentity> identity = stxlib::identify(program);
    if (identity.failed()) {
        const Reason reason = failure_reason(*identity.error(), Reason::launch);
        return Execution(false, Terminal::failed(reason));
    }
    if (*identity.value() == tools.controller_) return Execution(false, Terminal::failed(Reason::tool));

    const stxlib::View<PathText>* const entries = job.environment();
    const stxlib::ChildEnvironment environment = entries == nullptr ? stxlib::ChildEnvironment::inherited()
                                                                   : stxlib::ChildEnvironment::exactly(*entries);
    const stxlib::ChildRequest request{
        .program = program.text(),
        .arguments = job.arguments(),
        .streams = stxlib::ChildStreams::capture_apart,
        .environment = environment,
        .working_directory = job.directory(),
        .input = stxlib::ChildInput::bytes(job.input()),
        .own_group = true,
    };
    if (active.done()) return Execution(false, stopped(active.end()));
    OperationResult<Child> started = Child::start(request);
    if (started.failed()) {
        const Reason reason = failure_reason(*started.error(), Reason::launch);
        return Execution(false, Terminal::failed(reason));
    }
    Child& child = *started.value();
    Terminal result = collect(child, active);
    return Execution(true, static_cast<Terminal&&>(result));
}

} // namespace portman
