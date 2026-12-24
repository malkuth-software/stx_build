// Compare a hot query against one complete forward pricing pass. Input
// loading, anchor selection and output formatting are outside both clocks.
#include <stx_priroda/flow.hpp>
#include <algorithm>
#include <array>
#include <chrono>
#include <cinttypes>
#include <cstdio>
#include <stdexcept>
#include <vector>

namespace {
using namespace stx_priroda;
using Clock=std::chrono::steady_clock;

struct Request {
    Count module{};
    Function function{};
    Site source{};
    Gap target{};
    Count length{};
};

struct Calendar {
    std::array<Tick,4> issue{};
    std::array<Tick,2> memory{};
    Count items{};
    Count accesses{};
    Tick step{};
    Tick gate{};
    Tick store{};
    Tick through{};
    Tick heavy{};
    Tick end{};
};

void account(const Tape& body,const Count i,const Budget machine,Calendar& clock,std::vector<Tick>& ready) {
    const Operation& op=body.code[i];
    const Kind service=op.kind;
    const Count first=i==0U ? 0U : body.code[i-1U].inputs_end;
    const Count args=static_cast<Count>(body.parameters.size());
    const bool blocking=service==Kind::external_call || service==Kind::call || service==Kind::ordered_call ||
                        service==Kind::fixed_call || service==Kind::cut || service==Kind::opaque;
    if (blocking) {
        const Tick next=clock.end+op.charge;
        clock=Calendar{};
        clock.step=next;
        clock.end=next;
        clock.gate=next;
        ready[i]=next;
        return;
    }
    Tick time=std::max(clock.step,clock.gate);
    const bool memory=service==Kind::load || service==Kind::store;
    const bool heavy=service==Kind::multiply || service==Kind::divide;
    const Count lane=clock.items%machine.issue;
    const Count port=clock.accesses%machine.memory;
    if (service!=Kind::marker) time=std::max(time,clock.issue[lane]);
    if (memory) {
        time=std::max(time,clock.memory[port]);
        time=std::max(time,clock.store);
        if (service==Kind::store) time=std::max(time,clock.through);
    }
    if (heavy) time=std::max(time,clock.heavy);
    for (Count j=first;j<op.inputs_end;++j) {
        const Count ref=body.operands[j].id;
        if (ref!=constant.id && ref>=args) time=std::max(time,ready[ref-args]);
    }
    const Tick done=time+op.charge;
    ready[i]=done;
    clock.end=std::max(clock.end,done);
    clock.step=time;
    if (service!=Kind::marker) {
        clock.issue[lane]=time+1U;
        ++clock.items;
    }
    if (memory) {
        clock.memory[port]=time+1U;
        ++clock.accesses;
        clock.through=std::max(clock.through,done);
        if (service==Kind::store) clock.store=done;
    }
    if (heavy) clock.heavy=time+1U;
    if (service==Kind::branch) clock.gate=done;
}

[[nodiscard]] Tick reprice(const Tape& trace,const Request change,const Budget model,std::vector<Tick>& scratch) {
    const Count from=change.source.index;
    const Count to=change.target.index;
    Calendar calendar{};
    for (Count i=0;i<std::min(from,to);++i) account(trace,i,model,calendar,scratch);
    if (to<from) {
        account(trace,from,model,calendar,scratch);
        for (Count i=to;i<from;++i) account(trace,i,model,calendar,scratch);
    } else {
        for (Count i=from+1U;i<to;++i) account(trace,i,model,calendar,scratch);
        account(trace,from,model,calendar,scratch);
    }
    for (Count i=std::max(from+1U,to);i<trace.code.size();++i) account(trace,i,model,calendar,scratch);
    return calendar.end;
}

struct Sample {
    std::vector<Document> documents{};
    std::vector<Request> terms{};
    std::vector<Tick> scratch{};
    Count widest{};
    void add(const char* file) {
        const Count id=static_cast<Count>(documents.size());
        documents.push_back(read_image(file));
        const Program& module=documents.back().program;
        if (module.architecture()!=documents.front().program.architecture())
            throw std::invalid_argument("mixed architectures");
        for (Count f=0;f<module.size();++f) {
            const Function fn{f};
            const Encoder& index=module.body(fn);
            const Tape& source=module.trace(fn);
            for (Count i=0;i<source.code.size();++i) {
                const Interval range=index.limits(Site{i});
                if (const Limits* edges=std::get_if<Limits>(&range)) {
                    if (terms.size()>2000000U) throw std::length_error("request limit");
                    const Count size=static_cast<Count>(source.code.size());
                    if ((*edges).first.index<i) terms.push_back(Request{id,fn,Site{i},(*edges).first,size});
                    if ((*edges).last.index>i+1U) terms.push_back(Request{id,fn,Site{i},(*edges).last,size});
                    widest=std::max(widest,size);
                }
            }
        }
    }
};

constexpr Count queries=100000U;
using Inputs=std::vector<Request>;

void select(const Sample& data,Inputs& list) {
    if (data.terms.empty()) throw std::invalid_argument("no nontrivial moves");
    Count draw=8721U;
    list.reserve(queries);
    for (Count i=0;i<queries;++i) {
        draw^=draw<<13U;
        draw^=draw>>17U;
        draw^=draw<<5U;
        const Tick position=static_cast<Tick>(draw)*data.terms.size();
        list.push_back(data.terms[static_cast<std::size_t>(position>>32U)]);
    }
}

struct Measured {
    Tick digest{};
    double nanoseconds{};
};

template<bool cached>
[[nodiscard]] Measured batch(const Sample& data,const Inputs& list,std::vector<Tick>& scratch) {
    const Budget machine=budget(data.documents.front().program.architecture());
    Measured record{};
    const Clock::time_point start=Clock::now();
    for (const Request& test : list) {
        const Program& module=data.documents[test.module].program;
        if constexpr (cached) {
            const Encoder& index=module.body(test.function);
            const Quote value=index.move(test.source,test.target);
            record.digest+=std::get<Price>(value).finish;
        } else {
            const Tape& body=module.trace(test.function);
            record.digest+=reprice(body,test,machine,scratch);
        }
    }
    const Clock::time_point finish=Clock::now();
    const std::chrono::duration<double,std::nano> delta=finish-start;
    record.nanoseconds=delta.count()/static_cast<double>(list.size());
    return record;
}

int run(const int argc,char** argv) {
    if (argc<2 || argc>33) return 2;
    Sample data{};
    data.documents.reserve(static_cast<std::size_t>(argc-1));
    for (int j=1;j<argc;++j) data.add(argv[j]);
    data.scratch.resize(data.widest);
    Inputs requests{};
    select(data,requests);
    Tick sites=0;
    for (const Request& item : requests) sites+=item.length;
    const Budget model=budget(data.documents.front().program.architecture());
    for (const Request& item : data.terms) {
        const Program& module=data.documents[item.module].program;
        const Encoder& index=module.body(item.function);
        const Quote quote=index.move(item.source,item.target);
        const Tick actual=reprice(module.trace(item.function),item,model,data.scratch);
        if (std::get<Price>(quote).finish!=actual) throw std::logic_error("replay mismatch");
    }
    std::puts("round,distinct_moves,queries,total_sites,cached_ns,replay_ns,checksum");
    for (Count i=0;i<=10U;++i) {
        Measured x{};
        Measured y{};
        if (i%2U==0U) {
            x=batch<true>(data,requests,data.scratch);
            y=batch<false>(data,requests,data.scratch);
        } else {
            y=batch<false>(data,requests,data.scratch);
            x=batch<true>(data,requests,data.scratch);
        }
        if (x.digest!=y.digest) throw std::logic_error("comparison mismatch");
        if (i!=0U) std::printf("%u,%zu,%u,%" PRIu64 ",%.3f,%.3f,%" PRIu64 "\n",
                              i,data.terms.size(),queries,sites,x.nanoseconds,y.nanoseconds,x.digest);
    }
    return 0;
}
}

int main(const int argc,char** argv) {
    try {
        const int status=run(argc,argv);
        return status;
    } catch (const std::exception& error) {
        std::fprintf(stderr,"%s\n",error.what());
        return 1;
    }
}
