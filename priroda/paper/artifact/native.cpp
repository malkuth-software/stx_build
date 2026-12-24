// Link the generated Mach-O assembly once. Time direct calls after
// checking the value and input alias contract for all nine symbols.
#include "kernel.hpp"
#include <array>
#include <chrono>
#include <cinttypes>
#include <cstdio>
#include <stdexcept>

namespace issue {
extern "C" {
    decltype(issue_score) a53_stock;
    decltype(issue_score) a53_control;
    decltype(issue_score) a53_scheduled;
    decltype(issue_score) a55_stock;
    decltype(issue_score) a55_control;
    decltype(issue_score) a55_scheduled;
    decltype(issue_score) m4_stock;
    decltype(issue_score) m4_control;
    decltype(issue_score) m4_scheduled;
}

using Kernel=decltype(issue_score);
using Clock=std::chrono::steady_clock;
constexpr std::array<Kernel*,9> versions{
    a53_stock,a53_control,a53_scheduled,a55_stock,a55_control,a55_scheduled,
    m4_stock,m4_control,m4_scheduled
};

struct Stream {
    std::uint64_t state{0x43eb22a601f98c65ULL};
    [[nodiscard]] Word draw() noexcept {
        state=state*6364136223846793005ULL+1442695040888963407ULL;
        const Word value=static_cast<Word>(state>>32U);
        return value;
    }
};

void verify() {
    Stream stream{};
    constexpr std::array<Word,8> limits{0U,1U,2U,3U,0x7fffffffU,0x80000000U,0xfffffffeU,0xffffffffU};
    std::array<Word,8> values{};
    for (Word trial=0;trial<1000000U;++trial) {
        for (Word& v : values) v=stream.draw();
        if (trial<32768U) values=limits;
        const Word selected=trial<32768U?trial:stream.draw();
        const Tap tap{values[selected&7U]};
        const Word& right=values[(selected>>3U)&7U];
        const Word& sample=values[(selected>>6U)&7U];
        const Word& origin=values[(selected>>9U)&7U];
        const Word& left=values[(selected>>12U)&7U];
        const Word expected=issue_score(tap,right,sample,origin,left);
        for (Kernel* fn : versions) {
            const Word actual=fn(tap,right,sample,origin,left);
            if (expected!=actual) throw std::logic_error("kernel result mismatch");
        }
    }
}

struct Inputs {
    Word gain{};
    Word right{};
    Word sample{};
    Word origin{};
    Word left{};
};

constexpr Word batch=256U;
constexpr Word repeat=4096U;
constexpr Word rounds=36U;
using Cases=std::array<Inputs,batch>;
struct Result {
    std::int64_t ns{};
    Word value{};
};

template<Kernel* task,bool dependent>
[[nodiscard]] Result run(const Cases& cases) {
    Word answer=0x12345678U;
    const Clock::time_point start=Clock::now();
    for (Word block=0;block<repeat;++block) {
        for (const Inputs& in : cases) {
            const Tap view{in.gain};
            if constexpr (dependent) {
                const Word input=in.sample+answer;
                answer=task(view,in.right,input,in.origin,in.left);
            } else {
                const Word item=task(view,in.right,in.sample,in.origin,in.left);
                answer+=item;
            }
        }
    }
    const Clock::duration spent=Clock::now()-start;
    const std::chrono::nanoseconds ns=std::chrono::duration_cast<std::chrono::nanoseconds>(spent);
    return Result{ns.count(),answer};
}

using Measure=decltype(run<a53_stock,false>);
using Trio=std::array<Measure*,3>;
struct Mode {
    const char* target{};
    const char* inputs{};
    Trio versions{};
};

constexpr std::array<Mode,6> trials{
    Mode{"a53","parallel",{run<a53_stock,false>,run<a53_control,false>,run<a53_scheduled,false>}},
    Mode{"a55","parallel",{run<a55_stock,false>,run<a55_control,false>,run<a55_scheduled,false>}},
    Mode{"m4","parallel",{run<m4_stock,false>,run<m4_control,false>,run<m4_scheduled,false>}},
    Mode{"a53","chain",{run<a53_stock,true>,run<a53_control,true>,run<a53_scheduled,true>}},
    Mode{"a55","chain",{run<a55_stock,true>,run<a55_control,true>,run<a55_scheduled,true>}},
    Mode{"m4","chain",{run<m4_stock,true>,run<m4_control,true>,run<m4_scheduled,true>}}
};
using Order=std::array<Word,3>;
constexpr std::array<Order,6> permutations{
    Order{0,1,2},Order{1,2,0},Order{2,0,1},Order{2,1,0},Order{1,0,2},Order{0,2,1}
};

void compare(const Mode& mode,const Cases& cases,const Word round,const Word sequence,
             const bool measured) {
    std::array<Result,3> records{};
    for (const Word k : permutations[sequence]) records[k]=mode.versions[k](cases);
    if (records[0].value!=records[1].value || records[1].value!=records[2].value)
        throw std::logic_error("workload result mismatch");
    if (measured) {
        std::printf("%s,%s,%u,%u,%u,%" PRId64 ",%" PRId64 ",%" PRId64 ",%u\n",
                    mode.target,mode.inputs,round,sequence,repeat*batch,records[0].ns,
                    records[1].ns,records[2].ns,records[0].value);
    }
}

void time_all() {
    Stream stream{};
    Cases cases{};
    for (Inputs& in : cases)
        in=Inputs{stream.draw(),stream.draw(),stream.draw(),stream.draw(),stream.draw()};
    for (const Mode& mode : trials) compare(mode,cases,0U,0U,false);
    std::puts("target,inputs,round,sequence,calls,stock_ns,control_ns,scheduled_ns,value");
    for (Word r=0;r<rounds;++r) {
        for (Word k=0;k<trials.size();++k) {
            const Word index=(k+r)%6U;
            const Word sequence=(r+index)%6U;
            compare(trials[index],cases,r,sequence,true);
        }
    }
}
} // namespace issue

int main() {
    try {
        issue::verify();
        std::fputs("1000000 inputs including 32768 extreme and aliased cases, 9 variants matched\n",stderr);
        issue::time_all();
        if (std::fflush(stdout)!=0 || std::ferror(stdout)!=0) return 1;
        return 0;
    } catch (const std::exception& error) {
        std::fprintf(stderr,"%s\n",error.what());
        return 1;
    }
}
