// Prices Clang, or any module with block counts, with one kind of fence
// released at a time. The incoming order and the best order are always priced
// under the same release. The change between accounting rules and the saving
// from ordering are separate numbers and are never added here.
#include "fence_unit.hpp"
#include <stx_priroda/hierarchy.hpp>
#include <llvm/ADT/PostOrderIterator.h>
#include <llvm/Analysis/GlobalsModRef.h>
#include <llvm/Analysis/ValueTracking.h>
#include <llvm/Demangle/Demangle.h>
#include <llvm/IR/CFG.h>
#include <llvm/IR/DebugInfoMetadata.h>
#include <llvm/IR/IntrinsicInst.h>
#include <llvm/IR/Module.h>
#include <llvm/IR/Verifier.h>
#include <llvm/IRReader/IRReader.h>
#include <llvm/Passes/PassBuilder.h>
#include <llvm/Support/JSON.h>
#include <llvm/Support/SourceMgr.h>
#include <llvm/Support/raw_ostream.h>
#include <algorithm>
#include <array>
#include <deque>
#include <exception>
#include <fstream>
#include <limits>
#include <queue>
#include <set>
#include <sstream>
#include <stdexcept>
#include <string_view>

namespace {
using namespace stx_fences;
using llvm::BasicBlock;
using llvm::Function;
using llvm::Instruction;
using stx_priroda::Architecture;

constexpr std::size_t trace_blocks=32U;
constexpr std::size_t trace_items=4096U;
constexpr std::size_t single_limit=1024U;

// Sums stay exact in the merged report, so nothing is averaged here.
constexpr std::array<Release,19> releases{{
    Release{.name="today"},
    Release{.name="alias_proved",.memory=Memory::proved},
    Release{.name="alias_all_may",.memory=Memory::same_only,.ceiling=true},
    Release{.name="calls_known",.known_calls=true},
    Release{.name="calls_unknown",.unknown_calls=true},
    Release{.name="markers",.notes=true},
    Release{.name="calls",.known_calls=true,.unknown_calls=true,.notes=true},
    Release{.name="branches",.branches=true},
    Release{.name="branches_every_exit",.branches=true,.every_exit=true},
    Release{.name="registers",.unlimited=true,.ceiling=true},
    Release{.name="alias_calls",.memory=Memory::proved,.known_calls=true,.unknown_calls=true,.notes=true},
    Release{.name="alias_calls_branches",.memory=Memory::proved,.known_calls=true,.unknown_calls=true,
            .notes=true,.branches=true},
    Release{.name="everything",.memory=Memory::same_only,.known_calls=true,.unknown_calls=true,.notes=true,
            .branches=true,.unlimited=true,.ceiling=true},
    // What stands between the last two.
    Release{.name="branches_without_copies",.branches=true,.without_copies=true},
    Release{.name="branches_valid_loads",.branches=true,.valid_loads=true,.ceiling=true},
    Release{.name="abc_registers",.memory=Memory::proved,.known_calls=true,.unknown_calls=true,.notes=true,
            .branches=true,.unlimited=true,.ceiling=true},
    Release{.name="abc_all_may",.memory=Memory::same_only,.known_calls=true,.unknown_calls=true,.notes=true,
            .branches=true,.ceiling=true},
    Release{.name="everything_valid_loads",.memory=Memory::same_only,.known_calls=true,.unknown_calls=true,
            .notes=true,.branches=true,.unlimited=true,.valid_loads=true,.ceiling=true},
    // Not a fence. It separates the published rule for live values from ours.
    Release{.name="today_peak_frozen",.frozen_peak=true}
}};

using Histogram=std::map<std::uint64_t,Tick>;
using Ends=std::map<std::string,Tick>;

struct Total {
    Tick today{};      // Incoming order, today's accounting.
    Tick incoming{};   // Incoming order, this release's accounting.
    Tick carried{};    // Today's best order, this release's accounting.
    Tick best{};       // Best order, this release's accounting.
    Tick floor{};      // No order can cost less under this release.
    Tick certified{};  // Best-order ticks where best equals floor.
    Tick changed{};    // Executions whose order changed.
    Tick visits{};
    Tick limited{};    // Executions with too many memory pairs to ask about.
    Histogram windows{};
    Ends ends{};
    std::map<std::string,std::pair<Tick,Tick>> bounds{};
};

struct Place {
    std::string file{};
    unsigned line{};
    unsigned column{};
    // The instruction has no line. This is its nearest neighbour's.
    bool near{};
};

struct Row {
    Tick visits{};
    Tick saving{};     // Ordering saving beyond today's fences.
    Tick loosened{};   // Change in the incoming order's price.
    Tick strongest{};
    std::string function{};
    std::string detail{};
};

struct Study {
    Architecture architecture{Architecture::arm64};
    std::array<Total,releases.size()> totals{};
    Tick published_before{};
    Tick published_after{};
    Tick shared_after{};
    std::map<std::string,Row> fences{};
    llvm::json::Array blocks{};
    llvm::json::Array traces{};
    Tick skipped_single{};
    Tick duplicated{};
    Tick traced{};
    bool detail{};
};

[[nodiscard]] Tick times(const Tick a,const Tick b) {
    if (a!=0U && b>std::numeric_limits<Tick>::max()/a) throw std::overflow_error("weighted ticks");
    return a*b;
}

void accumulate(Tick& total,const Tick value) {
    if (value>std::numeric_limits<Tick>::max()-total) throw std::overflow_error("weighted ticks");
    total+=value;
}

[[nodiscard]] std::int64_t signed_ticks(const Tick value) {
    if (value>static_cast<Tick>(std::numeric_limits<std::int64_t>::max())) throw std::overflow_error("output ticks");
    return static_cast<std::int64_t>(value);
}

[[nodiscard]] Place place_of(const Instruction& inst) {
    Place result{};
    llvm::DebugLoc loc=inst.getDebugLoc();
    const Instruction* before=&inst;
    while ((!loc || loc.getLine()==0U) && (*before).getPrevNode()!=nullptr) {
        before=(*before).getPrevNode();
        loc=(*before).getDebugLoc();
        result.near=true;
    }
    if (!loc) return result;
    result.file=(*loc.get()).getFilename().str();
    result.line=loc.getLine();
    result.column=loc.getCol();
    return result;
}

[[nodiscard]] std::string call_kind(const Item& item) {
    const llvm::CallBase* call=llvm::dyn_cast<llvm::CallBase>(item.source);
    if (call==nullptr) return "ordered_access";
    if (item.kind==Kind::ordered) return "fixed_call";
    if (item.known) return "known_call";
    if ((*call).getCalledFunction()==nullptr) return "indirect_call";
    if ((*(*call).getCalledFunction()).isIntrinsic()) return "memory_intrinsic";
    return "unknown_call";
}

[[nodiscard]] std::string end_kind(const Item& item) {
    if (item.kind==Kind::note) return item.assume ? "assumption" : "marker";
    if (item.kind!=Kind::terminator) return call_kind(item);
    if (llvm::isa<llvm::ReturnInst>(item.source)) return "return";
    if (llvm::isa<llvm::UnreachableInst>(item.source)) return "unreachable";
    return (*item.source).getNumSuccessors()==1U ? "join" : "branch";
}

// The work between two fences, per execution. An exit sees only the blocks
// it ran. Interior branches of a released trace end nothing.
void windows(const Unit& unit,const Graph& graph,const Tick scale,Total& total) {
    for (std::size_t exit=0U;exit<graph.leave.size();++exit) {
        const Tick weight=times(graph.leave[exit],scale);
        if (weight==0U) continue;
        std::uint64_t size=0U;
        for (std::size_t k=0U;k<graph.nodes.size();++k) {
            const Node& node=graph.nodes[k];
            if (node.home>exit) break;
            if (node.absent) continue;
            const bool last=node.gate && node.home==exit;
            if (node.fixed || node.drain || last) {
                if (size!=0U) accumulate(total.windows[size],weight);
                accumulate(total.ends[end_kind(unit.items[k])],weight);
                size=0U;
            } else if (!node.gate) {
                ++size;
            }
        }
        if (size!=0U) accumulate(total.windows[size],weight);
    }
}

// Rule 3. The lower cost is always known. One unknown hides the upper cost.
[[nodiscard]] std::string bound_state(const Unit& unit,const Release& release) {
    bool loads=false;
    bool ordered=false;
    for (std::size_t k=0U;k<unit.items.size();++k) {
        const Item& item=unit.items[k];
        loads=loads || item.kind==Kind::load;
        ordered=ordered || item.kind==Kind::ordered;
        if (item.kind!=Kind::call) continue;
        const bool open=released(item,static_cast<Index>(k),release);
        if (!(open && item.known && item.callee.longest!=0U)) return "unknown_from_call";
    }
    if (ordered) return "unknown_from_ordered_effect";
    if (loads) return "known_if_loads_take_modeled_time";
    return "known";
}

struct Priced {
    Tick today{};
    Tick incoming{};
    Tick carried{};
    Plan plan{};
    Tick floor{};
};

struct Block {
    Unit unit{};
    Tick visits{};
    std::vector<Priced> by_release{};
};

// The engine's own hierarchy, exactly as the published study called it. Its
// answer checks this tool's clock and starts the search under every release.
[[nodiscard]] std::vector<Index> published(const Unit& unit,Study& study,const Tick visits,const Tick expected) {
    stx_priroda::Program program(study.architecture);
    const stx_priroda::Contract contract{1U,Bank::none,stx_priroda::Effects::ordered};
    static_cast<void>(program.add(contract,tape(unit),{}));
    const stx_priroda::hierarchy::Solution solution=stx_priroda::hierarchy::solve(program);
    const stx_priroda::hierarchy::Record& record=solution.records.front();
    if (record.original.elapsed!=expected) throw std::logic_error("clock disagrees with the encoder");
    accumulate(study.published_before,times(visits,record.original.elapsed));
    accumulate(study.published_after,times(visits,record.selected.elapsed));
    std::vector<Index> order{};
    // The tape may end with one marker that is not an item.
    for (const stx_priroda::Site site : record.order) {
        if (site.index<unit.items.size()) order.push_back(site.index);
    }
    if (order.empty()) {
        for (std::size_t k=0U;k<unit.items.size();++k) order.push_back(static_cast<Index>(k));
    }
    return order;
}

[[nodiscard]] Rule rule_of(const Release& release,const Study& study) {
    const Rule rule{study.architecture,release.unlimited,release.every_exit,release.frozen_peak};
    return rule;
}

[[nodiscard]] Priced evaluate(const Unit& unit,const Release& release,const Study& study,
                              const std::vector<Index>& today,const std::span<const std::vector<Index>> starts) {
    const Graph graph=build(unit,release,study.architecture);
    const Rule rule=rule_of(release,study);
    Priced result{};
    result.incoming=price(graph,incoming(graph),rule).weighted;
    result.carried=result.incoming;
    if (legal(graph,today)) result.carried=price(graph,today,rule).weighted;
    result.plan=improve(graph,rule,starts);
    result.floor=floor(graph,rule);
    if (result.plan.cost.weighted<result.floor) throw std::logic_error("price beats its lower bound");
    return result;
}

void record(Total& total,const Priced& priced,const Tick scale,const Tick visits) {
    accumulate(total.today,times(priced.today,scale));
    accumulate(total.incoming,times(priced.incoming,scale));
    accumulate(total.carried,times(priced.carried,scale));
    accumulate(total.best,times(priced.plan.cost.weighted,scale));
    accumulate(total.floor,times(priced.floor,scale));
    if (priced.plan.cost.weighted==priced.floor) accumulate(total.certified,times(priced.floor,scale));
    bool changed=false;
    for (std::size_t k=0U;k<priced.plan.order.size();++k) changed=changed || priced.plan.order[k]!=k;
    if (changed) accumulate(total.changed,visits);
}

[[nodiscard]] Block study_block(const BasicBlock& source,const Tick visits,const Callees& callees,
                                const Analyses& analyses,Study& study) {
    Block block{};
    block.visits=visits;
    block.unit=lower({&source},{1U},callees);
    relate(block.unit,analyses);
    const Graph graph=build(block.unit,releases[0U],study.architecture);
    const Rule rule=rule_of(releases[0U],study);
    const Tick now=price(graph,incoming(graph),rule).weighted;
    std::vector<std::vector<Index>> starts{};
    starts.push_back(published(block.unit,study,visits,now));
    for (const Release& release : releases) {
        Priced priced{};
        const bool repeated=&release!=&releases.front() && !release.known_calls && !release.unknown_calls &&
                            !release.notes && !release.unlimited && !release.frozen_peak && release.memory==Memory::today;
        if (repeated) {
            priced=block.by_release.front();
        } else {
            const std::vector<Index> today=block.by_release.empty() ? starts.front()
                                                                    : block.by_release.front().plan.order;
            const std::span<const std::vector<Index>> all(starts);
            // The frozen rule must not start from an order it would refuse.
            const std::size_t usable=release.frozen_peak ? 1U : all.size();
            priced=evaluate(block.unit,release,study,today,all.first(usable));
        }
        priced.today=now;
        if (block.by_release.empty()) {
            // The encoder prices the chosen order too, not only the old one.
            const stx_priroda::Tape again=reordered(tape(block.unit),priced.plan.order);
            const stx_priroda::Encoder encoded(again,study.architecture);
            if (encoded.summary().finish!=priced.plan.cost.weighted)
                throw std::logic_error("clock disagrees with the encoder on the new order");
            starts.push_back(priced.plan.order);
            priced.carried=priced.plan.cost.weighted;
        }
        block.by_release.push_back(std::move(priced));
    }
    return block;
}

// Flow into a block along one edge that every consistent profile must have.
[[nodiscard]] Tick certain_flow(const BasicBlock& from,const BasicBlock& to,
                                const std::unordered_map<const BasicBlock*,Tick>& visits) {
    const std::unordered_map<const BasicBlock*,Tick>::const_iterator source=visits.find(&from);
    const std::unordered_map<const BasicBlock*,Tick>::const_iterator target=visits.find(&to);
    if (source==visits.end() || target==visits.end()) return 0U;
    std::vector<const BasicBlock*> seen{&from};
    Tick others=0U;
    for (const BasicBlock* before : llvm::predecessors(&to)) {
        if (std::find(seen.begin(),seen.end(),before)!=seen.end()) continue;
        seen.push_back(before);
        const std::unordered_map<const BasicBlock*,Tick>::const_iterator other=visits.find(before);
        if (other!=visits.end()) accumulate(others,(*other).second);
    }
    const Tick arriving=(*target).second-std::min((*target).second,others);
    seen.assign(1U,&to);
    others=0U;
    for (const BasicBlock* after : llvm::successors(&from)) {
        if (std::find(seen.begin(),seen.end(),after)!=seen.end()) continue;
        seen.push_back(after);
        const std::unordered_map<const BasicBlock*,Tick>::const_iterator other=visits.find(after);
        if (other!=visits.end()) accumulate(others,(*other).second);
    }
    const Tick leaving=(*source).second-std::min((*source).second,others);
    const Tick flow=std::min({std::max(arriving,leaving),(*source).second,(*target).second});
    return flow;
}

[[nodiscard]] bool plain_branch(const Instruction& inst) {
#if LLVM_VERSION_MAJOR >= 23
    const bool result=llvm::isa<llvm::UncondBrInst,llvm::CondBrInst,llvm::SwitchInst>(inst);
#else
    const bool result=llvm::isa<llvm::BranchInst,llvm::SwitchInst>(inst);
#endif
    return result;
}

struct Trace {
    std::vector<Index> blocks{};
    // Visits certain to have followed the trace from its start.
    std::vector<Tick> flow{};
    // Visits certain to have gone from each block to the next.
    std::vector<Tick> along{};
};

struct Shape {
    std::vector<const BasicBlock*> blocks{};
    std::vector<Tick> counts{};
    std::unordered_map<const BasicBlock*,Index> index{};
    std::unordered_map<const BasicBlock*,Tick> visits{};
};

// Splits a chain's visits into traces. The first takes what is certain to run
// on from the chain's start. Visits that joined later start a trace where they
// joined. Every visit of every block lands in exactly one trace.
void divide(const Trace& chain,const Shape& shape,std::vector<Trace>& result) {
    std::vector<Tick> counts(chain.flow);
    std::vector<Tick> edges(chain.along);
    for (std::size_t first=0U;first<counts.size();++first) {
        while (counts[first]!=0U) {
            Trace trace{};
            Tick flow=counts[first];
            std::size_t items=0U;
            for (std::size_t k=first;k<counts.size() && flow!=0U;++k) {
                items+=(*shape.blocks[chain.blocks[k]]).size();
                if (k!=first) {
                    // These visits use up the edge even if the trace is full.
                    edges[k-1U]-=flow;
                    if (trace.blocks.size()>=trace_blocks || items>trace_items) break;
                    trace.along.push_back(chain.along[k-1U]);
                }
                trace.blocks.push_back(chain.blocks[k]);
                trace.flow.push_back(flow);
                const Tick before=counts[k];
                counts[k]-=flow;
                if (k+1U==counts.size()) break;
                // Of this block's visits, at least this many came along the
                // trace and also went on along it.
                const Tick through=flow+edges[k];
                flow=through-std::min(through,before);
            }
            result.push_back(std::move(trace));
        }
    }
}

// Two blocks join when each is the other's most visited neighbour along a
// forward edge. Ties go to the lower block number.
[[nodiscard]] std::vector<Trace> traces(const Function& function,const Shape& shape,const bool copies) {
    const std::size_t count=shape.blocks.size();
    std::vector<Index> depth(count,none);
    Index next_depth=0U;
    llvm::ReversePostOrderTraversal<const Function*> ordered(&function);
    for (const BasicBlock* block : ordered) {
        depth[shape.index.at(block)]=next_depth;
        ++next_depth;
    }
    std::vector<Index> next(count,none);
    std::vector<Index> previous(count,none);
    std::vector<Tick> best_in(count,0U);
    std::vector<Tick> out(count,0U);
    for (std::size_t k=0U;k<count;++k) {
        if (shape.counts[k]==0U || depth[k]==none || !plain_branch(*(*shape.blocks[k]).getTerminator())) continue;
        for (const BasicBlock* successor : llvm::successors(shape.blocks[k])) {
            const Index to=shape.index.at(successor);
            if (!copies && (*successor).getSinglePredecessor()==nullptr) continue;
            if ((*successor).isEHPad() || depth[to]==none || depth[to]<=depth[k]) continue;
            const Tick flow=certain_flow(*shape.blocks[k],*successor,shape.visits);
            if (flow==0U || flow<out[k] || (flow==out[k] && next[k]!=none && next[k]<=to)) continue;
            next[k]=to;
            out[k]=flow;
        }
        if (next[k]==none) continue;
        const Index to=next[k];
        if (out[k]>best_in[to]) {
            best_in[to]=out[k];
            previous[to]=static_cast<Index>(k);
        }
    }
    std::vector<Trace> result{};
    for (std::size_t k=0U;k<count;++k) {
        if (shape.counts[k]==0U) continue;
        if (previous[k]!=none && next[previous[k]]==k) continue;
        Trace chain{};
        Index at=static_cast<Index>(k);
        while (true) {
            chain.blocks.push_back(at);
            chain.flow.push_back(shape.counts[at]);
            const Index to=next[at];
            if (to==none || previous[to]!=at) break;
            chain.along.push_back(out[at]);
            at=to;
        }
        divide(chain,shape,result);
    }
    return result;
}

[[nodiscard]] std::vector<Tick> leaving(const std::vector<Tick>& flow) {
    std::vector<Tick> result(flow);
    for (std::size_t k=0U;k+1U<flow.size();++k) result[k]-=flow[k+1U];
    return result;
}

[[nodiscard]] std::vector<Index> joined(const Trace& trace,const std::vector<Block>& blocks,const std::size_t release) {
    std::vector<Index> order{};
    Index offset=0U;
    for (const Index at : trace.blocks) {
        const std::vector<Index>& part=blocks[at].by_release[release].plan.order;
        for (const Index item : part) order.push_back(offset+item);
        offset+=static_cast<Index>(part.size());
    }
    return order;
}

void study_trace(const Trace& trace,const Unit& unit,const std::vector<Block>& blocks,
                 const std::size_t which,Study& study) {
    const Release& release=releases[which];
    std::vector<std::vector<Index>> starts{};
    starts.push_back(joined(trace,blocks,which));
    const std::vector<Index> today=joined(trace,blocks,0U);
    starts.push_back(today);
    Priced priced=evaluate(unit,release,study,today,starts);
    for (std::size_t k=0U;k<trace.blocks.size();++k) {
        accumulate(priced.today,times(blocks[trace.blocks[k]].by_release.front().today,trace.flow[k]));
    }
    record(study.totals[which],priced,1U,trace.flow.front());
    const Graph graph=build(unit,release,study.architecture);
    windows(unit,graph,1U,study.totals[which]);
    if (!study.detail) return;
    llvm::json::Array numbers{};
    llvm::json::Array flows{};
    llvm::json::Array order{};
    for (const Index at : trace.blocks) numbers.push_back(at);
    for (const Tick flow : trace.flow) flows.push_back(signed_ticks(flow));
    for (const Index item : priced.plan.order) order.push_back(item);
    llvm::json::Array exits{};
    for (const Tick ticks : priced.plan.cost.exits) exits.push_back(signed_ticks(ticks));
    study.traces.push_back(llvm::json::Object{{"release",release.name},{"blocks",std::move(numbers)},
        {"flow",std::move(flows)},{"today",signed_ticks(priced.today)},{"incoming",signed_ticks(priced.incoming)},
        {"best",signed_ticks(priced.plan.cost.weighted)},{"floor",signed_ticks(priced.floor)},
        {"exits",std::move(exits)},{"order",std::move(order)}});
}

struct Finding {
    std::string kind{};
    std::string who{};
    std::string basis{};
    const Instruction* fence{};
    const Instruction* partner{};
    Tick visits{};
    Tick saving{};
    Tick loosened{};
    std::string detail{};
};

void rank(const Function& function,const Finding& found,Study& study) {
    if (found.saving==0U) return;
    const Place place=place_of(*found.fence);
    Place other{};
    if (found.partner!=nullptr) other=place_of(*found.partner);
    std::ostringstream key{};
    key << found.kind << '\t' << found.who << '\t' << found.basis << '\t' << (place.near ? "~" : "") << place.file << '\t' << place.line
        << '\t' << place.column << '\t' << (other.near ? "~" : "") << other.file << '\t' << other.line;
    Row& row=study.fences[key.str()];
    accumulate(row.visits,found.visits);
    accumulate(row.saving,found.saving);
    accumulate(row.loosened,found.loosened);
    if (found.saving>row.strongest) {
        row.strongest=found.saving;
        row.function=llvm::demangle(function.getName().str());
        row.detail=found.detail;
    }
}

[[nodiscard]] std::string callee_name(const Item& item) {
    const llvm::CallBase* call=llvm::dyn_cast<llvm::CallBase>(item.source);
    if (call==nullptr) return {};
    const Function* target=(*call).getCalledFunction();
    if (target==nullptr) return "indirect";
    return (*target).getName().str();
}

struct Saving {
    Tick order{};
    Tick loosened{};
};

// One fence at a time. The value of a fence is the ordering saving once it
// alone is gone, less what ordering already saves with it in place.
class Singles final {
public:
    Singles(const Function& function,const Block& block,Study& study) :
        function_(function),block_(block),study_(study) {}

