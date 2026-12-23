#pragma once
#include <cstdint>

namespace llvm {
class AAResults;
class ScheduleDAGMI;
class ScheduleDAGMILive;
class SUnit;
}

// LLVM is compiled in its original language mode. Keep the C++20
// types and reusable storage on the far side of this narrow interface.
namespace stx_machine {
class Session final {
public:
    explicit Session(const llvm::ScheduleDAGMILive& owner) noexcept;
    ~Session();
    Session(const Session&)=delete;
    Session& operator=(const Session&)=delete;
    void observe(llvm::AAResults* alias);
    void start() noexcept;
    void picking() noexcept;
    void picked(const llvm::SUnit& instruction,bool top);
    void finish();
private:
    const llvm::ScheduleDAGMILive& owner_;
    llvm::AAResults* alias_{};
    bool active_{};
};

[[nodiscard]] bool earlier(const llvm::ScheduleDAGMI& owner,unsigned candidate,
                           unsigned incumbent,bool top) noexcept;
} // namespace stx_machine
