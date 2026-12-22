// Optional inspection command. The proposal and its price are visible
// even when the input wins. No part of this command edits source or MIR.
#include <stx_priroda/dispatch.hpp>
#include <stx_priroda/flow.hpp>

#include <cinttypes>
#include <cstdio>
#include <exception>
#include <stdexcept>
#include <string_view>

namespace {
using namespace stx_priroda;
using namespace stx_priroda::dispatch;

[[nodiscard]] Policy policy(const std::string_view word) {
    if (word=="longest") return Policy::longest;
    if (word=="conserve") return Policy::conserve;
    if (word=="slack") return Policy::slack;
    throw std::invalid_argument("expected longest, conserve or slack");
}

void cost(const Tick finish,const Pressure peak) {
    std::printf("{\"finish\":%" PRIu64 ",\"peak\":[%u,%u,%u]}",finish,peak.integer,peak.vector,peak.unresolved);
}

void print_order(const Order& order) {
    std::putchar('[');
    for (Count i=0;i<order.length;++i) {
        if (i!=0U) std::putchar(',');
        std::printf("%u",order.sites[i].index);
    }
    std::putchar(']');
}

[[nodiscard]] const char* compare(const Summary& original,const Order& proposed,const bool fits) noexcept {
    if (!fits) return "restores_budget";
    const Pressure peak=original.peak;
    const bool better=proposed.finish<original.finish ||
                      proposed.peak.integer<peak.integer || proposed.peak.vector<peak.vector;
    const bool worse=proposed.finish>original.finish ||
                     proposed.peak.integer>peak.integer || proposed.peak.vector>peak.vector;
    if (better && worse) return "tradeoff";
    if (better) return "improved";
    if (worse) return "regression";
    return "equal";
}

int run(const int argc,char** argv) {
    if (argc<3 || argc>4) {
        std::fputs("usage: stx-dispatch arm64|x86_64 INPUT.flow [slack|longest|conserve]\n",stderr);
        return 2;
    }
    const Architecture target=architecture(argv[1]);
    const char* mode=argc==4?argv[3]:"slack";
    const Policy selected=policy(mode);
    const Document document=read_flow(argv[2],target);
    if (document.program.size()!=1U) throw std::invalid_argument("supply one bounded body");
    const Function id{0U};
    const Tape& tape=document.program.trace(id);
    Scene scene{};
    const Validation valid=scene.prepare(tape);
    if (const Failure* error=std::get_if<Failure>(&valid)) {
        std::printf("{\"status\":\"refused\",\"reason\":\"%s\"}\n",reason(*error));
        return 0;
    }
    const Summary initial=document.program.cost(id).local;
    const Budget limit=budget(target);
    const bool fits=initial.peak.integer<=limit.integer_values && initial.peak.vector<=limit.vector_values;
    const Result proposal=scene.schedule(target,selected);
    std::printf("{\"architecture\":\"%s\",\"policy\":\"%s\",\"input_fits\":%s,\"input\":",
                argv[1],mode,fits?"true":"false");
    cost(initial.finish,initial.peak);
    if (const Failure* error=std::get_if<Failure>(&proposal)) {
        std::printf(",\"status\":\"blocked\",\"reason\":\"%s\",\"selection\":\"%s\"}\n",
                    reason(*error),fits?"input":"unresolved");
        return 0;
    }
    const Order& candidate=std::get<Order>(proposal);
    const char* comparison=compare(initial,candidate,fits);
    const bool accept=!fits || std::string_view(comparison)=="improved";
    std::printf(",\"status\":\"priced\",\"comparison\":\"%s\",\"selection\":\"%s\",\"candidate\":",
                comparison,accept?"candidate":"input");
    cost(candidate.finish,candidate.peak);
    std::fputs(",\"candidate_order\":",stdout);
    print_order(candidate);
    std::puts(",\"semantic_permission\":false}");
    return 0;
}
}

int main(const int argc,char** argv) {
    try {
        const int status=run(argc,argv);
        if (std::fflush(stdout)!=0 || std::ferror(stdout)) return 1;
        return status;
    } catch (const std::exception& failure) {
        std::fprintf(stderr,"stx-dispatch: %s\n",failure.what());
        return 1;
    }
}