    void run() {
        const Unit& unit=block_.unit;
        const Priced& today=block_.by_release.front();
        base_=today.incoming-today.plan.cost.weighted;
        const bool memory=gain(2U)>base_ && unit.related;
        const bool calls=gain(6U)>base_ || gain(10U)>base_ || gain(12U)>base_;
        if (!memory && !calls) return;
        if (unit.items.size()>single_limit) {
            accumulate(study_.skipped_single,block_.visits);
            return;
        }
        for (std::size_t k=0U;k<unit.items.size();++k) {
            const Item& item=unit.items[k];
            const Index at=static_cast<Index>(k);
            if (memory && (item.kind==Kind::load || item.kind==Kind::store)) access(at);
            if (calls && item.kind==Kind::call) call(at);
            if (calls && item.kind==Kind::note) note(at);
        }
    }
private:
    const Function& function_;
    const Block& block_;
    Study& study_;
    Tick base_{};

    [[nodiscard]] Tick gain(const std::size_t which) const {
        const Priced& priced=block_.by_release[which];
        const Tick result=priced.incoming-priced.plan.cost.weighted;
        return result;
    }

    [[nodiscard]] Saving attempt(const Release& release) const {
        const std::vector<Index>& today=block_.by_release.front().plan.order;
        const std::vector<std::vector<Index>> starts{today};
        const Priced priced=evaluate(block_.unit,release,study_,today,starts);
        const Tick order=priced.incoming-priced.plan.cost.weighted;
        Saving result{};
        result.order=order-std::min(order,base_);
        const Tick now=block_.by_release.front().today;
        result.loosened=now-std::min(now,priced.incoming);
        return result;
    }

