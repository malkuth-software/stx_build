// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
// Direct tool startup follows LLVM 23.1.7's generated Clang driver and
// clang/tools/driver/driver.cpp. The selected upstream definition gives us
// the exact entry type. Each executable contains only one of the two bodies.

#include "llvm/Config/llvm-config.h"

#if defined(PORTMAN_ASSEMBLER)
#include "cc1as_main.cpp"
#else
#include "cc1_main.cpp"
#endif

#include "clang/Basic/Stack.h"
#include "clang/Config/config.h"
#include "clang/Driver/Driver.h"
#include "llvm/ADT/ArrayRef.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/Support/CommandLine.h"
#include "llvm/Support/IOSandbox.h"
#include "llvm/Support/InitLLVM.h"
#include "llvm/Support/PrettyStackTrace.h"
#include "llvm/Support/Process.h"
#include "llvm/Support/TargetSelect.h"
#include "llvm/Support/VirtualFileSystem.h"
#include "llvm/Support/raw_ostream.h"

#include <string>
#include <utility>

namespace portman {
namespace {

#if defined(PORTMAN_ASSEMBLER)
constexpr char selector[] = "-cc1as";
#else
constexpr char selector[] = "-cc1";
#endif

using Arguments = llvm::SmallVector<const char *, 256>;

[[nodiscard]] bool selected(const Arguments &args) {
  if (args.size() < 2 || args[1] == nullptr)
    return false;
  const llvm::StringRef word(args[1]);
  const bool matches = word == selector;
  return matches;
}

[[nodiscard]] int reject() {
  llvm::raw_ostream &out = llvm::errs();
  out << "error: expected ";
  out << selector;
  out << " as the first expanded argument\n";
  return 1;
}

[[nodiscard]] int report(llvm::Error error) {
  const std::string message = llvm::toString(std::move(error));
  llvm::raw_ostream &out = llvm::errs();
  out << message;
  out << '\n';
  return 1;
}

// Preserve the second, GNU expansion under the same scoped sandbox setting
// as the original driver. The entry borrows the two allocators' strings.
[[nodiscard]] int invoke(Arguments &args, llvm::vfs::FileSystem &files,
                         llvm::BumpPtrAllocator &storage) {
  [[maybe_unused]] const llvm::sys::sandbox::ScopedSetting scope =
      llvm::sys::sandbox::scopedEnable();
  llvm::cl::ResetAllOptionOccurrences();
  llvm::cl::ExpansionContext expansion(
      storage, llvm::cl::TokenizeGNUCommandLine, &files);
  if (llvm::Error error = expansion.expandResponseFiles(args))
    return report(std::move(error));
  if (!selected(args))
    return reject();

  // Resource lookup takes an address in the running executable.
  void *const anchor = reinterpret_cast<void *>(&invoke);
  const llvm::ArrayRef<const char *> words(args);
#if defined(PORTMAN_ASSEMBLER)
  const llvm::ArrayRef<const char *> options = words.slice(2);
  const int result = cc1as_main(options, args[0], anchor);
#else
  const llvm::ArrayRef<const char *> options = words.slice(1);
  const int result = cc1_main(options, args[0], anchor);
#endif
  return result;
}

[[nodiscard]] bool cl_mode(const Arguments &args) {
  const llvm::ArrayRef<const char *> initial(args);
  const llvm::ArrayRef<const char *> options = initial.slice(1);
  const llvm::StringRef mode = clang::driver::getDriverMode(args[0], options);
  const bool cl = clang::driver::IsClangCL(mode);
  return cl;
}

[[nodiscard]] int run(const int count, char **const values) {
  clang::noteBottomOfStack();
  llvm::setBugReportMsg("PLEASE submit a bug report to " BUG_REPORT_URL
                        " and include the crash backtrace and"
                        " dumped files.\n");
  llvm::BumpPtrAllocator storage;
  llvm::BumpPtrAllocator toolStorage;
  Arguments args(values, values + count);
  if (llvm::sys::Process::FixupStandardFileDescriptors())
    return 1;
  llvm::InitializeAllTargets();

  const bool cl = cl_mode(args);
  const llvm::IntrusiveRefCntPtr<llvm::vfs::FileSystem> files =
      llvm::vfs::getRealFileSystem();
  if (llvm::Error error =
          clang::driver::expandResponseFiles(args, cl, storage, files.get()))
    return report(std::move(error));
  if (!selected(args))
    return reject();
  const int result = invoke(args, *files, toolStorage);
  return result;
}

} // namespace
} // namespace portman

int main(int argc, char **argv) {
  if (argc < 1 || argv == nullptr || argv[0] == nullptr)
    return 1;
  // Clang opts in to the pipe handler and POSIX utility signal handling.
  llvm::InitLLVM runtime(argc, argv, true, true);
  const int result = portman::run(argc, argv);
  return result;
}
