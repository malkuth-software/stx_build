#pragma once

// Independent reference for the tests. Enumerate available register
// counts and the number of parent slots a call can preserve. No ordering
// or frame-selection logic from the solver is used here.
#include <stx_priroda/hierarchy.hpp>
#include <algorithm>
#include <array>
#include <limits>
#include <stdexcept>

namespace frame_oracle {
using namespace stx_priroda;
constexpr Tick impossible=std::numeric_limits<Tick>::max();
constexpr Count maximum=8U;

struct Table {
    std::array<Tick,maximum+1U> charges{};
    Count local{};
};

inline void check(const bool condition) {
    if (!condition) throw std::logic_error("frame reference mismatch");
}

[[nodiscard]] inline Count start(const Count id,const Count inputs) noexcept {
    if (id<inputs) return 0U;
    return 1U+id-inputs;
}

[[nodiscard]] inline Bank bank(const Tape& tape,const Count id) {
    if (id<tape.parameters.size()) return tape.parameters.at(id);
    return tape.code.at(id-tape.parameters.size()).bank;
}

inline void test_bank(const Program& p,const std::vector<hierarchy::Record>& records,const bool prior,
                      const Bank reg,const Count capacity) {
    check(capacity<=maximum);
    std::vector<Table> rows(p.size());
    std::vector<Count> last{};
    std::vector<Count> active{};
    std::vector<Count> ends{};
    for (Count j=0;j<p.size();++j) {
        const Function id{j};
        const Tape& t=p.trace(id);
        const Count n=static_cast<Count>(t.code.size());
        const Count args=static_cast<Count>(t.parameters.size());
        last.assign(args+n,0U);
        active.assign(n+1U,0U);
        ends.assign(n+2U,0U);
        Count cursor=0U;
        for (Count s=0;s<n;++s) {
            while (cursor<t.code[s].inputs_end) {
                const Count v=t.operands.at(cursor).id;
                if (v!=constant.id) last.at(v)=s+1U;
                ++cursor;
            }
        }
        for (const Value v : t.exports) last.at(v.id)=n+1U;
        for (Count v=0U;v<args+n;++v) {
            if (!last[v] || bank(t,v)!=reg) continue;
            ++active.at(start(v,args));
            ++ends.at(last[v]);
        }
        Table& here=rows[j];
        Count now=0U;
        for (Count g=0;g<=n;++g) {
            check(now>=ends[g]);
            now-=ends[g];
            now+=active[g];
            active[g]=now;
            here.local=std::max(here.local,now);
        }
        for (const Binding edge : p.bindings(id))
            here.local=std::max(here.local,rows.at(edge.callee.index).local);
        here.charges.fill(impossible);
        for (Count slots=here.local;slots<=capacity;++slots) {
            Tick total=0;
            for (const Binding edge : p.bindings(id)) {
                const Count i=edge.call.index;
                const Table& sub=rows.at(edge.callee.index);
                const Count result=static_cast<Count>(last[args+i]!=0U && t.code[i].bank==reg);
                const Count kept=active.at(i+1U)-result;
                check(kept<=slots);
                Tick best=impossible;
                for (Count saves=0;saves<=kept;++saves) {
                    const Count available=slots-kept+saves;
                    const Tick price=sub.charges.at(available);
                    if (price!=impossible) best=std::min(best,price+saves);
                }
                check(best!=impossible && best<impossible-total);
                total+=best;
            }
            here.charges[slots]=total;
        }
        const hierarchy::Record& r=records.at(j);
        const hierarchy::Frames& f=prior?r.original.frames:r.selected.frames;
        const Count expected=reg==Bank::integer?f.local_peak.integer:f.local_peak.vector;
        const Tick pairs=reg==Bank::integer?f.integer_pairs:f.vector_pairs;
        check(here.local==expected);
        if (here.local<=capacity) check(here.charges[capacity]==pairs);
        else check(here.charges[capacity]==impossible);
    }
}

inline void verify(const Program& input,const hierarchy::Solution& output) {
    const Budget limits=budget(input.architecture());
    test_bank(input,output.records,true,Bank::integer,limits.integer_values);
    test_bank(input,output.records,true,Bank::vector,limits.vector_values);
    test_bank(output.program,output.records,false,Bank::integer,limits.integer_values);
    test_bank(output.program,output.records,false,Bank::vector,limits.vector_values);
}
} // namespace frame_oracle