    void report(const std::string& kind,const std::string& who,const Index at,const Instruction* partner,
                const Tick saving,const Tick loosened,const std::string& detail) const {
        const Finding found{kind,who,"order",block_.unit.items[at].source,partner,block_.visits,
                            times(saving,block_.visits),times(loosened,block_.visits),detail};
        rank(function_,found,study_);
    }

    // The nearest earlier access whose order the release would drop.
    [[nodiscard]] const Instruction* partner(const Index at,const Relation wanted) const {
        const Unit& unit=block_.unit;
        for (std::size_t k=at;k!=0U;--k) {
            const Item& other=unit.items[k-1U];
            if (other.kind==Kind::ordered) return nullptr;
            if (other.kind!=Kind::load && other.kind!=Kind::store) continue;
            if (!other.writes_memory && !unit.items[at].writes_memory) continue;
            if (unit.relation(static_cast<Index>(k-1U),at)==wanted) return other.source;
        }
        return nullptr;
    }

    void access(const Index at) const {
        const Instruction* maybe=partner(at,Relation::may);
        const Instruction* proof=partner(at,Relation::apart);
        if (maybe==nullptr && proof==nullptr) return;
        const Saving all=attempt(Release{.name="one",.memory=Memory::same_only,.only=at});
        if (all.order==0U) return;
        const Saving proved=attempt(Release{.name="one",.memory=Memory::proved,.only=at});
        const std::string kind=block_.unit.items[at].kind==Kind::load ? "load_after_store" : "store_after_access";
        report(kind,"compiler",at,proof,proved.order,proved.loosened,{});
        const Tick rest=all.order-std::min(all.order,proved.order);
        const Tick loose=all.loosened-std::min(all.loosened,proved.loosened);
        report(kind,"person",at,maybe,rest,loose,{});
    }

