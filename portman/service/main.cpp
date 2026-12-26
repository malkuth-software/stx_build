// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception

#include "execution.hpp"
#include "session.hpp"
#include "transport.hpp"

#include "stxlib/console.hpp"
#include "stxlib/process.hpp"

namespace {

using portman::Exit;
using portman::Tools;
using stxlib::OperationResult;
using stxlib::ProcessArguments;
using stxlib::portman::Transport;

[[nodiscard]] Exit run() noexcept {
    const OperationResult<ProcessArguments> input = stxlib::process_arguments();
    if (input.failed()) return Exit::invocation;
    const ProcessArguments& arguments = *input.value();
    if (arguments.count() != 3) return Exit::invocation;
    const stxlib::ArgumentText flag = arguments.argument(1);
    const stxlib::ArgumentText directory = arguments.argument(2);
    if (!flag.is_unicode() || flag.unicode() != "--bin" || !directory.is_unicode()) {
        return Exit::invocation;
    }
    const OperationResult<Tools> tools = Tools::open(directory.unicode());
    if (tools.failed()) return Exit::invocation;
    OperationResult<Transport> streams = Transport::claim();
    if (streams.failed()) return Exit::service;
    const Exit result = portman::serve(*tools.value(), *streams.value());
    return result;
}

} // namespace

int main() {
    const Exit result = run();
    if (result == Exit::invocation) {
        static_cast<void>(stxlib::write_console_line(stxlib::ConsoleStream::error,
                                                    "usage: clang3-service --bin ABSOLUTE_TOOL_DIRECTORY"));
    }
    return static_cast<int>(result);
}
