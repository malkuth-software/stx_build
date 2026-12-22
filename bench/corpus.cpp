// Worker-only differential benchmark. All edits are index experiments on
// numeric observations. This executable does not change source or bitcode.
#include <stx_priroda/flow.hpp>
#include <algorithm>
#include <array>
#include <chrono>
#include <cinttypes>
#include <cstdio>
#include <stdexcept>
#include <string>
#include <vector>

namespace {
using namespace stx_priroda;
using Clock=std::chrono::steady_clock;
struct Findings {
    Tick sites{};
    Tick records{};
    Tick storage{};
    Tick opaque{};
    Tick fixed{};
    Tick pure{};
    Tick ordered{};
    Tick external{};
    Tick mobile{};
    Tick sampled{};
    Tick upper{};
    Tick lower{};
    Tick equal{};
    Tick delays{};
    Tick digest{};
    Tick call_ticks{};
    Tick transport{};
    Tick transform{};
    Tick branches{};
    Tick loads{};
    Tick operations{};
    Tick frozen{};
    Tick structural{};
    Tick partial{};
    Count longest{};
    Count most_movable{};
    Count chosen{};
    Count call{};
    Count gap{};
};

[[nodiscard]] Tick interval(const Clock::time_point start) {
    const Clock::duration span=Clock::now()-start;
    const std::chrono::nanoseconds ns=std::chrono::duration_cast<std::chrono::nanoseconds>(span);
    const Tick result=static_cast<Tick>(ns.count());
    return result;
}

[[nodiscard]] Count first(const Tape& tape,const Count number) {
    if (number==0U) return 0U;
    return tape.code[number-1U].inputs_end;
}

// The expensive comparator. Physically shift the operation and update every
// affected SSA ID in a new tape. The reference never uses the old price tables.
[[nodiscard]] Summary replay(const Tape& baseline,const Count old,const Count gap,const Architecture arch) {
    const Count n=static_cast<Count>(baseline.code.size());
    const Count args=static_cast<Count>(baseline.parameters.size());
    std::vector<Count> ids(args+n,0U);
    for (Count i=0;i<args;++i) ids[i]=i;
    for (Count i=0;i<n;++i) {
        Count next=i;
        if (i==old) next=gap>old ? gap-1U : gap;
        else if (gap<=i && i<old) ++next;
        else if (old<i && i<gap) --next;
        ids[args+i]=args+next;
    }
    Tape copy{};
    copy.parameters=baseline.parameters;
    copy.code.reserve(n);
    copy.operands.reserve(baseline.operands.size());
    std::vector<Value> values{};
    for (Count i=0;i<=n;++i) {
        if (i==old) continue;
        if (i==gap) {
            values.clear();
            const Operation& moving=baseline.code[old];
            for (Count j=first(baseline,old);j<moving.inputs_end;++j) {
                const Value raw=baseline.operands[j];
                values.push_back(raw.id==constant.id ? constant : Value{ids[raw.id]});
            }
            const Value mapped=copy.append(moving.kind,moving.bank,moving.charge,values);
            if (mapped.id!=ids[args+old]) throw std::logic_error("move ID");
        }
        if (i==n) break;
        values.clear();
        const Operation& op=baseline.code[i];
        for (Count j=first(baseline,i);j<op.inputs_end;++j) {
            const Value raw=baseline.operands[j];
            values.push_back(raw.id==constant.id ? constant : Value{ids[raw.id]});
        }
        const Value mapped=copy.append(op.kind,op.bank,op.charge,values);
        if (mapped.id!=ids[args+i]) throw std::logic_error("site ID");
    }
    for (const Value value : baseline.exports) copy.exports.push_back(Value{ids[value.id]});
    const Encoder fresh(copy,arch);
    return fresh.summary();
}

void sample(const Program& book,const Function body,const Site here,const Gap gap,Findings& counts) {
    const Encoder& index=book.body(body);
    const Quote price=index.move(here,gap);
    const Price& actual=std::get<Price>(price);
    const Inventory peak=index.move_pressure(here,gap);
    const Pressure& pressure=std::get<Pressure>(peak);
    const Tape& tape=book.trace(body);
    const Summary rebuilt=replay(tape,here.index,gap.index,book.architecture());
    if (actual.finish!=rebuilt.finish || pressure.integer!=rebuilt.peak.integer ||
        pressure.vector!=rebuilt.peak.vector || pressure.unresolved!=rebuilt.peak.unresolved) {
        throw std::logic_error("cached move differs from reconstruction");
    }
    ++counts.sampled;
    counts.digest+=actual.finish;
    if (actual.delta<0) ++counts.lower;
    else if (actual.delta>0) ++counts.upper;
    else ++counts.equal;
    const Count size=static_cast<Count>(tape.code.size());
    if (size>counts.most_movable) {
        counts.most_movable=size;
        counts.chosen=body.index;
        counts.call=here.index;
        counts.gap=gap.index;
    }
}

void inspect(const Program& program,Findings& counts) {
    for (Count f=0;f<program.size();++f) {
        const Function id{f};
        const Encoder& index=program.body(id);
        const Tape& tape=program.trace(id);
        const Summary stats=index.summary();
        counts.sites+=stats.sites;
        counts.storage+=program.cost(id).local.encoded_bytes;
        counts.records+=stats.anchors;
        counts.opaque+=stats.work.unknown_calls;
        counts.call_ticks+=stats.work.call;
        counts.transport+=stats.work.transport;
        counts.transform+=stats.work.transform;
        counts.branches+=stats.work.decision;
        counts.loads+=stats.work.loads;
        counts.operations+=stats.site_visits;
        counts.frozen+=program.cost(id).invocations-1U;
        counts.longest=std::max(stats.sites,counts.longest);
        if (stats.work.unknown_calls!=0U) ++counts.partial;
        for (Count i=0;i<stats.sites;++i) {
            const Operation& op=tape.code[i];
            if (op.kind==Kind::marker) ++counts.structural;
            if (op.kind==Kind::fixed_call) ++counts.fixed;
            if (op.kind==Kind::load && op.charge>1U) {
                const Quote priced=index.retime(Site{i},1U);
                if (std::get<Price>(priced).delta<0) ++counts.delays;
            }
            if (op.kind==Kind::call) ++counts.pure;
            else if (op.kind==Kind::ordered_call) ++counts.ordered;
            else if (op.kind==Kind::external_call) ++counts.external;
            else continue;
            const Interval raw=index.limits(Site{i});
            const Limits range=std::get<Limits>(raw);
            if (range.first.index==i && range.last.index==i+1U) continue;
            ++counts.mobile;
            if (range.first.index<i) sample(program,id,Site{i},range.first,counts);
            if (range.last.index>i+1U) sample(program,id,Site{i},range.last,counts);
        }
    }
}

void measure(const char* name,const Architecture arch,const unsigned input) {
    const Clock::time_point start=Clock::now();
    const Document doc=read_flow(name,arch);
    const Tick parse=interval(start);
    std::vector<std::uint8_t> image{};
    const Clock::time_point packing=Clock::now();
    Image::pack(doc,image);
    const Tick written=interval(packing);
    const Clock::time_point reading=Clock::now();
    const Document copy=Image::open(image);
    const Tick loaded=interval(reading);
    if (doc.labels!=copy.labels) throw std::logic_error("label mismatch");
    Findings counts{};
    inspect(copy.program,counts);
    for (Count f=0;f<doc.program.size();++f) {
        const Summary before=doc.program.body(Function{f}).summary();
        const Summary after=copy.program.body(Function{f}).summary();
        if (before.finish!=after.finish || after.site_visits!=0U) throw std::logic_error("cache mismatch");
        counts.operations+=before.site_visits;
    }
    const std::array<Tick,28> data{
        doc.program.size(),counts.sites,counts.records,counts.opaque,counts.fixed,counts.pure,counts.ordered,counts.external,
        counts.mobile,counts.sampled,counts.lower,counts.equal,counts.upper,counts.loads,
        counts.delays,counts.partial,counts.frozen,counts.longest,counts.most_movable,
        counts.chosen,counts.call,counts.gap,counts.storage,image.size(),parse,written,loaded,doc.program.shapes()};
    std::printf("%u",input);
    for (const Tick value : data) std::printf(",%" PRIu64,value);
    std::puts("");
    std::fflush(stdout);
}
}

int main(const int argc,char** argv) {
    if (argc<3) return 2;
    std::puts("index,bodies,sites,anchors,opaque,fixed,pure,ordered,external,mobile,checked,lower,equal,higher,loads,"
              "sensitive,partial,expanded_calls,longest,longest_mobile,body,call,gap,index_bytes,image_bytes,"
              "import_ns,pack_ns,open_ns,encodings");
    unsigned errors=0;
    for (int i=2;i<argc;++i) {
        try {
            measure(argv[i],architecture(argv[1]),static_cast<unsigned>(i-2));
        } catch (const std::exception& error) {
            std::fprintf(stderr,"input %d rejected: %s\n",i-2,error.what());
            ++errors;
        }
    }
    if (errors!=0U) return 1;
    return 0;
}