    void call(const Index at) const {
        const Item& item=block_.unit.items[at];
        const std::string name=callee_name(item);
        const std::string kind=call_kind(item);
        const Release open{.name="one",.known_calls=true,.unknown_calls=true,.only=at};
        const Saving delay=attempt(open);
        report(kind+"_delay","compiler",at,nullptr,delay.order,delay.loosened,name);
        if (!block_.unit.related) return;
        Release wider=open;
        wider.memory=Memory::proved;
        const Saving proved=attempt(wider);
        const Tick more=proved.order-std::min(proved.order,delay.order);
        const Tick loose=proved.loosened-std::min(proved.loosened,delay.loosened);
        report(kind+"_effects","compiler",at,nullptr,more,loose,name);
        wider.memory=Memory::ignored;
        const Saving all=attempt(wider);
        const Tick known=std::max(proved.order,delay.order);
        const Tick rest=all.order-std::min(all.order,known);
        const Tick limit=std::max(proved.loosened,delay.loosened);
        report(kind+"_effects","person",at,nullptr,rest,all.loosened-std::min(all.loosened,limit),name);
    }

    void note(const Index at) const {
        const Item& item=block_.unit.items[at];
        const Saving saving=attempt(Release{.name="one",.notes=true,.only=at});
        report(end_kind(item),"compiler",at,nullptr,saving.order,saving.loosened,callee_name(item));
    }
};

// A load repeated on the trace although nothing between is known to change
// the value. The saving is the load's work, not a better order.
void repeated_loads(const Function& function,const Trace& trace,const Unit& unit,const Analyses& analyses,
                    const std::vector<Block>& blocks,Study& study) {
    if (!unit.related) return;
    std::vector<Index> starts{0U};
    for (const Index at : trace.blocks) {
        starts.push_back(starts.back()+static_cast<Index>(blocks[at].unit.items.size()));
    }
    for (std::size_t k=1U;k<unit.items.size();++k) {
        const Item& load=unit.items[k];
        if (load.kind!=Kind::load) continue;
        const Instruction* blocker=nullptr;
        const Instruction* source=nullptr;
        std::string detail{};
        for (std::size_t j=k;j!=0U && source==nullptr;--j) {
            const Item& before=unit.items[j-1U];
            if (before.kind==Kind::ordered) break;
            const bool access=before.kind==Kind::load || before.kind==Kind::store;
            if (access) {
                const llvm::Value* value=before.source;
                if (const llvm::StoreInst* store=llvm::dyn_cast<llvm::StoreInst>(before.source))
                    value=(*store).getValueOperand();
                const llvm::AliasResult same=analyses.aliases.alias(llvm::MemoryLocation::get(before.source),
                                                                    llvm::MemoryLocation::get(load.source));
                if (same==llvm::AliasResult::MustAlias) {
                    if ((*value).getType()==(*load.source).getType()) source=before.source;
                    break;
                }
            }
            if (!before.writes_memory || blocker!=nullptr) continue;
            const Relation relation=unit.relation(static_cast<Index>(j-1U),static_cast<Index>(k));
            if (relation==Relation::apart) continue;
            blocker=before.source;
            detail=before.kind==Kind::call ? "call "+callee_name(before) : std::string("store");
        }
        if (source==nullptr) continue;
        const Block& home=blocks[trace.blocks[load.home]];
        const Index local=static_cast<Index>(k)-starts[load.home];
        const Release removed{.name="one",.removed=local};
        const std::vector<Index>& today=home.by_release.front().plan.order;
        const std::vector<std::vector<Index>> start{today};
        const Priced priced=evaluate(home.unit,removed,study,today,start);
        const Tick before=home.by_release.front().plan.cost.weighted;
        const Tick saving=before-std::min(before,priced.plan.cost.weighted);
        const Tick visits=trace.flow[load.home];
        const Finding found{"repeated_load",blocker==nullptr ? "compiler" : "person","work",load.source,
                            blocker==nullptr ? source : blocker,visits,times(saving,visits),0U,detail};
        rank(function,found,study);
    }
}

[[nodiscard]] const llvm::Value* object_of(const Item& access) {
    const llvm::Value* object=llvm::getUnderlyingObject(llvm::MemoryLocation::get(access.source).Ptr);
    return object;
}

// The block before the branch already uses the object this load reads. That is
// evidence for a person that the address is valid, not a proof.
[[nodiscard]] bool touched_before(const Unit& pair,const Item& load) {
    const llvm::Value* object=object_of(load);
    for (const Item& item : pair.items) {
        if (item.home!=0U) break;
        if ((item.kind==Kind::load || item.kind==Kind::store) && object_of(item)==object) return true;
    }
    return false;
}

// Joins two neighbouring blocks and nothing else.
void one_branch(const Function& function,const Trace& trace,const std::size_t link,const Callees& callees,
                const Analyses& analyses,const std::vector<Block>& blocks,Study& study) {
    const Block& first=blocks[trace.blocks[link]];
    const Block& second=blocks[trace.blocks[link+1U]];
    const Tick through=std::min(trace.along[link],first.visits);
    if (through==0U) return;
    Unit pair=lower({first.unit.blocks.front(),second.unit.blocks.front()},{first.visits-through,through},callees);
    speculate(pair,analyses);
    const Trace part{{trace.blocks[link],trace.blocks[link+1U]},{first.visits,through},{through}};
    const std::vector<Index> today=joined(part,blocks,0U);
    const std::vector<std::vector<Index>> starts{today};
    const Priced& a=first.by_release.front();
    const Priced& b=second.by_release.front();
    const Tick already=times(a.incoming-a.plan.cost.weighted,first.visits)+
                       times(b.incoming-b.plan.cost.weighted,through);
    const Tick now=times(a.today,first.visits)+times(b.today,through);
    const Priced safe=evaluate(pair,Release{.name="one",.branches=true},study,today,starts);
    const Tick order=safe.incoming-safe.plan.cost.weighted;
    const Tick saving=order-std::min(order,already);
    const Instruction* branch=(*first.unit.blocks.front()).getTerminator();
    const bool join=(*branch).getNumSuccessors()==1U;
    const Finding found{join ? "join" : "branch","compiler","order",branch,nullptr,first.visits,saving,
                        now-std::min(now,safe.incoming),{}};
    rank(function,found,study);
    const Tick limit=std::max(order,already);
    for (std::size_t k=0U;k<pair.items.size();++k) {
        const Item& load=pair.items[k];
        if (load.rise==load.rise_if_valid) continue;
        const Release release{.name="one",.branches=true,.valid_loads=true,.only=static_cast<Index>(k)};
        const Priced valid=evaluate(pair,release,study,today,starts);
        const Tick all=valid.incoming-valid.plan.cost.weighted;
        const Finding late{touched_before(pair,load) ? "late_test_same_object" : "late_test","person","order",branch,
                           load.source,first.visits,all-std::min(all,limit),now-std::min(now,valid.incoming),{}};
        rank(function,late,study);
    }
}

void show_block(const Function& function,const std::size_t number,const Block& block,Study& study) {
    llvm::json::Object rows{};
    for (std::size_t r=0U;r<releases.size();++r) {
        const Priced& priced=block.by_release[r];
        llvm::json::Array order{};
        for (const Index item : priced.plan.order) order.push_back(item);
        rows[releases[r].name]=llvm::json::Object{{"today",signed_ticks(priced.today)},
            {"incoming",signed_ticks(priced.incoming)},{"best",signed_ticks(priced.plan.cost.weighted)},
            {"floor",signed_ticks(priced.floor)},{"order",std::move(order)}};
    }
    study.blocks.push_back(llvm::json::Object{{"function",function.getName().str()},
        {"block",static_cast<std::int64_t>(number)},{"visits",signed_ticks(block.visits)},
        {"releases",std::move(rows)}});
}

void study_function(const Function& function,const std::map<Index,Tick>& counts,const Callees& callees,
                    const Analyses& analyses,Study& study) {
    Shape shape{};
    for (const BasicBlock& block : function) {
        const Index id=static_cast<Index>(shape.blocks.size());
        const std::map<Index,Tick>::const_iterator count=counts.find(id);
        const Tick visits=count==counts.end() ? 0U : (*count).second;
        shape.index.emplace(&block,id);
        shape.blocks.push_back(&block);
        shape.counts.push_back(visits);
        shape.visits.emplace(&block,visits);
    }
    if (!counts.empty() && (*counts.rbegin()).first>=shape.blocks.size())
        throw std::invalid_argument("count for a missing block");
    std::vector<Block> blocks(shape.blocks.size());
    for (std::size_t k=0U;k<blocks.size();++k) {
        if (shape.counts[k]==0U) continue;
        blocks[k]=study_block(*shape.blocks[k],shape.counts[k],callees,analyses,study);
        accumulate(study.shared_after,times(blocks[k].by_release.front().plan.cost.weighted,shape.counts[k]));
        for (std::size_t r=0U;r<releases.size();++r) {
            Total& total=study.totals[r];
            accumulate(total.visits,shape.counts[k]);
            if (releases[r].memory!=Memory::today && !blocks[k].unit.related) accumulate(total.limited,shape.counts[k]);
            std::pair<Tick,Tick>& state=total.bounds[bound_state(blocks[k].unit,releases[r])];
            accumulate(state.first,shape.counts[k]);
            accumulate(state.second,times(blocks[k].by_release[r].today,shape.counts[k]));
            if (releases[r].branches) continue;
            record(total,blocks[k].by_release[r],shape.counts[k],shape.counts[k]);
            windows(blocks[k].unit,build(blocks[k].unit,releases[r],study.architecture),shape.counts[k],total);
        }
        if (study.detail) show_block(function,k,blocks[k],study);
        Singles(function,blocks[k],study).run();
    }
    std::set<Index> linked{};
    for (const bool copies : {true,false}) {
        for (const Trace& trace : traces(function,shape,copies)) {
            const bool several=trace.blocks.size()>1U;
            std::vector<const BasicBlock*> members{};
            for (const Index at : trace.blocks) members.push_back(shape.blocks[at]);
            Unit unit=lower(members,leaving(trace.flow),callees);
            relate(unit,analyses);
            speculate(unit,analyses);
            for (std::size_t r=0U;r<releases.size();++r) {
                if (!releases[r].branches || releases[r].without_copies==copies) continue;
                if (several) {
                    study_trace(trace,unit,blocks,r,study);
                    continue;
                }
                const Block& alone=blocks[trace.blocks.front()];
                const Tick visits=trace.flow.front();
                record(study.totals[r],alone.by_release[r],visits,visits);
                windows(alone.unit,build(alone.unit,releases[r],study.architecture),visits,study.totals[r]);
            }
            if (!copies) continue;
            repeated_loads(function,trace,unit,analyses,blocks,study);
            for (std::size_t k=0U;several && k<trace.blocks.size();++k) {
                accumulate(study.traced,trace.flow[k]);
                if (k!=0U && (*shape.blocks[trace.blocks[k]]).getSinglePredecessor()==nullptr)
                    accumulate(study.duplicated,trace.flow[k]);
                if (k+1U<trace.blocks.size() && linked.insert(trace.blocks[k]).second)
                    one_branch(function,trace,k,callees,analyses,blocks,study);
            }
        }
    }
}

// Shortest and longest paths over a function's blocks give its bounds.
struct Reached {
    Tick cost{};
    Index block{};
    [[nodiscard]] bool operator<(const Reached& other) const noexcept {
        if (cost!=other.cost) return cost>other.cost;
        return block>other.block;
    }
};

[[nodiscard]] Tick shortest(const Shape& shape,const std::vector<Tick>& weights) {
    std::vector<Tick> best(weights.size(),std::numeric_limits<Tick>::max());
    std::priority_queue<Reached> queue{};
    best[0U]=weights[0U];
    queue.push(Reached{weights[0U],0U});
    while (!queue.empty()) {
        const Reached at=queue.top();
        queue.pop();
        if (at.cost!=best[at.block]) continue;
        const Instruction* last=(*shape.blocks[at.block]).getTerminator();
        if (llvm::isa<llvm::ReturnInst>(*last)) return at.cost;
        for (const BasicBlock* next : llvm::successors(shape.blocks[at.block])) {
            const Index to=shape.index.at(next);
            const Tick cost=at.cost+weights[to];
            if (cost>=best[to]) continue;
            best[to]=cost;
            queue.push(Reached{cost,to});
        }
    }
    return 0U;
}

// Zero when the function has a cycle or an unknown piece on some path.
[[nodiscard]] Tick longest(const Shape& shape,const std::vector<Tick>& weights) {
    std::vector<Index> incoming_edges(weights.size(),0U);
    std::vector<unsigned char> reached(weights.size(),0U);
    std::vector<Index> stack{0U};
    reached[0U]=1U;
    std::size_t live=0U;
    while (!stack.empty()) {
        const Index at=stack.back();
        stack.pop_back();
        ++live;
        for (const BasicBlock* next : llvm::successors(shape.blocks[at])) {
            const Index to=shape.index.at(next);
            ++incoming_edges[to];
            if (reached[to]!=0U) continue;
            reached[to]=1U;
            stack.push_back(to);
        }
    }
    std::vector<Tick> cost(weights.size(),0U);
    std::size_t visited=0U;
    Tick result=0U;
    stack.push_back(0U);
    if (incoming_edges[0U]!=0U) return 0U;
    while (!stack.empty()) {
        const Index at=stack.back();
        stack.pop_back();
        ++visited;
        if (weights[at]==0U) return 0U;
        const Tick total=cost[at]+weights[at];
        if (llvm::isa<llvm::ReturnInst>(*(*shape.blocks[at]).getTerminator())) result=std::max(result,total);
        for (const BasicBlock* next : llvm::successors(shape.blocks[at])) {
            const Index to=shape.index.at(next);
            cost[to]=std::max(cost[to],total);
            --incoming_edges[to];
            if (incoming_edges[to]==0U) stack.push_back(to);
        }
    }
    return visited==live ? result : 0U;
}

[[nodiscard]] bool bound_function(const Function& function,const Callees& callees,const Architecture arch,
                                  Facts& facts) {
    Shape shape{};
    std::vector<Tick> full{};
    std::vector<Tick> slots{};
    std::vector<Tick> upper{};
    const Release blocks{.name="floor",.memory=Memory::same_only,.known_calls=true,.unknown_calls=true,.notes=true};
    Release any=blocks;
    any.branches=true;
    const Rule rule{arch,true,false,false};
    Tick entry=0U;
    Tick exit=std::numeric_limits<Tick>::max();
    for (const BasicBlock& block : function) {
        const Index id=static_cast<Index>(shape.blocks.size());
        shape.index.emplace(&block,id);
        shape.blocks.push_back(&block);
    }
    for (const BasicBlock& block : function) {
        Unit unit=lower({&block},{1U},callees);
        unit.related=true;
        unit.slot.assign(unit.items.size(),none);
        // Nothing is asked of alias analysis here, so no access order is
        // assumed and the bound holds whatever the answers would be.
        for (Item& item : unit.items) {
            if (item.kind==Kind::load || item.kind==Kind::store) {
                item.reads_memory=false;
                item.writes_memory=false;
            }
        }
        const Graph graph=build(unit,blocks,arch);
        Tick child=0U;
        Tick issued=0U;
        Tick top=0U;
        bool known=true;
        for (std::size_t k=0U;k<graph.nodes.size();++k) {
            const Node& node=graph.nodes[k];
            const Item& item=unit.items[k];
            child+=node.child;
            issued+=static_cast<Tick>(node.issues && !node.absent);
            if (item.kind==Kind::ordered) known=false;
            if (item.kind!=Kind::call) continue;
            if (item.known) issued+=item.callee.issues;
            if (item.known && item.callee.longest!=0U) top+=item.callee.longest;
            else known=false;
        }
        full.push_back(floor(graph,rule)+child);
        slots.push_back(issued);
        Unit plain=lower({&block},{1U},callees);
        const Graph today=build(plain,releases[0U],arch);
        const Tick cost=price(today,incoming(today),rule).weighted+top;
        upper.push_back(known ? cost : 0U);
        const bool leaves=llvm::isa<llvm::ReturnInst>(*block.getTerminator());
        if (!leaves && &block!=&function.getEntryBlock()) continue;
        const Graph loose=build(unit,any,arch);
        Tick inner=0U;
        for (const Node& node : loose.nodes) inner+=node.child;
        const Tick least=floor(loose,rule)+inner;
        if (&block==&function.getEntryBlock()) entry=least;
        if (leaves) exit=std::min(exit,least);
    }
    facts.blocks=shortest(shape,full);
    if (facts.blocks==0U) return false;
    facts.issues=shortest(shape,slots);
    const Tick width=stx_priroda::budget(arch).issue;
    facts.any=std::max({(facts.issues+width-1U)/width,entry,exit});
    facts.any=std::min(facts.any,facts.blocks);
    facts.longest=longest(shape,upper);
    return true;
}

// Callees first. A function on a call cycle sees what is finished so far,
// which only makes its lower cost smaller.
void bound_module(const llvm::Module& module,const Architecture arch,Callees& callees) {
    std::vector<const Function*> functions{};
    std::unordered_map<const Function*,Index> index{};
    for (const Function& function : module) {
        if (function.isDeclaration()) continue;
        index.emplace(&function,static_cast<Index>(functions.size()));
        functions.push_back(&function);
    }
    std::vector<std::vector<Index>> parents(functions.size());
    std::vector<Index> waiting(functions.size(),0U);
    for (std::size_t k=0U;k<functions.size();++k) {
        for (const BasicBlock& block : *functions[k]) {
            for (const Instruction& inst : block) {
                const llvm::CallBase* call=llvm::dyn_cast<llvm::CallBase>(&inst);
                if (call==nullptr || (*call).getCalledFunction()==nullptr) continue;
                const std::unordered_map<const Function*,Index>::const_iterator found=
                    index.find((*call).getCalledFunction());
                if (found==index.end()) continue;
                parents[(*found).second].push_back(static_cast<Index>(k));
                ++waiting[k];
            }
        }
    }
    std::deque<Index> ready{};
    std::vector<unsigned char> done(functions.size(),0U);
    for (std::size_t k=0U;k<functions.size();++k) {
        if (waiting[k]==0U) ready.push_back(static_cast<Index>(k));
    }
    std::size_t cyclic=0U;
    while (true) {
        if (ready.empty()) {
            while (cyclic<functions.size() && done[cyclic]!=0U) ++cyclic;
            if (cyclic==functions.size()) break;
            ready.push_back(static_cast<Index>(cyclic));
        }
        const Index at=ready.front();
        ready.pop_front();
        if (done[at]!=0U) continue;
        done[at]=1U;
        Facts facts{};
        if (bound_function(*functions[at],callees,arch,facts)) callees.local.emplace(functions[at],facts);
        for (const Index parent : parents[at]) {
            if (waiting[parent]==0U) continue;
            --waiting[parent];
            if (waiting[parent]==0U) ready.push_back(parent);
        }
    }
}

void print_bounds(const llvm::Module& module,const Callees& callees) {
    for (const Function& function : module) {
        const std::unordered_map<const Function*,Facts>::const_iterator found=callees.local.find(&function);
        if (found==callees.local.end() || function.hasLocalLinkage()) continue;
        const Facts& facts=(*found).second;
        llvm::outs() << function.getName() << ' ' << facts.blocks << ' ' << facts.any << ' ' << facts.issues
                     << ' ' << facts.longest << '\n';
    }
}

void read_bounds(const std::string& path,Callees& callees) {
    std::ifstream input(path);
    if (!input) throw std::invalid_argument("cannot read callee bounds");
    std::string name{};
    Facts facts{};
    while (input >> name >> facts.blocks >> facts.any >> facts.issues >> facts.longest) {
        if (!callees.program.emplace(name,facts).second) throw std::invalid_argument("callee listed twice");
    }
    if (!input.eof()) throw std::invalid_argument("malformed callee bounds");
    callees.complete=true;
}

[[nodiscard]] std::map<Index,std::map<Index,Tick>> read_counts(const std::string& path) {
    std::ifstream input(path);
    if (!input) throw std::invalid_argument("cannot read block counts");
    std::map<Index,std::map<Index,Tick>> counts{};
    Index function{};
    Index block{};
    Tick visits{};
    while (input >> function >> block >> visits) {
        if (!counts[function].emplace(block,visits).second) throw std::invalid_argument("block counted twice");
    }
    if (!input.eof()) throw std::invalid_argument("malformed block counts");
    return counts;
}

void print_study(Study& study) {
    llvm::json::Object rows{};
    for (std::size_t r=0U;r<releases.size();++r) {
        const Total& total=study.totals[r];
        llvm::json::Array sizes{};
        for (const std::pair<const std::uint64_t,Tick>& entry : total.windows) {
            sizes.push_back(llvm::json::Array{signed_ticks(entry.first),signed_ticks(entry.second)});
        }
        llvm::json::Object ends{};
        for (const std::pair<const std::string,Tick>& entry : total.ends) ends[entry.first]=signed_ticks(entry.second);
        llvm::json::Object bounds{};
        for (const std::pair<const std::string,std::pair<Tick,Tick>>& entry : total.bounds) {
            bounds[entry.first]=llvm::json::Array{signed_ticks(entry.second.first),signed_ticks(entry.second.second)};
        }
        rows[releases[r].name]=llvm::json::Object{{"ceiling",releases[r].ceiling},
            {"today_accounting_incoming_order",signed_ticks(total.today)},
            {"release_accounting_incoming_order",signed_ticks(total.incoming)},
            {"release_accounting_todays_best_order",signed_ticks(total.carried)},
            {"release_accounting_best_order",signed_ticks(total.best)},
            {"release_accounting_lower_bound",signed_ticks(total.floor)},
            {"ticks_proved_optimal",signed_ticks(total.certified)},{"visits",signed_ticks(total.visits)},
            {"visits_reordered",signed_ticks(total.changed)},{"visits_without_alias_answers",signed_ticks(total.limited)},
            {"window_sizes",std::move(sizes)},{"window_ends",std::move(ends)},{"upper_bounds",std::move(bounds)}};
    }
    llvm::json::Array fences{};
    for (const std::pair<const std::string,Row>& entry : study.fences) {
        const Row& row=entry.second;
        fences.push_back(llvm::json::Object{{"key",llvm::json::fixUTF8(entry.first)},{"visits",signed_ticks(row.visits)},
            {"saving",signed_ticks(row.saving)},{"accounting",signed_ticks(row.loosened)},
            {"strongest",signed_ticks(row.strongest)},{"function",row.function},{"detail",row.detail}});
    }
    llvm::json::Object result{{"format","stx.fences.1"},{"releases",std::move(rows)},{"fences",std::move(fences)},
        {"published_model",llvm::json::Array{signed_ticks(study.published_before),signed_ticks(study.published_after)}},
        {"shared_finder_after",signed_ticks(study.shared_after)},
        {"visits_too_large_for_single_fences",signed_ticks(study.skipped_single)},
        {"block_visits_on_traces",signed_ticks(study.traced)},
        {"block_visits_needing_a_copy",signed_ticks(study.duplicated)}};
    if (study.detail) {
        result["blocks"]=std::move(study.blocks);
        result["traces"]=std::move(study.traces);
    }
    llvm::outs() << llvm::json::Value(std::move(result)) << '\n';
}

struct Options {
    std::string module{};
    std::string counts{};
    std::string callees{};
    Architecture architecture{Architecture::arm64};
    bool bounds{};
    bool detail{};
};

[[nodiscard]] Options parse(const int argc,char** argv) {
    Options options{};
    for (int k=1;k<argc;++k) {
        const std::string_view word(argv[k]);
        const bool more=k+1<argc;
        if (word=="--bounds") options.bounds=true;
        else if (word=="--detail") options.detail=true;
        else if (word=="--callees" && more) options.callees=argv[++k];
        else if (word=="--arch" && more) {
            const std::string_view name(argv[++k]);
            if (name=="x86_64") options.architecture=Architecture::x86_64;
            else if (name!="arm64") throw std::invalid_argument("unknown architecture");
        }
        else if (options.module.empty()) options.module=word;
        else if (options.counts.empty()) options.counts=word;
        else throw std::invalid_argument("too many arguments");
    }
    if (options.module.empty() || options.counts.empty()!=options.bounds)
        throw std::invalid_argument("usage: stx-fences MODULE.bc COUNTS [--detail] | MODULE.bc --bounds"
                                    "  [--callees BOUNDS] [--arch arm64|x86_64]");
    return options;
}

int run(const int argc,char** argv) {
    const Options options=parse(argc,argv);
    llvm::LLVMContext context{};
    llvm::SMDiagnostic diagnostic{};
    const std::unique_ptr<llvm::Module> module=llvm::parseIRFile(options.module,diagnostic,context);
    if (!module) {
        diagnostic.print("stx-fences",llvm::errs());
        return 1;
    }
    if (llvm::verifyModule(*module,&llvm::errs())) return 1;
    Callees callees{};
    if (!options.callees.empty()) read_bounds(options.callees,callees);
    bound_module(*module,options.architecture,callees);
    if (options.bounds) {
        print_bounds(*module,callees);
        llvm::outs().flush();
        return llvm::outs().has_error() ? 1 : 0;
    }
    const std::map<Index,std::map<Index,Tick>> counts=read_counts(options.counts);
    llvm::PassBuilder builder{};
    llvm::LoopAnalysisManager loops{};
    llvm::FunctionAnalysisManager functions{};
    llvm::CGSCCAnalysisManager components{};
    llvm::ModuleAnalysisManager modules{};
    builder.registerModuleAnalyses(modules);
    builder.registerCGSCCAnalyses(components);
    builder.registerFunctionAnalyses(functions);
    builder.registerLoopAnalyses(loops);
    builder.crossRegisterProxies(loops,functions,components,modules);
    static_cast<void>(modules.getResult<llvm::GlobalsAA>(*module));
    Study study{};
    study.architecture=options.architecture;
    study.detail=options.detail;
    Index ordinal=0U;
    for (Function& function : *module) {
        if (function.isDeclaration()) continue;
        const std::map<Index,std::map<Index,Tick>>::const_iterator found=counts.find(ordinal);
        ++ordinal;
        if (found==counts.end()) continue;
        const Analyses analyses{functions.getResult<llvm::AAManager>(function),
                                functions.getResult<llvm::AssumptionAnalysis>(function),
                                functions.getResult<llvm::DominatorTreeAnalysis>(function)};
        study_function(function,(*found).second,callees,analyses,study);
        functions.clear(function,function.getName());
    }
    if (!counts.empty() && (*counts.rbegin()).first>=ordinal) throw std::invalid_argument("count for a missing function");
    print_study(study);
    llvm::outs().flush();
    return llvm::outs().has_error() ? 1 : 0;
}
} // namespace

int main(const int argc,char** argv) {
    try {
        const int status=run(argc,argv);
        return status;
    } catch (const std::exception& error) {
        llvm::errs() << "stx-fences: " << error.what() << '\n';
        return 1;
    }
}
