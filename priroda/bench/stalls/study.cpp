#include <stx_priroda/hierarchy.hpp>
#include <stx_priroda/stalls.hpp>
#include "scenes.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cinttypes>
#include <cstdio>
#include <cstdlib>
#include <stdexcept>
#include <string_view>

// Compares what each level recovers of one planted schedule. Usage:
//   priroda-stalls ARCH SITES DENSITY drift|shuffle SWEEPS ENDLESS FIRST_SEED SCENES
namespace {
using namespace stx_priroda;
using stalls::Grain;
using stalls::Proposal;
using stalls_study::Disorder;
using stalls_study::Scene;
using stalls_study::Shape;
using stalls_study::Stream;
using Clock=std::chrono::steady_clock;

enum Method : Count { scramble, windows, islands, site, repeated, block, blind, methods };
constexpr std::array<const char*,methods> names{"scramble","windows29","islands29","site","site-repeated","stall-blocks","blocks-blind"};

struct Total {
    Tick finish{};
    Tick longer{};
    Tick mixed{};
    std::uint64_t nanoseconds{};
    Count changed{};
    Count best{};
    // Within the budget. Only the finish of an order that fits is real.
    Count fits{};
    Tick real{};
    Tick floor{};
    // Against ordering by site over the whole window.
    Count wins{};
    Count losses{};
    // Against the same number of further passes by site.
    Count gains{};
    Count falls{};
};

struct Delays { std::vector<Tick> longer{}; std::vector<Tick> mixed{}; };

[[nodiscard]] Tick with(const Tape& tape,const Architecture architecture,const std::vector<Site>& order,
                        const std::vector<Tick>& charges) {
    Tape other=tape;
    for (Count i=0U;i<charges.size();++i) other.code[i].charge=charges[i];
    if (!order.empty()) other=stalls::rearranged(other,order);
    const Encoder model(other,architecture);
    return model.summary().finish;
}

[[nodiscard]] Count number(const char* text) {
    const long value=std::strtol(text,nullptr,10);
    if (value<0) throw std::invalid_argument("number");
    return static_cast<Count>(value);
}

int run(const int argc,char** argv) {
    if (argc!=9) {
        std::fputs("usage: priroda-stalls arm64|x86_64 SITES DENSITY drift|shuffle SWEEPS ENDLESS SEED SCENES\n",stderr);
        return 2;
    }
    const std::string_view machine(argv[1]);
    const Architecture architecture=machine=="arm64"?Architecture::arm64:Architecture::x86_64;
    const Shape shape{architecture,number(argv[2]),number(argv[3]),number(argv[6]),true};
    const Disorder kind=std::string_view(argv[4])=="drift"?Disorder::drift:Disorder::shuffle;
    const Count sweeps=number(argv[5]);
    const Count seed=number(argv[7]);
    const Count scenes=number(argv[8]);
    std::array<Total,methods> totals{};
    Tick floor=0U;
    std::uint64_t sites=0U;
    Count by_block=0U;
    Count passes=0U;
    Count over=0U;
    Count relieved=0U;
    hierarchy::Level grouped{};
    for (Count s=0U;s<scenes;++s) {
        const Scene scene=stalls_study::plant(shape,seed+s);
        const std::vector<Site> mess=stalls_study::disorder(scene,architecture,kind,sweeps,seed+s);
        const Tape tape=stalls::rearranged(scene.planted,mess);
        const Count n=static_cast<Count>(tape.code.size());
        sites+=n;
        floor+=scene.floor;
        std::vector<Bound> services{};
        Delays delays{};
        Stream stream{seed+s};
        for (Count i=0U;i<n;++i) {
            const Tick charge=tape.code[i].charge;
            const bool open=scene.endless[mess[i].index]!=0U;
            services.push_back(open?Bound::at_least(charge):Bound::exact(charge));
            delays.longer.push_back(charge+(open?100U:0U));
            delays.mixed.push_back(charge+(open && stream.chance(50U)?100U:0U));
        }
        const bool known=shape.endless==0U;
        const std::span<const Bound> given=known?std::span<const Bound>{}:std::span<const Bound>(services);
        std::array<std::vector<Site>,methods> orders{};
        std::array<Tick,methods> finish{};
        std::array<Pressure,methods> peak{};
        const Claim incoming=stalls::price(tape,architecture);
        const Budget limits=budget(architecture);
        over+=static_cast<Count>(incoming.peak.integer>limits.integer_values ||
                                 incoming.peak.vector>limits.vector_values);
        finish[scramble]=incoming.time.lower();
        peak[scramble]=incoming.peak;
        {
            Program program(architecture);
            const Function body=program.add(stx_priroda::Contract{1U,Bank::integer},tape,{});
            const Clock::time_point start=Clock::now();
            const hierarchy::Solution solved=hierarchy::solve(program);
            const Clock::time_point stop=Clock::now();
            const hierarchy::Record& record=solved.records.at(body.index);
            finish[windows]=record.micro.elapsed;
            finish[islands]=record.regions.elapsed;
            peak[windows]=record.micro.peak;
            peak[islands]=record.regions.peak;
            orders[islands]=record.order;
            grouped.proposed+=record.groups.proposed;
            grouped.reordered+=record.groups.reordered;
            grouped.committed+=record.groups.committed;
            const std::uint64_t spent=static_cast<std::uint64_t>(
                std::chrono::duration_cast<std::chrono::nanoseconds>(stop-start).count());
            totals[islands].nanoseconds+=spent;
        }
        for (Count m=site;m<methods;++m) {
            const Grain grain=m==site?Grain::site:(m==repeated?Grain::repeated:Grain::block);
            const Clock::time_point start=Clock::now();
            Proposal result=m==blind?stalls::propose(tape,architecture,grain)
                                    :stalls::propose(tape,architecture,grain,given);
            const Clock::time_point stop=Clock::now();
            totals[m].nanoseconds+=static_cast<std::uint64_t>(
                std::chrono::duration_cast<std::chrono::nanoseconds>(stop-start).count());
            finish[m]=result.after.time.lower();
            peak[m]=result.after.peak;
            orders[m]=std::move(result.order);
            if (m==block) {
                by_block+=result.audit.by_block;
                relieved+=result.audit.relieved;
                passes+=result.audit.passes;
            }
        }
        for (Count m=0U;m<methods;++m) {
            Total& total=totals[m];
            total.finish+=finish[m];
            if (fits(peak[m],limits)) {
                ++total.fits;
                total.real+=finish[m];
                total.floor+=scene.floor;
            }
            total.changed+=static_cast<Count>(finish[m]<finish[scramble]);
            total.best+=static_cast<Count>(finish[m]==scene.floor);
            total.wins+=static_cast<Count>(finish[m]<finish[site]);
            total.losses+=static_cast<Count>(finish[m]>finish[site]);
            total.gains+=static_cast<Count>(finish[m]<finish[repeated]);
            total.falls+=static_cast<Count>(finish[m]>finish[repeated]);
            if (known || m==windows) continue;
            total.longer+=with(tape,architecture,orders[m],delays.longer);
            total.mixed+=with(tape,architecture,orders[m],delays.mixed);
        }
    }
    std::printf("%s sites=%u density=%u %s %u endless=%u seeds=%u+%u floor=%" PRIu64
                " over_budget=%u relieved=%u block_orders=%u passes=%.1f\n",argv[1],shape.sites,shape.density,argv[4],sweeps,
                shape.endless,seed,scenes,floor,over,relieved,by_block,static_cast<double>(passes)/scenes);
    std::printf("  islands: %u windows proposed, %u reordered, %u kept\n",
                grouped.proposed,grouped.reordered,grouped.committed);
    for (Count m=0U;m<methods;++m) {
        if (m==blind && !shape.endless) continue;
        const Total& t=totals[m];
        std::printf("  %-14s finish %9" PRIu64 "  x%.4f  fits %4u  real x%.4f  best %4u  faster %4u  vs-site +%u -%u  vs-repeated +%u -%u  ns/site %.0f",
                    names[m],t.finish,static_cast<double>(t.finish)/static_cast<double>(floor),t.fits,
                    t.fits?static_cast<double>(t.real)/static_cast<double>(t.floor):0.0,t.best,t.changed,
                    t.wins,t.losses,t.gains,t.falls,static_cast<double>(t.nanoseconds)/static_cast<double>(sites));
        if (shape.endless && m!=windows)
            std::printf("  long %" PRIu64 " mixed %" PRIu64,t.longer,t.mixed);
        std::puts("");
    }
    return 0;
}
} // namespace

int main(const int argc,char** argv) {
    try {
        return run(argc,argv);
    } catch (const std::exception& error) {
        std::fprintf(stderr,"priroda-stalls: %s\n",error.what());
        return 1;
    }
}
