#include <stx_priroda/blocks.hpp>
#include <stx_priroda/hierarchy.hpp>
#include <stx_priroda/stalls.hpp>
#include "../bench/stalls/scenes.hpp"

#include <algorithm>
#include <array>
#include <cstdio>
#include <limits>
#include <stdexcept>
#include <string_view>

// Independent of the scheduler: the clock below counts occupied slots tick
// by tick, and storage is recounted from the lifetimes of the new order.
namespace {
using namespace stx_priroda;
using stalls::Block;
using stalls::Blocks;
using stalls::Dates;
using stalls::Delay;
using stalls::Grain;
using stalls::Proposal;
using stalls::Window;
using stalls_study::Disorder;
using stalls_study::Scene;
using stalls_study::Shape;
using stalls_study::Stream;

void require(const bool ok,const char* message) {
    if (!ok) throw std::logic_error(message);
}

[[nodiscard]] Count begin(const Tape& tape,const Count i) {
    if (!i) return 0U;
    return tape.code.at(i-1U).inputs_end;
}

[[nodiscard]] bool memory(const Kind kind) { return kind==Kind::load || kind==Kind::store; }
[[nodiscard]] bool heavy(const Kind kind) { return kind==Kind::multiply || kind==Kind::divide; }

struct Slot { Tick at{}; Count issued{}; Count memory{}; Count heavy{}; };

// The first tick at or after when with a free slot, trying one at a time.
[[nodiscard]] Tick launch(Slot& slot,const Kind kind,Tick when,const Budget limits) {
    when=std::max(when,slot.at);
    while (true) {
        if (when>slot.at) slot=Slot{when,0U,0U,0U};
        const bool full=slot.issued==limits.issue || (memory(kind) && slot.memory==limits.memory) ||
                        (heavy(kind) && slot.heavy!=0U);
        if (!full) break;
        ++when;
    }
    ++slot.issued;
    slot.memory+=static_cast<Count>(memory(kind));
    slot.heavy+=static_cast<Count>(heavy(kind));
    return when;
}

struct Measured { Tick finish{}; Pressure peak{}; std::vector<Tick> done{}; };

// Every rule at once: a permutation, producers first, stores in order with
// every access, fences unmoved. Then the clock and the live values.
[[nodiscard]] Measured replay(const Tape& tape,const Architecture architecture,
                              const std::vector<Site>& order,const std::vector<Tick>& charges) {
    const Budget limits=budget(architecture);
    const Count args=static_cast<Count>(tape.parameters.size());
    const Count n=static_cast<Count>(tape.code.size());
    require(order.size()==n,"extent");
    std::vector<Count> place(n,constant.id);
    for (Count k=0U;k<n;++k) {
        require(order[k].index<n && place[order[k].index]==constant.id,"permutation");
        place[order[k].index]=k;
    }
    Count wall=0U;
    Count newest=0U;
    Count store=0U;
    Count access=0U;
    for (Count i=0U;i<n;++i) {
        const Kind kind=tape.code[i].kind;
        const Count at=place[i]+1U;
        if (stalls::fence(kind)) {
            require(at==i+1U && newest<at,"moved fence");
            wall=at;
        }
        require(at>=wall,"crossed fence");
        newest=std::max(newest,at);
        if (!memory(kind)) continue;
        require(at>store,"access passed a store");
        if (kind==Kind::store) {
            require(at>access,"store passed an access");
            store=at;
        }
        access=std::max(access,at);
    }
    std::vector<Tick> done(n,0U);
    std::vector<Count> last(args+n,constant.id);
    Slot slot{};
    Tick drained=0U;
    Tick stored=0U;
    Tick accessed=0U;
    Tick finish=0U;
    for (Count k=0U;k<n;++k) {
        const Count i=order[k].index;
        const Operation& op=tape.code[i];
        Tick when=drained;
        for (Count j=begin(tape,i);j<op.inputs_end;++j) {
            const Count v=tape.operands[j].id;
            if (v==constant.id) continue;
            last.at(v)=k;
            if (v<args) continue;
            require(place[v-args]<k,"producer after reader");
            when=std::max(when,done[v-args]);
        }
        const bool drain=stalls::fence(op.kind) && op.kind!=Kind::branch && op.kind!=Kind::marker;
        if (drain) {
            finish=std::max(finish,when)+charges[i];
            done[i]=finish;
            drained=finish;
            slot=Slot{finish,0U,0U,0U};
            continue;
        }
        if (memory(op.kind)) when=std::max(when,op.kind==Kind::store?std::max(stored,accessed):stored);
        const Tick start=op.kind==Kind::marker?std::max(when,slot.at):launch(slot,op.kind,when,limits);
        if (op.kind==Kind::marker && start>slot.at) slot=Slot{start,0U,0U,0U};
        done[i]=start+charges[i];
        finish=std::max(finish,done[i]);
        if (op.kind==Kind::branch) drained=done[i];
        if (op.kind==Kind::store) stored=std::max(done[i],start+1U);
        if (memory(op.kind)) accessed=std::max(accessed,done[i]);
    }
    for (const Value v : tape.exports) last.at(v.id)=n;
    std::vector<Pressure> made(n+2U);
    std::vector<Pressure> gone(n+2U);
    for (Count v=0U;v<args+n;++v) {
        const Bank bank=v<args?tape.parameters[v]:tape.code[v-args].bank;
        if (last[v]==constant.id || bank==Bank::none) continue;
        const Count born=v<args?0U:place[v-args]+1U;
        Pressure& up=made[born];
        Pressure& down=gone[last[v]+1U];
        up.integer+=static_cast<Count>(bank==Bank::integer);
        up.vector+=static_cast<Count>(bank==Bank::vector);
        down.integer+=static_cast<Count>(bank==Bank::integer);
        down.vector+=static_cast<Count>(bank==Bank::vector);
    }
    Measured result{finish,{},done};
    Pressure live{};
    for (Count g=0U;g<=n;++g) {
        live.integer=live.integer+made[g].integer-gone[g].integer;
        live.vector=live.vector+made[g].vector-gone[g].vector;
        result.peak.integer=std::max(result.peak.integer,live.integer);
        result.peak.vector=std::max(result.peak.vector,live.vector);
    }
    return result;
}

[[nodiscard]] std::vector<Site> identity(const Count n) {
    std::vector<Site> order(n);
    for (Count i=0U;i<n;++i) order[i]=Site{i};
    return order;
}

[[nodiscard]] std::vector<Tick> charges(const Tape& tape,const std::vector<Bound>& services,const Tick unknown) {
    std::vector<Tick> result{};
    for (Count i=0U;i<tape.code.size();++i) {
        Tick charge=tape.code[i].charge;
        if (!services.empty() && unknown) charge=services[i].bounded()?*services[i].upper():charge+unknown;
        result.push_back(charge);
    }
    return result;
}

void same(const Measured& found,const Tick finish,const Pressure peak,const char* message) {
    require(found.finish==finish && found.peak.integer==peak.integer && found.peak.vector==peak.vector,message);
}

// Rule seven. Beyond a branch or marker other paths may leave, so neither it
// nor any value read further on may arrive later than it did.
void exits(const Tape& tape,const std::vector<Tick>& before,const std::vector<Tick>& after) {
    const Count args=static_cast<Count>(tape.parameters.size());
    Count last=0U;
    for (Count i=0U;i<tape.code.size();++i) {
        const Kind kind=tape.code[i].kind;
        for (Count k=begin(tape,i);k<tape.code[i].inputs_end;++k) {
            const Count v=tape.operands[k].id;
            if (v==constant.id || v<args || v-args>=last) continue;
            require(after[v-args]<=before[v-args],"value later beyond a branch");
        }
        if (kind!=Kind::branch && kind!=Kind::marker) continue;
        require(after[i]<=before[i],"branch later");
        last=i+1U;
    }
}

[[nodiscard]] Pressure beyond(const Pressure peak,const Budget limits) {
    const Pressure result{std::max(peak.integer,limits.integer_values)-limits.integer_values,
                          std::max(peak.vector,limits.vector_values)-limits.vector_values,0U};
    return result;
}

// One if a new order was adopted.
Count verify(const Tape& tape,const Architecture architecture,const std::vector<Bound>& services,const Grain grain) {
    const Proposal result=stalls::propose(tape,architecture,grain,services);
    const Proposal again=stalls::propose(tape,architecture,grain,services);
    const Count n=static_cast<Count>(tape.code.size());
    require(!result.audit.overruns,"storage ledger broke its promise");
    require(result.audit.passes<=result.audit.windows*stalls::maximum_passes,"unbounded search");
    require(result.order.size()==again.order.size(),"not deterministic");
    for (Count i=0U;i<result.order.size();++i)
        require(result.order[i].index==again.order[i].index,"not deterministic");
    const std::vector<Tick> quick=charges(tape,services,0U);
    const std::vector<Tick> slow=charges(tape,services,stalls::probe(tape,architecture,services));
    const Measured was=replay(tape,architecture,identity(n),quick);
    same(was,result.before.time.lower(),result.before.peak,"incoming price");
    require(replay(tape,architecture,identity(n),slow).finish==result.before.stretch,"incoming stretch");
    if (result.order.empty()) {
        require(result.after.time.lower()==was.finish,"unchanged price");
        return 0U;
    }
    const Measured now=replay(tape,architecture,result.order,quick);
    same(now,result.after.time.lower(),result.after.peak,"new price");
    const Measured late=replay(tape,architecture,result.order,slow);
    const Tick stretch=late.finish;
    require(stretch==result.after.stretch,"new stretch");
    const Budget limits=budget(architecture);
    const Pressure old=beyond(was.peak,limits);
    const Pressure over=beyond(now.peak,limits);
    if (!over.integer && !over.vector && (old.integer || old.vector)) return 1U;
    require(over.integer<=old.integer && over.vector<=old.vector,"excess rose");
    require(now.finish<=was.finish,"finish rose");
    require(stretch<=result.before.stretch,"stretch rose");
    exits(tape,was.done,now.done);
    exits(tape,replay(tape,architecture,identity(n),slow).done,late.done);
    const bool fewer=now.peak.integer<=was.peak.integer && now.peak.vector<=was.peak.vector &&
                     (now.peak.integer<was.peak.integer || now.peak.vector<was.peak.vector);
    const bool fell=now.finish<was.finish || stretch<result.before.stretch ||
                    over.integer<old.integer || over.vector<old.vector || fewer;
    require(fell,"changed for nothing");
    return 1U;
}

[[nodiscard]] std::vector<Bound> uncertain(const Tape& tape,Stream& stream,const Count endless,const Count wide) {
    std::vector<Bound> services{};
    for (const Operation& op : tape.code) {
        Bound service=Bound::exact(op.charge);
        if (op.kind==Kind::load && stream.chance(endless)) service=Bound::at_least(op.charge);
        else if (op.kind==Kind::load && stream.chance(wide)) service=Bound::within(op.charge,1U+stream.choose(30U));
        services.push_back(service);
    }
    return services;
}

[[nodiscard]] bool accepts(const Tape& tape,const std::vector<Site>& order) {
    try {
        static_cast<void>(replay(tape,Architecture::arm64,order,charges(tape,{},0U)));
    } catch (const std::logic_error&) {
        return false;
    }
    return true;
}

// The replay itself must refuse what it is there to refuse.
void refusals() {
    Tape tape{};
    const Value none=constant;
    const std::span<const Value> nothing(&none,1U);
    const Value a=tape.append(Kind::load,Bank::integer,8U,nothing);
    const Value b=tape.append(Kind::load,Bank::integer,8U,nothing);
    static_cast<void>(tape.append(Kind::store,Bank::none,1U,std::span<const Value>(&a,1U)));
    static_cast<void>(tape.append(Kind::marker,Bank::none,0U,{}));
    const Value c=tape.append(Kind::compute,Bank::integer,1U,std::span<const Value>(&b,1U));
    const Value d=tape.append(Kind::compute,Bank::integer,1U,std::span<const Value>(&c,1U));
    tape.exports={d};
    require(accepts(tape,{Site{0U},Site{1U},Site{2U},Site{3U},Site{4U},Site{5U}}),"identity");
    require(accepts(tape,{Site{1U},Site{0U},Site{2U},Site{3U},Site{4U},Site{5U}}),"free loads");
    require(!accepts(tape,{Site{0U},Site{2U},Site{1U},Site{3U},Site{4U},Site{5U}}),"store before a load");
    require(!accepts(tape,{Site{0U},Site{1U},Site{2U},Site{4U},Site{3U},Site{5U}}),"crossed fence accepted");
    require(!accepts(tape,{Site{0U},Site{1U},Site{2U},Site{3U},Site{5U},Site{4U}}),"reader first accepted");
    require(!accepts(tape,{Site{0U},Site{0U},Site{2U},Site{3U},Site{4U},Site{5U}}),"repeat accepted");
}

void laws() {
    const Bound a=Bound::within(5U,7U);
    const Bound b=Bound::exact(9U);
    const Bound c=Bound::at_least(4U);
    require(across_drain(a,b).lower()==14U && *across_drain(a,b).upper()==21U,"drain adds");
    require(overlapping(a,b,11U).lower()==11U && *overlapping(a,b,11U).upper()==21U,"dependent path");
    require(overlapping(a,b,0U).lower()==9U,"overlap covers each piece");
    require(wait_for_both(a,b).lower()==9U && *wait_for_both(a,b).upper()==12U,"both inputs");
    require(either_path(a,b).lower()==5U && *either_path(a,b).upper()==12U,"either path");
    require(across_drain(a,c).lower()==9U && !across_drain(a,c).bounded(),"unknown after a drain");
    require(overlapping(a,c,6U).lower()==6U && !overlapping(a,c,6U).bounded(),"unknown overlap");
    require(wait_for_both(a,c).lower()==5U && !wait_for_both(c,a).bounded(),"unknown input");
    require(either_path(a,c).lower()==4U && !either_path(c,a).bounded(),"unknown path");
    const Bound some=repeat(a,Visits::between(2U,3U));
    require(some.lower()==10U && *some.upper()==36U,"visits");
    require(repeat(c,Visits::between(0U,0U)).bounded(),"never visited");
    require(!repeat(c,Visits::between(0U,2U)).bounded(),"unknown visits");
    Count caught=0U;
    const Bound huge=Bound::exact(std::numeric_limits<Tick>::max());
    try { static_cast<void>(across_drain(huge,b)); } catch (const std::overflow_error&) { ++caught; }
    try { static_cast<void>(repeat(huge,Visits::exactly(2U))); } catch (const std::overflow_error&) { ++caught; }
    try { static_cast<void>(Bound::within(huge.lower(),1U)); } catch (const std::overflow_error&) { ++caught; }
    try { static_cast<void>(Visits::between(2U,1U)); } catch (const std::invalid_argument&) { ++caught; }
    try { static_cast<void>(overlapping(a,b,15U)); } catch (const std::invalid_argument&) { ++caught; }
    require(caught==5U,"unchecked arithmetic");

    const Budget limits=budget(Architecture::arm64);
    const Claim base{a,{4U,2U,0U}};
    require(!improves(base,base,limits),"equal is unchanged");
    require(improves(base,Claim{Bound::within(4U,8U),base.peak},limits),"lower falls");
    require(improves(base,Claim{Bound::within(5U,6U),base.peak},limits),"upper falls");
    require(improves(base,Claim{a,{3U,2U,0U}},limits),"live values fall");
    require(!improves(base,Claim{Bound::within(4U,9U),base.peak},limits),"upper rose");
    require(!improves(base,Claim{Bound::exact(6U),base.peak},limits),"lower rose");
    require(improves(base,Claim{Bound::exact(5U),{8U,6U,0U}},limits),"registers inside the budget are free");
    require(!improves(base,Claim{Bound::exact(1U),{9U,2U,0U}},limits),"left the budget");
    require(!improves(base,Claim{a,{3U,3U,0U}},limits) && !improves(Claim{a,{3U,3U,0U}},base,limits),
            "one bank paid for the other");
    require(!improves(base,Claim{Bound::at_least(1U),base.peak},limits),"unknown is no improvement");
    const Claim open{Bound::at_least(5U),base.peak,50U};
    require(!improves(open,open,limits),"unknown equals itself");
    require(improves(open,Claim{Bound::at_least(4U),base.peak,50U},limits),"lower falls beside unknown");
    require(!improves(open,Claim{Bound::at_least(4U),base.peak,51U},limits),"longer under a long delay");
    require(!improves(open,Claim{Bound::at_least(5U),base.peak,40U},limits),"stretch alone is no improvement");
    const Claim over{Bound::exact(9U),{12U,2U,0U},9U};
    require(improves(over,Claim{Bound::exact(5U),{12U,8U,0U}},limits),"same excess and faster");
    require(!improves(over,Claim{Bound::exact(5U),{13U,2U,0U}},limits),"excess rose");
    require(!improves(over,Claim{Bound::exact(5U),{8U,9U,0U}},limits),"excess moved to the other bank");
    require(!improves(over,Claim{Bound::exact(10U),{9U,2U,0U}},limits),"slower and still over");
    require(improves(over,Claim{Bound::exact(90U),{8U,8U,0U}},limits),"fits, whatever the time");
    require(!improves(Claim{Bound::exact(90U),{8U,8U,0U}},over,limits),"never back out of the budget");

    // On the line every value beyond the budget costs a save and a reload,
    // two ticks on the short clock and six on the long one, and then the
    // times decide. 28 integer registers: two over cost 4 and 12.
    const Budget line=budget(Architecture::arm64_line);
    require(on_line(line) && !on_line(limits),"line budget");
    const Claim crowded{Bound::exact(5U),{30U,2U,0U},5U};
    const Claim bill=charged(crowded,line);
    require(bill.time.lower()==9U && *bill.time.upper()==17U && bill.stretch==17U,"eviction charge");
    require(charged(base,line).time.lower()==base.time.lower(),"nothing charged inside the budget");
    require(improves(base,Claim{Bound::exact(5U),{28U,32U,0U}},line),"line: registers inside the budget are free");
    require(!improves(crowded,Claim{Bound::exact(90U),{28U,2U,0U}},line),"line: fitting is no excuse to be late");
    require(improves(crowded,Claim{Bound::exact(8U),{28U,2U,0U}},line),"line: fits and is sooner with the charge");
    require(!improves(crowded,Claim{Bound::exact(5U),{31U,2U,0U}},line),"line: another eviction");
    require(worsens(crowded,Claim{Bound::exact(1U),{31U,2U,0U}},line),"line: the long clock pays for the eviction");
    require(improves(Claim{Bound::exact(10U),{29U,2U,0U},10U},Claim{Bound::exact(2U),{30U,2U,0U},2U},line),
            "line: an eviction that the time pays for");
    require(!improves(crowded,crowded,line),"line: equal is unchanged");
    const Claim open_line{Bound::at_least(5U),{30U,2U,0U},50U};
    require(!improves(open_line,Claim{Bound::at_least(4U),{31U,2U,0U},50U},line),"line: an eviction under a long delay");
}

// Run one block by itself on the slot counter, with inputs that arrive at
// arbitrary dates, and compare every output with the summary's largest sum.
void summary(const Tape& tape,const Architecture architecture,const Blocks& blocks,const Count b,
             const Window& window,Stream& stream) {
    const Budget limits=budget(architecture);
    const Block& block=blocks[b];
    const std::span<const stalls::Read> inputs=blocks.inputs(b);
    const std::span<const stalls::Read> outputs=blocks.outputs(b);
    std::vector<Tick> ready(window.values(),0U);
    std::vector<Tick> arrival{};
    const Tick first=stream.choose(9U);
    for (const stalls::Read& read : inputs) {
        const Tick when=first+stream.choose(25U);
        arrival.push_back(when);
        ready[read.value]=when;
    }
    // Launch dates never precede the block's own first launch.
    Slot slot{first,0U,0U,0U};
    Tick finish=0U;
    Tick last=0U;
    for (Count k=block.sites.first;k<block.sites.end;++k) {
        const Count site=blocks.sequence()[k];
        Tick when=first;
        for (const stalls::Read& read : window.reads(site)) when=std::max(when,ready[read.value]);
        last=launch(slot,tape.code[site].kind,when,limits);
        ready[site]=last+tape.code[site].charge;
        finish=std::max(finish,ready[site]);
    }
    const Count columns=2U+static_cast<Count>(outputs.size());
    for (Count column=0U;column<columns;++column) {
        const Delay own=blocks.delay(b,Blocks::launch,column);
        std::int64_t date=static_cast<std::int64_t>(first)+own.minimum;
        for (Count k=0U;k<inputs.size();++k) {
            const Delay path=blocks.delay(b,Blocks::input(k),column);
            if (path.minimum!=stalls::unreached)
                date=std::max(date,static_cast<std::int64_t>(arrival[k])+path.minimum);
        }
        Tick expected=column==Blocks::last?last:finish;
        if (column>1U) expected=ready[outputs[column-2U].value];
        require(date==static_cast<std::int64_t>(expected),"block summary");
    }
}

// One block makes one value early and another late. Each keeps its own
// delay, and the wait for the late one ends the block.
void fork() {
    Tape tape{};
    const Value none=constant;
    const Value root=tape.append(Kind::compute,Bank::integer,1U,std::span<const Value>(&none,1U));
    const Value early=tape.append(Kind::compute,Bank::integer,1U,std::span<const Value>(&root,1U));
    const Value late=tape.append(Kind::divide,Bank::integer,12U,std::span<const Value>(&root,1U));
    const Value x=tape.append(Kind::compute,Bank::integer,1U,std::span<const Value>(&early,1U));
    const std::array<Value,2> both{x,late};
    const Value y=tape.append(Kind::compute,Bank::integer,1U,both);
    tape.exports={y};
    const Encoder model(tape,Architecture::arm64);
    const std::vector<Count> sequence{0U,1U,2U,3U,4U};
    std::vector<Dates> launches{};
    for (const Moment& moment : model.ticker()) launches.push_back(Dates{moment.start,moment.start});
    stalls::Extract extract(tape,model,Architecture::arm64,{});
    Window window{};
    window.describe(extract.graph(0U,5U));
    window.index();
    Blocks blocks{};
    blocks.cut(window,sequence,launches,1U);
    require(blocks.size()==2U && blocks[0U].sites.end==4U && blocks.outputs(0U).size()==2U,"fork shape");
    require(blocks.outputs(0U)[0U].value==2U && blocks.outputs(0U)[1U].value==3U,"fork outputs");
    require(blocks.delay(0U,Blocks::launch,Blocks::output(0U)).minimum==13,"late output");
    require(blocks.delay(0U,Blocks::launch,Blocks::output(1U)).minimum==3,"early output looks late");
    require(blocks[0U].time.lower()==13U && *blocks[0U].time.upper()==13U,"block time");
    require(blocks[0U].swell.integer==2U && blocks[0U].change.integer==2,"swell");
    // The same delay without a bound is a fence for its reader only.
    std::vector<Bound> services{};
    for (const Operation& op : tape.code) services.push_back(Bound::exact(op.charge));
    services[2U]=Bound::at_least(12U);
    stalls::Extract open(tape,model,Architecture::arm64,services);
    Window wide{};
    wide.describe(open.graph(0U,5U));
    wide.index();
    Blocks strands{};
    strands.cut(wide,sequence,launches,stalls::horizon);
    require(strands.size()==2U && strands[0U].sites.end==4U,"endless delay inside a block");
    require(strands[0U].time.lower()==13U && !strands[0U].time.bounded(),"endless block time");
}

void summaries() {
    refusals();
    laws();
    fork();
    Stream stream{71U};
    Count checked=0U;
    // Reused, so stale storage from a larger window would show.
    Window window{};
    Blocks blocks{};
    for (Count seed=0U;seed<60U;++seed) {
        const Architecture architecture=seed%2U?Architecture::arm64:Architecture::x86_64;
        const Scene scene=stalls_study::plant(Shape{architecture,200U+seed*5U,85U,0U,seed%3U==0U},seed);
        const std::vector<Site> order=stalls_study::disorder(scene,architecture,Disorder::drift,seed%7U*8U,seed);
        const Tape tape=stalls::rearranged(scene.planted,order);
        const Count n=static_cast<Count>(tape.code.size());
        const Encoder model(tape,architecture);
        stalls::Extract extract(tape,model,architecture,{});
        window.describe(extract.graph(0U,n));
        window.index();
        std::vector<Count> sequence(n);
        std::vector<Dates> launches(n);
        for (Count i=0U;i<n;++i) {
            sequence[i]=i;
            launches[i]=Dates{model.at(Site{i}).start,model.at(Site{i}).start};
        }
        for (Tick patience=0U;patience<8U;patience+=3U) {
            blocks.cut(window,sequence,launches,patience);
            for (Count b=0U;b<blocks.size();++b) {
                summary(tape,architecture,blocks,b,window,stream);
                ++checked;
            }
        }
    }
    std::printf("bound laws, output delays and %u block summaries match an isolated replay\n",checked);
}

// Fences in the middle, values across them, and dates that arrive late.
[[nodiscard]] Tape fenced(const Tape& source,Stream& stream) {
    Tape tape{};
    tape.parameters=source.parameters;
    const Count args=static_cast<Count>(tape.parameters.size());
    std::vector<Value> name(args+source.code.size());
    for (Count i=0U;i<args;++i) name[i]=Value{i};
    std::vector<Value> inputs{};
    for (Count i=0U;i<source.code.size();++i) {
        const Operation& op=source.code[i];
        if (stream.choose(60U)==0U) {
            const Count pick=stream.choose(4U);
            if (pick==0U) static_cast<void>(tape.append(Kind::cut,Bank::none,0U,{}));
            else if (pick==1U) static_cast<void>(tape.append(Kind::marker,Bank::none,0U,{}));
            else if (pick==2U) static_cast<void>(tape.append(Kind::fixed_call,Bank::none,20U,{}));
            else {
                const Value read=name[args+i-std::min(i,1U)-static_cast<Count>(i==0U)];
                const bool usable=i && source.code[i-1U].bank!=Bank::none;
                static_cast<void>(tape.append(Kind::branch,Bank::none,1U,
                                              std::span<const Value>(&read,usable?1U:0U)));
            }
        }
        inputs.clear();
        for (Count k=begin(source,i);k<op.inputs_end;++k) {
            const Value v=source.operands[k];
            inputs.push_back(v.id==constant.id?v:name[v.id]);
        }
        name[args+i]=tape.append(op.kind,op.bank,op.charge,inputs);
    }
    for (const Value v : source.exports) tape.exports.push_back(name[v.id]);
    return tape;
}

// Any graph at all: values read by many, by none, or kept to the end, with
// loads and stores anywhere. Reach bounds how far back a read may look.
[[nodiscard]] Tape tangle(const Count n,const Count reach,Stream& stream) {
    Tape tape{};
    tape.parameters={Bank::integer,Bank::vector,Bank::integer};
    std::vector<Value> integers{Value{0U},Value{2U}};
    std::vector<Value> vectors{Value{1U}};
    std::vector<Value> inputs{};
    for (Count i=0U;i<n;++i) {
        const bool vector=stream.chance(35U);
        std::vector<Value>& pool=vector?vectors:integers;
        const Count width=stream.choose(4U);
        inputs.clear();
        for (Count k=0U;k<width;++k) {
            const Count back=1U+stream.choose(std::min(reach,static_cast<Count>(pool.size())));
            inputs.push_back(pool[pool.size()-back]);
        }
        const Count pick=stream.choose(100U);
        if (pick<8U && width) {
            static_cast<void>(tape.append(Kind::store,Bank::none,1U+stream.choose(3U),inputs));
            continue;
        }
        Kind kind=Kind::compute;
        Tick charge=1U;
        if (pick<35U) {
            kind=Kind::load;
            charge=4U+stream.choose(6U);
        } else if (pick<55U) {
            kind=Kind::multiply;
            charge=3U;
        } else if (pick<60U) {
            kind=Kind::divide;
            charge=12U;
        }
        const Value made=tape.append(kind,vector?Bank::vector:Bank::integer,charge,inputs);
        pool.push_back(made);
        if (stream.choose(80U)==0U) tape.exports.push_back(made);
    }
    tape.exports.push_back(integers.back());
    return tape;
}

void machine(const Architecture architecture) {
    Stream stream{architecture==Architecture::arm64?5U:6U};
    Count cases=0U;
    Count changed=0U;
    Count tangled=0U;
    for (Count seed=0U;seed<90U;++seed) {
        const Shape shape{architecture,40U+seed*9U,60U+seed%5U*10U,0U,seed%2U==0U};
        const Scene scene=stalls_study::plant(shape,1000U+seed);
        const Disorder kind=seed%3U==2U?Disorder::shuffle:Disorder::drift;
        const std::vector<Site> order=stalls_study::disorder(scene,architecture,kind,1U+seed%5U*30U,seed);
        const Tape tape=stalls::rearranged(scene.planted,order);
        const Tape split=fenced(tape,stream);
        changed+=verify(tape,architecture,{},Grain::site);
        changed+=verify(tape,architecture,{},Grain::repeated);
        changed+=verify(tape,architecture,{},Grain::block);
        changed+=verify(split,architecture,{},Grain::block);
        changed+=verify(tape,architecture,uncertain(tape,stream,25U,25U),Grain::block);
        changed+=verify(tape,architecture,uncertain(tape,stream,0U,60U),Grain::block);
        changed+=verify(split,architecture,uncertain(split,stream,30U,20U),Grain::block);
        const Tape web=tangle(20U+seed*4U,2U+seed%4U,stream);
        tangled+=verify(web,architecture,{},Grain::block);
        tangled+=verify(fenced(web,stream),architecture,{},Grain::block);
        tangled+=verify(web,architecture,uncertain(web,stream,20U,20U),Grain::block);
        cases+=10U;
    }
    std::printf("%u proposals replayed for permutation, producers, effects, fences, budget and price\n",cases);
    std::printf("new orders: %u of %u planted, %u of %u arbitrary\n",changed,cases/10U*7U,tangled,cases/10U*3U);
    require(changed && tangled,"nothing was reordered");
}
// A body with calls spread through a planted scene. Every call is bound to
// an earlier body, and an external one stays unknown.
[[nodiscard]] Tape caller(const Tape& source,const Count children,const bool external,Stream& stream,
                          std::vector<Binding>& links) {
    Tape tape{};
    tape.parameters=source.parameters;
    const Count args=static_cast<Count>(tape.parameters.size());
    std::vector<Value> name(args+source.code.size());
    for (Count i=0U;i<args;++i) name[i]=Value{i};
    std::vector<Value> inputs{};
    links.clear();
    for (Count i=0U;i<source.code.size();++i) {
        const Operation& op=source.code[i];
        if (children && i%70U==35U) {
            links.push_back(Binding{Site{static_cast<Count>(tape.code.size())},Function{stream.choose(children)}});
            const Value argument{0U};
            static_cast<void>(tape.append(Kind::ordered_call,Bank::integer,2U,std::span<const Value>(&argument,1U)));
        }
        if (external && i==50U) static_cast<void>(tape.append(Kind::external_call,Bank::none,5U,{}));
        inputs.clear();
        for (Count k=begin(source,i);k<op.inputs_end;++k) {
            const Value v=source.operands[k];
            inputs.push_back(v.id==constant.id?v:name[v.id]);
        }
        name[args+i]=tape.append(op.kind,op.bank,op.charge,inputs);
    }
    for (const Value v : source.exports) tape.exports.push_back(name[v.id]);
    return tape;
}

void levels() {
    Stream stream{99U};
    Count deeper=0U;
    Count bodies=0U;
    for (Count seed=0U;seed<24U;++seed) {
        const Architecture architecture=seed%2U?Architecture::arm64:Architecture::x86_64;
        Program program(architecture);
        std::vector<Binding> links{};
        for (Count f=0U;f<4U;++f) {
            const Scene scene=stalls_study::plant(Shape{architecture,150U,80U,0U,true},seed*10U+f);
            const std::vector<Site> order=stalls_study::disorder(scene,architecture,Disorder::drift,40U,seed+f);
            const Tape flat=stalls::rearranged(scene.planted,order);
            const Tape body=caller(flat,f,seed%4U==3U && f==1U,stream,links);
            static_cast<void>(program.add(stx_priroda::Contract{f+1U,Bank::integer},body,links));
        }
        const hierarchy::Solution plain=hierarchy::solve(program);
        const hierarchy::Solution deep=hierarchy::solve(program,{},hierarchy::Storage::resident,
                                                        hierarchy::Depth::strands);
        for (Count f=0U;f<4U;++f) {
            const hierarchy::Record& record=deep.records[f];
            const Function id{f};
            require(!plain.records[f].stalls.proposed,"stall level ran unasked");
            const Budget limits=budget(architecture);
            require(record.strands.elapsed<=record.regions.elapsed ||
                    (!fits(record.regions.peak,limits) && fits(record.strands.peak,limits)),"stall level rose");
            // The price of a body is its own work and each child once per call.
            Bound cost=Bound::exact(record.selected.elapsed-record.child_after);
            if (seed%4U==3U && f==1U) cost=Bound::at_least(cost.lower());
            for (const Binding link : program.bindings(id)) cost=across_drain(cost,deep.records[link.callee.index].cost);
            require(cost.lower()==record.selected.elapsed && record.cost.lower()==cost.lower(),"lower cost");
            require(record.cost.bounded()==cost.bounded(),"upper cost");
            const hierarchy::Expansion full=hierarchy::expand(deep.program,id,4000000U);
            require(full.finish==record.selected.elapsed && full.waits==record.waits_after,"expanded price");
            require(full.peak.integer==record.selected.peak.integer &&
                    full.peak.vector==record.selected.peak.vector,"expanded peak");
            deeper+=static_cast<Count>(record.selected.elapsed<plain.records[f].selected.elapsed);
            ++bodies;
        }
    }
    std::printf("%u of %u bodies in call trees finished earlier than with islands, all expansions agree\n",deeper,bodies);
}
} // namespace

int main(const int argc,char** argv) {
    try {
        const std::string_view part=argc==2?argv[1]:"";
        if (part=="summaries") summaries();
        else if (part=="levels") levels();
        else if (part=="arm64") machine(Architecture::arm64);
        else if (part=="x86_64") machine(Architecture::x86_64);
        else {
            std::fputs("usage: stalls-check summaries|levels|arm64|x86_64\n",stderr);
            return 2;
        }
        return 0;
    } catch (const std::exception& error) {
        std::fprintf(stderr,"%s\n",error.what());
        return 1;
    }
}
