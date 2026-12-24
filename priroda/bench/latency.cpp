#include <stx_priroda/encoder.hpp>
#include <algorithm>
#include <array>
#include <chrono>
#include <cinttypes>
#include <cstdio>
#include <exception>
#include <stdexcept>
#include <vector>

namespace {
using namespace stx_priroda;
using Clock = std::chrono::steady_clock;

struct Query {
    Site call{};
    Gap gap{};
    Site source{};
    Site consumer{};
};

struct Stream {
    Count state{94871U};
    [[nodiscard]] Count number(const Count bound) noexcept {
        state ^= state << 13U;
        state ^= state >> 17U;
        state ^= state << 5U;
        const std::uint64_t product = static_cast<std::uint64_t>(state)*bound;
        const Count output=static_cast<Count>(product>>32U);
        return output;
    }
};

[[nodiscard]] double ns(const Clock::time_point start) {
    const Clock::time_point stop=Clock::now();
    const std::chrono::duration<double,std::nano> span=stop-start;
    const double value=span.count();
    return value;
}

// A mix of dependent chains, parallel work and explicit independent
// calls every 64 sites. No crossing queries are silently discarded.
void make(Tape& tape, const Count size) {
    Stream stream{};
    tape.parameters.assign(8U,Bank::integer);
    tape.code.reserve(size);
    tape.operands.reserve(static_cast<std::size_t>(size)*2U);
    std::array<Value,8> live{};
    for (Count k=0;k<8U;++k) live[k]=Value{k};
    constexpr std::array<Kind,8> kinds{Kind::load,Kind::compute,Kind::multiply,Kind::compute,
                                      Kind::load,Kind::store,Kind::compute,Kind::decision};
    constexpr std::array<Tick,8> charges{8,1,3,1,8,2,1,1};
    for (Count i=0;i<size;++i) {
        if (i%64U==31U) {
            const std::array<Value,1> arg{Value{0}};
            live[0]=tape.append(Kind::call,Bank::integer,12U,arg);
            continue;
        }
        const Count bank=stream.number(8);
        const Count kind=stream.number(8);
        const std::array<Value,2> input{live[bank],live[stream.number(8)]};
        const std::size_t count=kind==1U || kind==5U ? 2U : 1U;
        if (kind==5U) {
            const Value token=tape.append(kinds[kind],Bank::none,charges[kind],input);
            static_cast<void>(token);
        } else {
            live[bank]=tape.append(kinds[kind],Bank::integer,charges[kind],
                                    std::span<const Value>(input.data(),count));
        }
    }
}

[[nodiscard]] Tick consume(const Quote& quote) {
    const Price& result=std::get<Price>(quote);
    return result.finish;
}

void run(const Count size, const Architecture arch, const char* label) {
    Tape tape{};
    make(tape,size);
    const Clock::time_point begin=Clock::now();
    const Encoder index(tape,arch);
    const double encode_ns=ns(begin);
    const Summary initial=index.summary();
    Stream rng{};
    constexpr Count samples=100000U;
    std::vector<Query> cases(samples);
    for (Query& test : cases) {
        const Count pivot=rng.number(size-1U);
        const Site anchor{64U*rng.number(size/64U)+31U};
        const Limits limits=std::get<Limits>(index.limits(anchor));
        const Count dest=limits.first.index+rng.number(limits.last.index-limits.first.index+1U);
        test=Query{anchor,Gap{dest},Site{pivot},
                   Site{pivot+1U+rng.number(size-pivot-1U)}};
    }
    // Untimed input generation and warm-up. Every output contributes to
    // the reported checksum. All queries use the same immutable index.
    Tick digest=0;
    for (const Query test : cases) digest+=consume(index.move(test.call,test.gap));
    for (unsigned round=0;round<7U;++round) {
        const Clock::time_point start=Clock::now();
        for (const Query test : cases) digest+=consume(index.move(test.call,test.gap));
        const double move_time=ns(start);
        const Clock::time_point begin_edge=Clock::now();
        for (const Query test : cases) digest+=consume(index.edge(test.source,test.consumer,3U));
        const double edge_time=ns(begin_edge);
        const Clock::time_point begin_price=Clock::now();
        for (const Query test : cases) digest+=consume(index.retime(test.source,5U));
        const double price_time=ns(begin_price);
        const Clock::time_point begin_live=Clock::now();
        for (const Query test : cases) {
            const Inventory value=index.move_pressure(test.call,test.gap);
            digest+=std::get<Pressure>(value).integer;
        }
        const double live_time=ns(begin_live);
        std::printf("%s,%u,%u,%u,%.0f,%" PRIu64 ",%.3f,%.3f,%.3f,%.3f,%" PRIu64 "\n",
                    label,size,round,samples,encode_ns,initial.encoded_bytes,move_time/samples,
                    edge_time/samples,price_time/samples,live_time/samples,digest);
    }
}
}

int main() {
    try {
        std::puts("architecture,sites,round,queries,encode_ns,index_bytes,move_ns,edge_ns,retime_ns,pressure_ns,checksum");
        constexpr std::array<Count,3> sizes{1024U,65536U,1048576U};
        for (const Count size : sizes) {
#if defined(__aarch64__) || defined(_M_ARM64)
            run(size,Architecture::arm64,"arm64");
#else
            run(size,Architecture::x86_64,"x86_64");
#endif
        }
        return 0;
    } catch (const std::exception& error) {
        std::fprintf(stderr,"%s\n",error.what());
        return 1;
    }
}
