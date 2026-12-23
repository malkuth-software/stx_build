#include "shaper.hpp"
#include "index.hpp"
#include <boundary.hpp>
#include "bounds.hpp"
#include "branches.hpp"
#include "requests.hpp"
#include "sinking.hpp"
#include "windows.hpp"
#include <llvm/CodeGen/MachineBasicBlock.h>
#include <llvm/Analysis/PostDominators.h>
#include <llvm/IR/CFG.h>
#include <llvm/IR/IntrinsicInst.h>
#include <llvm/IR/IRBuilder.h>
#include <llvm/IR/Module.h>
#include <llvm/IR/Verifier.h>
#include <llvm/Support/ErrorHandling.h>
#include <llvm/Support/FileSystem.h>
#include <llvm/Support/MemoryBuffer.h>
#include <llvm/Support/raw_ostream.h>
#include <algorithm>
#include <array>
#include <cstdlib>
#include <limits>
#include <memory>
#include <utility>

namespace stx_boot {
namespace {
using llvm::BasicBlock;
using llvm::Function;
using llvm::Instruction;

// Regions that LLVM's queue kept from following their route. Those that
// would have been refused against their incoming order are named.
struct Strays {
    Cost regions{};
    Cost picks{};
    Cost abandoned{};
    Cost broke_rule{};
};

// What it takes to run a function once: its instructions, and the values
// that find no register, each with one save and one reload.
struct Toll {
    Cost instructions{};
    Cost evictions{};
    // The same over a whole recorded run, for code built with a profile.
    // These are counts and can be compared with what a run retires.
    Cost run_instructions{};
    Cost run_evictions{};
    // The parts of run_evictions: values live across each call beyond what
    // a callee preserves, summed over the calls of a block, and values
    // beyond the budget at the block's peak. widest takes the largest call
    // of a block in place of the sum.
    Cost run_calls{};
    Cost run_peaks{};
    Cost run_widest{};
};

struct Report {
    Cost modules{};
    Cost functions{};
    Cost ir{};
    Cost blocks{};
    Cost conditional_inputs{};
    Cost external_calls{};
    Cost global_bodies{};
    Cost unknown_calls{};
    Cost nested_calls{};
    Cost nested_static{};
    Cost nested_expected{};
    Cost shaped_children{};
    Cost anchors{};
    Cost cyclic{};
    Cost exhausted{};
    Cost cfg_cycles{};
    Cost cfg_depth{};
    Cost local_depth{};
    Cost global_depth{};
    Cost reverse_context{};
    Cost scheduled{};
    Cost machine_regions{};
    Cost machine_nodes{};
    Cost issued{};
    Cost decisions{};
    Cost departures{};
    Cost guided{};
    Cost guided_regions{};
    Cost guided_decisions{};
    Cost open_signals{};
    Cost bounded_functions{};
    Cost bounded_calls{};
    Cost open_demands{};
    // Functions too large to count what is live in them.
    Cost uncounted_lives{};
    // Operations that are part of whatever reads them.
    Cost folded{};
    // One entry to every function, by estimated visits, in 1/256ths.
    Toll before{};
    Toll after{};
    Cost stable{};
    Metrics macro{};
    Metrics stall{};
    Sinking sinking{};
    Paths paths{};
    Requests requests{};
    stx_gate::Record machine{};
    stx_priroda::dispatch::Dates final{};
    Strays strays{};
};

void print(llvm::raw_ostream& out,const char* name,const stx_priroda::dispatch::Dates& cost) {
    out<<",\""<<name<<"\":{\"lower\":"<<cost.minimum<<",\"upper\":"<<cost.padded<<"}";
}

void print(llvm::raw_ostream& out,const stx_gate::Record& data) {
    out<<"{\"windows\":"<<data.windows<<",\"improved\":"<<data.improved<<",\"equal\":"<<data.equal
       <<",\"rejected\":"<<data.rejected<<",\"same_order\":"<<data.same_order
       <<",\"relieved\":"<<data.relieved<<",\"by_picker\":"<<data.by_picker<<",\"unbounded\":"<<data.unbounded
       <<",\"rejected_lower\":"<<data.rejected_lower<<",\"rejected_upper\":"<<data.rejected_upper
       <<",\"rejected_live\":"<<data.rejected_live
       <<",\"rejected_work\":"<<data.rejected_work<<",\"less_work\":"<<data.less_work
       <<",\"rejected_evictions\":"<<data.rejected_evictions<<",\"gathered\":"<<data.gathered
       <<",\"evictions_before\":"<<data.evictions_before<<",\"evictions_committed\":"<<data.evictions_committed
       <<",\"returns_before\":"<<data.returns_before<<",\"returns_committed\":"<<data.returns_committed<<",\"restored\":"<<data.restored
       <<",\"singles\":"<<data.singles<<",\"links\":"<<data.links<<",\"apart_before\":"<<data.apart_before
       <<",\"apart_kept\":"<<data.apart_kept;
    print(out,"restored_cost",data.restored_cost);
    print(out,"before",data.before);
    print(out,"proposed",data.proposed);
    print(out,"committed",data.committed);
    print(out,"single",data.single);
    out<<"}";
}

void print(llvm::raw_ostream& out,const Memory& data) {
    out<<"{\"cleared\":"<<data.cleared<<",\"cleared_by_type\":"<<data.cleared_by_type
       <<",\"kept_may\":"<<data.kept_may<<",\"kept_must\":"<<data.kept_must
       <<",\"kept_call\":"<<data.kept_call<<",\"kept_limit\":"<<data.kept_limit
       <<",\"fence_ordered\":"<<data.fence_ordered<<",\"fence_unsized\":"<<data.fence_unsized
       <<",\"fence_call\":"<<data.fence_call<<",\"fence_effect\":"<<data.fence_effect<<"}";
}

void print(llvm::raw_ostream& out,const Sinking& data) {
    out<<"{\"blocks\":"<<data.blocks<<",\"operations\":"<<data.sunk<<",\"loads\":"<<data.sunk_loads
       <<",\"renamed\":"<<data.renamed<<",\"held_effect\":"<<data.held_effect
       <<",\"held_needed\":"<<data.held_needed<<",\"held_memory\":"<<data.held_memory
       <<",\"held_later\":"<<data.held_later<<",\"held_price\":"<<data.held_price<<",\"held_limit\":"<<data.held_limit
       <<",\"held_twin\":"<<data.held_twin<<",\"held_pair\":"<<data.held_pair
       <<",\"work_removed_x256\":"<<data.work_removed<<",\"gate\":";
    print(out,data.gate);
    out<<"}";
}

void print(llvm::raw_ostream& out,const Paths& data) {
    const Ends& ends=data.ends;
    out<<"{\"paths\":"<<data.paths<<",\"blocks\":"<<data.blocks<<",\"passed_over\":"<<data.passed_over
       <<",\"sites\":"<<data.sites<<",\"exits\":"<<data.exits<<",\"exits_earlier\":"<<data.exits_earlier
       <<",\"exits_shorter\":"<<data.exits_shorter<<",\"kept_below\":"<<data.kept_below
       <<",\"work_x256\":{\"before\":"<<data.work_before<<",\"after\":"<<data.work_after
       <<"},\"saves_x256\":{\"before\":"<<data.evictions_before<<",\"after\":"<<data.evictions_after<<"}"
       <<",\"changed\":"<<data.changed<<",\"risen\":"<<data.risen<<",\"risen_loads\":"<<data.risen_loads
       <<",\"marked\":"<<data.marked<<",\"sunk\":"<<data.sunk<<",\"held_loads\":"<<data.held_loads<<",\"held_stores\":"<<data.held_stores
       <<",\"constrained\":"<<data.constrained
       <<",\"ends\":{\"call\":"<<ends.call<<",\"ordered\":"<<ends.ordered<<",\"effect\":"<<ends.effect
       <<",\"marker\":"<<ends.marker<<",\"opaque\":"<<ends.opaque<<",\"join\":"<<ends.join
       <<",\"handler\":"<<ends.handler<<",\"leaves\":"<<ends.leaves<<",\"jump\":"<<ends.jump
       <<",\"limit\":"<<ends.limit<<"},\"gate\":";
    print(out,data.gate);
    out<<",\"weighted_x256\":{\"windows\":"<<data.gate.windows;
    print(out,"before",data.weighted.before);
    print(out,"committed",data.weighted.committed);
    out<<"},\"memory\":";
    print(out,data.memory);
    out<<"}";
}

void print(llvm::raw_ostream& out,const Metrics& data) {
    out<<"{\"regions\":"<<data.gate.windows<<",\"sites\":"<<data.sites<<",\"groups\":"<<data.groups
       <<",\"changed\":"<<data.changed<<",\"displaced\":"<<data.displaced
       <<",\"across_calls\":"<<data.across_calls<<",\"moved_calls\":"<<data.moved_calls
       <<",\"choices\":"<<data.choices<<",\"constrained\":"<<data.constrained
       <<",\"capped\":"<<data.capped<<",\"saves_x256\":{\"before\":"<<data.evictions_before
       <<",\"after\":"<<data.evictions_after<<"},\"gate\":";
    print(out,data.gate);
    out<<",\"weighted_x256\":{\"windows\":"<<data.gate.windows;
    print(out,"before",data.weighted.before);
    print(out,"proposed",data.weighted.proposed);
    print(out,"committed",data.weighted.committed);
    out<<"},\"memory\":";
    print(out,data.memory);
    out<<"}";
}

void deliver(const Report& report) {
    const char* directory=std::getenv("STX_SHAPE_STATS");
    if (!directory) llvm::report_fatal_error("missing bootstrap measurement directory");
    const std::string pattern=std::string(directory)+"/unit-%%%%%%%%%%%%%%%%.json";
    llvm::SmallString<256> target{};
    int fd=-1;
    const std::error_code created=llvm::sys::fs::createUniqueFile(pattern,fd,target);
    if (created) llvm::report_fatal_error("cannot create bootstrap counters");
    llvm::raw_fd_ostream out(fd,true);
    out<<"{\"modules\":"<<report.modules<<",\"functions\":"<<report.functions
       <<",\"ir\":"<<report.ir<<",\"blocks\":"<<report.blocks
       <<",\"conditional_inputs\":"<<report.conditional_inputs
       <<",\"external_calls\":"<<report.external_calls<<",\"global_bodies\":"<<report.global_bodies
       <<",\"unknown_calls\":"<<report.unknown_calls<<",\"nested_calls\":"<<report.nested_calls
       <<",\"nested_static\":"<<report.nested_static<<",\"nested_expected\":"<<report.nested_expected
       <<",\"shaped_children\":"<<report.shaped_children<<",\"anchors\":"<<report.anchors
       <<",\"cyclic\":"<<report.cyclic<<",\"exhausted\":"<<report.exhausted
       <<",\"cfg_cycles\":"<<report.cfg_cycles<<",\"cfg_depth\":"<<report.cfg_depth
       <<",\"local_depth\":"<<report.local_depth<<",\"global_depth\":"<<report.global_depth
       <<",\"reverse_context\":"<<report.reverse_context<<",\"scheduled\":"<<report.scheduled
       <<",\"machine_regions\":"<<report.machine_regions<<",\"machine_nodes\":"<<report.machine_nodes
       <<",\"issued\":"<<report.issued<<",\"decisions\":"<<report.decisions
       <<",\"departures\":"<<report.departures<<",\"guided\":"<<report.guided
       <<",\"guided_regions\":"<<report.guided_regions<<",\"guided_decisions\":"<<report.guided_decisions
       <<",\"open_signals\":"<<report.open_signals
       <<",\"bounded_functions\":"<<report.bounded_functions<<",\"bounded_calls\":"<<report.bounded_calls
       <<",\"open_demands\":"<<report.open_demands<<",\"uncounted_lives\":"<<report.uncounted_lives<<",\"folded\":"<<report.folded<<",\"stable\":"<<report.stable<<",\"conditions\":"<<report.sinking.branches
       <<",\"sunk\":"<<report.sinking.sunk<<",\"sunk_blocks\":"<<report.sinking.blocks
       <<",\"toll_x256\":{\"before\":{\"instructions\":"<<report.before.instructions
       <<",\"saves\":"<<report.before.evictions<<",\"reloads\":"<<report.before.evictions
       <<"},\"after\":{\"instructions\":"<<report.after.instructions
       <<",\"saves\":"<<report.after.evictions<<",\"reloads\":"<<report.after.evictions<<"}}"
       <<",\"toll_run\":{\"before\":{\"instructions\":"<<report.before.run_instructions
       <<",\"saves\":"<<report.before.run_evictions<<",\"calls\":"<<report.before.run_calls
       <<",\"peaks\":"<<report.before.run_peaks<<",\"widest\":"<<report.before.run_widest
       <<"},\"after\":{\"instructions\":"
       <<report.after.run_instructions<<",\"saves\":"<<report.after.run_evictions<<"}}"
       <<",\"sink\":";
    print(out,report.sinking);
    out<<",\"macro\":";
    print(out,report.macro);
    out<<",\"stall\":";
    print(out,report.stall);
    out<<",\"branches\":";
    print(out,report.paths);
    out<<",\"requests\":";
    print(out,report.requests);
    out<<",\"machine\":{\"gate\":";
    print(out,report.machine);
    print(out,"final",report.final);
    out<<",\"strayed_regions\":"<<report.strays.regions<<",\"strayed_picks\":"<<report.strays.picks
       <<",\"abandoned_plans\":"<<report.strays.abandoned<<",\"strayed_broke_rule\":"<<report.strays.broke_rule<<"}}\n";
    out.close();
    if (out.has_error()) llvm::report_fatal_error("cannot finish bootstrap counters");
}

// A compiled function is never recursively expanded. After processing
// its body, retain the observed price for substitution into its callers.
struct Definition {
    Function* body{};
    Weight boundary{};
    Weight revised{};
    Cost expected{};
    Bound cost{};
    bool changed{};
};
struct Result {
    Weight local{};
    Cost expected{};
    Bound cost{};
    Cost child_chain{};
    Cost local_time{};
    bool changed{};
};

// A finished callee as its caller sees it. The weight counts each static
// call site once. expected multiplies every site by its block's estimated
// visits, all the way down, and is used for priority and reports only.
struct Child {
    Weight weight{};
    Cost expected{};
    // From entry to return, over whichever path control takes.
    Bound cost{};
};

// A count times a cost, stopping at the largest number.
[[nodiscard]] Cost many(const Cost cost,const Cost times) noexcept {
    constexpr Cost most=std::numeric_limits<Cost>::max();
    return times && cost>most/times?most:cost*times;
}

[[nodiscard]] llvm::Metadata* number(llvm::LLVMContext& context,const std::optional<Cost> value) {
    if (!value) return nullptr;
    return llvm::ConstantAsMetadata::get(llvm::ConstantInt::get(llvm::Type::getInt64Ty(context),*value));
}

// Which IR stages may move work. Priroda orders the machine code. In IR the
// parent proves aliases, takes bounds and demands, and sinks work to the
// only way out that needs it, but does not reorder: with "on" neither the
// windows nor the paths through branches move anything. Ordering them
// changed real instruction and cycle counts by about nothing, and LLVM's
// later passes mostly undo it. "reorder" turns both back on beside the
// sinking, as "on" did before; "windows" and "branches" turn on one alone.
// The machine stage has its own switch. Prices and demands are always
// taken, so that it sees the same inputs in every case.
struct Stages {
    bool windows{};
    bool branches{};
    bool sinking{};
};

[[nodiscard]] std::optional<Stages> stages() {
    const char* setting=std::getenv("STX_SHAPING");
    if (!setting) return std::nullopt;
    const std::string_view name(setting);
    if (name=="on") return Stages{false,false,true};
    if (name=="reorder") return Stages{true,true,true};
    if (name=="windows") return Stages{true,false,false};
    if (name=="branches") return Stages{false,true,false};
    if (name=="sinking") return Stages{false,false,true};
    if (name=="demands") return Stages{false,false,false};
    return std::nullopt;
}

// STX_REQUESTS: study measures where each load's address is known and how
// far it could go up; on moves each load that can go up across a block or a
// call (docs/requests.md). With study, or with on and STX_REQUESTS_TABLE
// set, one line per load goes to a table beside the counters.
enum class Asking { off, study, on };

[[nodiscard]] Asking asking() {
    const char* raw=std::getenv("STX_REQUESTS");
    const std::string_view name(raw?raw:"");
    if (name.empty() || name=="off") return Asking::off;
    if (name=="study") return Asking::study;
    if (name=="on") return Asking::on;
    llvm::report_fatal_error("unknown STX_REQUESTS: study or on");
}

[[nodiscard]] bool tabled(const Asking mode) {
    const char* raw=std::getenv("STX_REQUESTS_TABLE");
    return mode==Asking::study || (mode==Asking::on && raw && *raw);
}

struct Engine {
    explicit Engine(const Stages chosen) : active(chosen) {
        if (!active.windows) windows.hold();
    }
    const Stages active;
    Report report{};
    std::unique_ptr<llvm::MemoryBuffer> image{};
    std::optional<View> index{};
    unsigned metadata{};
    llvm::DenseMap<const Function*,Unit> identifiers{};
    llvm::DenseMap<const Function*,Weight> imports{};
    std::vector<Definition> functions{};
    std::vector<Weight> initial{};
    std::vector<Link> edges{};
    Network network{};
    Network cfg{};
    std::vector<Weight> paths{};
    llvm::DenseMap<const BasicBlock*,Unit> labels{};
    std::vector<Link> arcs{};
    std::vector<Op> ops{};
    std::vector<Passage> passages{};
    std::vector<Bound> services{};
    std::vector<BasicBlock*> blocks{};
    // Looked up by address and never iterated.
    Tails tails{};
    Windows windows{};
    Sinker sinker{};
    Lives lives{};
    std::optional<Proofs> proofs{};
    Folds folds{};
    Branches paths_beyond{};
    const Asking requesting{asking()};
    Requester requester{};
    std::unique_ptr<llvm::raw_fd_ostream> table{};

    [[nodiscard]] llvm::raw_ostream* requests_table() {
        if (!tabled(requesting)) return nullptr;
        if (table) return table.get();
        const char* directory=std::getenv("STX_SHAPE_STATS");
        if (!directory) llvm::report_fatal_error("missing bootstrap measurement directory");
        const std::string pattern=std::string(directory)+"/requests-%%%%%%%%%%%%%%%%.tsv";
        llvm::SmallString<256> target{};
        int fd=-1;
        if (llvm::sys::fs::createUniqueFile(pattern,fd,target)) llvm::report_fatal_error("cannot create request table");
        table=std::make_unique<llvm::raw_fd_ostream>(fd,true);
        return table.get();
    }

    // The upper cost of a callee solved before this function, if known.
    [[nodiscard]] std::optional<Cost> upper_of(const llvm::CallBase& call,const Index parent) const {
        const Function* target=call.getCalledFunction();
        if (!target) return std::nullopt;
        const llvm::DenseMap<const Function*,Unit>::const_iterator found=identifiers.find(target);
        if (found==identifiers.end()) return std::nullopt;
        const Unit id=(*found).second;
        if (network.component(id)<=parent) return std::nullopt;
        return functions[id.id].cost.upper;
    }

    void load() {
        const char* path=std::getenv("STX_NESTED");
        if (!path) llvm::report_fatal_error("missing nested-cost table");
        llvm::ErrorOr<std::unique_ptr<llvm::MemoryBuffer>> file=llvm::MemoryBuffer::getFile(
            path,false,false);
        if (!file) llvm::report_fatal_error("cannot read nested-cost table");
        image=std::move(*file);
        index.emplace((*image).getBuffer());
    }

    [[nodiscard]] std::optional<Weight> external(const Function& function) {
        const llvm::DenseMap<const Function*,Weight>::iterator cached=imports.find(&function);
        if (cached!=imports.end()) {
            const Weight known=(*cached).second;
            return known.depth?std::optional<Weight>(known):std::nullopt;
        }
        const std::optional<Weight> found=(*index).lookup(function.getName());
        imports.try_emplace(&function,found.value_or(Weight{0U,0U,0U,0U,opaque}));
        if (found) report.global_depth=std::max<Cost>(report.global_depth,(*found).depth);
        return found;
    }

    void call_graph(llvm::Module& module) {
        for (Function& function : module) {
            if (function.isDeclaration()) continue;
            if (functions.size()>=vertex_limit) llvm::report_fatal_error("module too large");
            const Unit id{static_cast<Index>(functions.size())};
            identifiers.try_emplace(&function,id);
            Definition def{&function};
            if (!function.hasLocalLinkage()) {
                if (const std::optional<Weight> seed=external(function)) {
                    def.boundary=*seed;
                    ++report.global_bodies;
                }
            }
            functions.push_back(def);
        }
        initial.resize(functions.size());
        for (Index i=0;i<functions.size();++i) {
            Function& body=*functions[i].body;
            Weight& price=initial[i];
            price.incoming=functions[i].boundary.incoming;
            for (BasicBlock& block : body) {
                ++report.blocks;
                for (Instruction& op : block) {
                    ++report.ir;
                    ++price.work;
                    const llvm::CallBase* call=llvm::dyn_cast<llvm::CallBase>(&op);
                    if (!call) continue;
                    const Function* target=(*call).getCalledFunction();
                    if (!target || (*target).isIntrinsic()) continue;
                    const llvm::DenseMap<const Function*,Unit>::iterator found=identifiers.find(target);
                    if (found==identifiers.end()) continue;
                    if (edges.size()>=edge_limit) llvm::report_fatal_error("module edges");
                    edges.push_back(Link{Unit{i},(*found).second});
                }
            }
            price.chain=price.work;
        }
        report.functions+=functions.size();
        network.build(static_cast<Index>(functions.size()),edges);
        const Summary data=network.propagate(initial);
        report.local_depth=data.depth;
        report.cyclic=data.cycles;
    }

    // External summaries come from the previous full object graph.
    // Recursive internal calls are open terms. They keep their position.
    [[nodiscard]] std::optional<Child> lookup(const Function& callee,const Index parent) {
        const llvm::DenseMap<const Function*,Unit>::iterator found=identifiers.find(&callee);
        if (found==identifiers.end()) {
            const std::optional<Weight> child=external(callee);
            if (!child) return std::nullopt;
            ++report.external_calls;
            // Object files carry no block frequencies and no paths.
            return Child{*child,(*child).work,at_least(0U)};
        }
        const Unit id=(*found).second;
        if (network.component(id)==parent) return std::nullopt;
        if (network.component(id)<parent) llvm::report_fatal_error("caller before child");
        const Definition& child=functions[id.id];
        ++report.nested_calls;
        report.shaped_children+=static_cast<Cost>(child.changed);
        return Child{child.revised,child.expected,child.cost};
    }

    void paths_in(Function& body) {
        labels.clear();
        arcs.clear();
        paths.clear();
        blocks.clear();
        Index number=0U;
        for (BasicBlock& block : body) {
            if (number>=vertex_limit) llvm::report_fatal_error("too many blocks");
            labels.try_emplace(&block,Unit{number});
            ++number;
            blocks.push_back(&block);
            const Cost local=block.size();
            paths.push_back(Weight{local,local,1U,0U,0U});
        }
        for (BasicBlock& block : body) {
            const Unit from=labels.lookup(&block);
            for (const BasicBlock* child : llvm::successors(&block)) {
                if (arcs.size()>=edge_limit) llvm::report_fatal_error("too many CFG links");
                const Unit to=labels.lookup(child);
                arcs.push_back(Link{from,to});
            }
        }
        cfg.build(number,arcs);
        const Summary data=cfg.propagate(paths);
        report.cfg_cycles+=data.cycles;
        report.cfg_depth=std::max<Cost>(report.cfg_depth,data.depth);
    }

    // The whole function as it stands, moved or not.
    void take_toll(const Function& body,const llvm::BlockFrequencyInfo& frequencies,Toll& total) {
        const stx_priroda::Budget limits=stx_priroda::budget(target());
        for (const BasicBlock& block : body) {
            Cost count=0U;
            Cost lost=0U;
            Cost widest=0U;
            stx_priroda::Pressure peak{};
            Index position=0U;
            lives.scan(block);
            for (const Instruction& op : block) {
                const stx_priroda::Pressure live=lives.before(position);
                peak.integer=std::max(peak.integer,live.integer);
                peak.vector=std::max(peak.vector,live.vector);
                const Cost evicted=across(op,position,lives,folds);
                lost+=evicted;
                widest=std::max(widest,evicted);
                count+=static_cast<Cost>(emits(op,folds));
                ++position;
            }
            const Cost calls=lost;
            const Cost beyond=Cost{std::max(peak.integer,limits.integer_values)-limits.integer_values}+
                              (std::max(peak.vector,limits.vector_values)-limits.vector_values);
            lost+=beyond;
            const Visits visit=visits_of(block,frequencies);
            Index unused=0U;
            add(total.instructions,scale(count*256U,visit),unused);
            add(total.evictions,scale(lost*256U,visit),unused);
            const std::optional<std::uint64_t> runs=frequencies.getBlockProfileCount(&block);
            if (!runs) continue;
            add(total.run_instructions,many(count,*runs),unused);
            add(total.run_evictions,many(lost,*runs),unused);
            add(total.run_calls,many(calls,*runs),unused);
            add(total.run_peaks,many(beyond,*runs),unused);
            add(total.run_widest,many(widest+beyond,*runs),unused);
        }
    }

    // Written on the terminator, which stays with the block's code through
    // LLVM's later block surgery. A missing number is an unknown one.
    void mark(BasicBlock& block,const Bound& leaving,const Bound& calls) {
        llvm::LLVMContext& context=block.getContext();
        const std::array<llvm::Metadata*,4> parts{number(context,leaving.lower),number(context,leaving.upper),
                                                  number(context,calls.lower),number(context,calls.upper)};
        (*block.getTerminator()).setMetadata(metadata,llvm::MDNode::get(context,parts));
    }

    [[nodiscard]] std::optional<Child> attach(Instruction& op,Op& item,Result& result,const Index parent,
                                              const Visits visits) {
        const llvm::CallBase* call=llvm::dyn_cast<llvm::CallBase>(&op);
        if (!call) return std::nullopt;
        const Function* target=(*call).getCalledFunction();
        if (target && (*target).isIntrinsic()) return std::nullopt;
        const std::optional<Child> child=target?lookup(*target,parent):std::nullopt;
        if (!child) {
            ++report.unknown_calls;
            item.kind=Kind::fixed;
            result.local.flags|=opaque;
            return std::nullopt;
        }
        // Use the full nested price in the enclosing summary. The estimate
        // of how often it runs is for priority, never a movement license.
        const Weight& weight=(*child).weight;
        inherit(result.local,weight);
        const Cost expected=scale((*child).expected,visits);
        // An estimate may saturate without a mark. Marks decide whether a
        // cost is bounded, and an estimate has no say in that.
        Index unused=0U;
        add(result.expected,expected,unused);
        add(report.nested_static,weight.work,unused);
        add(report.nested_expected,expected,unused);
        result.child_chain=std::max(result.child_chain,weight.chain);
        const Bound& cost=(*child).cost;
        report.bounded_calls+=static_cast<Cost>(cost.upper.has_value());
        if (item.kind!=Kind::call) return child;
        ++report.anchors;
        // One tick for the call itself, then the callee.
        const Index least=narrowed(cost.lower);
        const Index most=cost.upper?narrowed(*cost.upper):least;
        item.service=Service{Lane::ordinary,1U+least,std::max(most,least)-least,0U};
        item.bounded=cost.upper.has_value();
        return child;
    }

    // Known cost of an operation that keeps its place. Markers emit no code.
    [[nodiscard]] static Bound standing(const Instruction& op,const std::optional<Child>& child) {
        if (child) return across_drain(exactly(1U),(*child).cost);
        if (llvm::isa<llvm::PHINode>(op)) return exactly(0U);
        if (const llvm::IntrinsicInst* builtin=llvm::dyn_cast<llvm::IntrinsicInst>(&op)) {
            if ((*builtin).isAssumeLikeIntrinsic()) return exactly(0U);
        }
        const bool open=op.mayReadOrWriteMemory() || llvm::isa<llvm::CallBase>(op);
        return open?at_least(1U):exactly(1U);
    }

    // Everything after a use outside this block may or may not run. It adds
    // to the least only if the block it is in always follows this one. A
    // use not visited yet lies around a loop and has no known end.
    [[nodiscard]] Bound beyond(const Instruction& op,const Index segment,const llvm::PostDominatorTree& after,
                               bool& used) {
        Bound total{};
        const BasicBlock& block=*op.getParent();
        for (const llvm::User* user : op.users()) {
            const Instruction* reader=llvm::dyn_cast<Instruction>(user);
            if (!reader) continue;
            const Tails::const_iterator found=tails.find(reader);
            const bool here=(*reader).getParent()==&block;
            if (found==tails.end()) {
                total=wait_for_both(total,at_least(0U));
                used=true;
                continue;
            }
            const Tail& tail=(*found).second;
            if (here && tail.segment==segment) {
                // A folded reader hands on what its own readers want.
                if (!folds.has(*reader) || !tail.leaves) continue;
                used=true;
                total=wait_for_both(total,tail.outside);
                continue;
            }
            used=true;
            Bound cost=tail.cost;
            const bool always=here || (!llvm::isa<llvm::PHINode>(*reader) &&
                                       after.dominates((*reader).getParent(),&block));
            if (!always) cost.lower=0U;
            total=wait_for_both(total,cost);
        }
        return total;
    }

    // Children first: every block that can only come later is finished, so
    // the demand it makes on this one is a settled number.
    void order(const Index number,Result& result,const Index component,const llvm::DataLayout& layout,
               const bool skip,llvm::AAResults& aliases,const llvm::BlockFrequencyInfo& frequencies,
               const llvm::PostDominatorTree& after) {
        BasicBlock& block=*blocks[number];
        const Visits visit=visits(frequencies.getBlockFreq(&block).getFrequency(),
                                  frequencies.getEntryFreq().getFrequency());
        if (block.size()>stx_priroda::maximum_sites) llvm::report_fatal_error("IR block capacity");
        ops.clear();
        const bool local=!(skip || block.isEHPad());
        Bound calls{};
        bool called=false;
        Bound fixed{};
        Cost standing_ticks=0U;
        Cost slots=0U;
        services.clear();
        constexpr Cost width_limit=std::numeric_limits<Cost>::max()/16U;
        const Cost width=stx_priroda::budget(target()).issue;
        for (Instruction& op : block) {
            Op item=local?describe(op,layout,folds):Op{&op};
            const std::optional<Child> child=attach(op,item,result,component,visit);
            const bool stands=item.kind==Kind::fixed || item.kind==Kind::call;
            const Bound cost=item.kind==Kind::folded?exactly(0U):stands?standing(op,child):
                Bound{item.service.minimum,Cost{item.service.minimum}+item.service.padding};
            if (stands) {
                fixed=across_drain(fixed,cost);
                ++standing_ticks;
            }
            Index unused=0U;
            add(slots,static_cast<Cost>(cost.lower!=0U),unused);
            if (child) add(slots,std::min((*child).cost.lower,width_limit)*width,unused);
            if (llvm::isa<llvm::CallBase>(op) && stands && !llvm::isa<llvm::IntrinsicInst>(op)) {
                calls=called?wait_for_both(calls,cost):cost;
                called=true;
            }
            services.push_back(cost);
            ops.push_back(item);
        }
        // Backward, so that each reader in the block is priced before the
        // value it reads. Fixed operations and calls part the segments.
        Index segment=0U;
        Bound leaving{};
        for (std::size_t k=ops.size();k!=0U;--k) {
            Op& item=ops[k-1U];
            const bool stands=item.kind==Kind::fixed || item.kind==Kind::call;
            segment+=static_cast<Index>(stands);
            bool used=false;
            const Bound outside=beyond(*item.instruction,segment,after,used);
            Bound inside{};
            for (const llvm::User* user : (*item.instruction).users()) {
                const Instruction* reader=llvm::dyn_cast<Instruction>(user);
                if (!reader || (*reader).getParent()!=&block) continue;
                const Tails::const_iterator found=tails.find(reader);
                if (found!=tails.end() && (*found).second.segment==segment)
                    inside=wait_for_both(inside,(*found).second.cost);
            }
            if (used && !stands && item.kind!=Kind::folded) {
                item.service.demand=std::max(item.service.demand,ranked(outside));
                ++report.conditional_inputs;
                report.open_demands+=static_cast<Cost>(!outside.upper);
            }
            if (used && (*item.instruction).isUsedOutsideOfBlock(&block)) leaving=wait_for_both(leaving,outside);
            const Bound whole=across_drain(services[k-1U],wait_for_both(outside,inside));
            tails.try_emplace(item.instruction,Tail{whole,segment,outside,used});
            segment+=static_cast<Index>(stands);
        }
        static_cast<void>(windows.run(ops,Phase::anchors,aliases,lives,folds,visit,report.macro));
        const Exposure inner=windows.run(ops,Phase::stalls,aliases,lives,folds,visit,report.stall);
        const Cost elapsed=inner.fast+standing_ticks;
        add(result.local.work,elapsed,result.local.flags);
        add(result.local_time,elapsed,result.local.flags);
        Index unused=0U;
        add(result.expected,scale(elapsed,visit),unused);
        const Bound whole=across_drain(fixed,Bound{0U,inner.padded});
        passages[number]=Passage{slots,inner.capped?std::nullopt:whole.upper,
                                 llvm::isa<llvm::ReturnInst>(*block.getTerminator())};
        if (local) mark(block,leaving,calls);
    }

    [[nodiscard]] Result process(const Unit node,const Index component,const llvm::DataLayout& layout) {
        Definition& def=functions[node.id];
        Function& body=*def.body;
        Result result{};
        const Cost moves=report.macro.changed+report.stall.changed+report.sinking.sunk+report.paths.changed;
        const bool skip=body.hasFnAttribute(llvm::Attribute::OptimizeNone) ||
                        body.hasFnAttribute(llvm::Attribute::Naked);
        llvm::AAResults& aliases=(*proofs).aliases(body);
        folds.build(body,(*proofs).costs(body));
        report.folded+=folds.size();
        lives.build(body,folds);
        take_toll(body,(*proofs).frequencies(body),report.before);
        report.uncounted_lives+=static_cast<Cost>(!lives.known());
        if (!skip && requesting!=Asking::off) {
            const auto bound=[this,component](const llvm::CallBase& call) { return upper_of(call,component); };
            requester.run(body,*proofs,lives,folds,bound,requesting==Asking::on,requests_table(),report.requests);
            if (requesting==Asking::on) lives.build(body,folds);
        }
        if (!skip && active.sinking) sinker.run(body,layout,*proofs,windows,lives,folds,report.sinking);
        const llvm::BlockFrequencyInfo& frequencies=(*proofs).frequencies(body);
        const llvm::PostDominatorTree& after=(*proofs).followers(body);
        paths_in(body);
        report.reverse_context+=static_cast<Cost>(initial[node.id].incoming!=0U);
        passages.assign(blocks.size(),Passage{});
        tails.clear();
        for (Index k=cfg.size();k!=0U;--k) {
            const std::span<const Unit> group=cfg.members(k-1U);
            for (std::size_t j=group.size();j!=0U;--j)
                order(group[j-1U].id,result,component,layout,skip,aliases,frequencies,after);
        }
        result.cost=traverse(cfg,passages,stx_priroda::budget(target()).issue);
        report.bounded_functions+=static_cast<Cost>(result.cost.upper.has_value());
        if (!skip && active.branches) paths_beyond.run(body,layout,*proofs,tails,lives,folds,report.paths);
        // Counted again from the finished code, not from what was moved.
        lives.build(body,folds);
        take_toll(body,(*proofs).frequencies(body),report.after);
        (*proofs).retire(body);
        const Cost now=report.macro.changed+report.stall.changed+report.sinking.sunk+report.paths.changed;
        result.changed=now!=moves;
        report.scheduled+=static_cast<Cost>(result.changed);
        return result;
    }

    void solve(llvm::Module& module) {
        ++report.modules;
        metadata=module.getContext().getMDKindID("stx.ready");
        call_graph(module);
        const llvm::DataLayout& layout=module.getDataLayout();
        for (Index k=network.size();k!=0U;--k) {
            const Index id=k-1U;
            Weight price{};
            Cost local=0U;
            Cost child=0U;
            Cost expected=0U;
            Bound whole{};
            const std::span<const Unit> group=network.members(id);
            for (const Unit node : group) {
                const Result result=process(node,id,layout);
                functions[node.id].changed=result.changed;
                add(price.work,result.local.work,price.flags);
                Index unused=0U;
                add(expected,result.expected,unused);
                // Each block's own issue time contributes once, irrespective
                // of the number of calls it contains.
                add(local,result.local_time,price.flags);
                child=std::max(child,result.child_chain);
                whole=result.cost;
                price.flags|=result.local.flags;
                price.depth=std::max(price.depth,result.local.depth);
            }
            if (group.size()>1U) price.flags|=recursive;
            price.chain=local;
            add(price.chain,child,price.flags);
            for (const Unit node : group) {
                price.incoming=initial[node.id].incoming;
                functions[node.id].revised=price;
                functions[node.id].expected=expected;
                // How often a recursive group goes around is not known, and
                // a call from outside may enter it anywhere.
                functions[node.id].cost=group.size()>1U?at_least(0U):whole;
            }
        }
        if (llvm::verifyModule(module,&llvm::errs())) llvm::report_fatal_error("invalid shaped IR");
    }
};

thread_local std::unique_ptr<Engine> current{};
} // namespace

Scope::Scope() {
    const std::optional<Stages> chosen=stages();
    if (!chosen || current) return;
    current=std::make_unique<Engine>(*chosen);
    active_=true;
}

Scope::~Scope() {
    if (!active_) return;
    if ((*current).report.modules) deliver((*current).report);
    current.reset();
}

void reshape(llvm::Module& module,const llvm::TargetMachine& machine) {
    if (!current) return;
    try {
        if (!module.getTargetTriple().isAArch64()) llvm::report_fatal_error("wrong bootstrap target");
        (*current).load();
        (*current).proofs.emplace(machine);
        (*current).solve(module);
    } catch (const std::exception& error) {
        llvm::errs()<<"STX bootstrap: "<<error.what()<<'\n';
        llvm::report_fatal_error("IR shaping refused");
    }
}

} // namespace stx_boot

namespace stx_llvm {
using stx_boot::Cost;
using stx_boot::Index;

Demand later_of(const Demand& a,const Demand& b) noexcept {
    const stx_boot::Bound both=stx_boot::wait_for_both({a.least,a.most},{b.least,b.most});
    return Demand{both.lower,both.upper};
}

Downstream downstream(const llvm::Function& function,const llvm::MachineBasicBlock* block) noexcept {
    if (!stx_boot::current || !block || !(*stx_boot::current).metadata) return Downstream{};
    const llvm::BasicBlock* ir=(*block).getBasicBlock();
    if (!ir || (*ir).getParent()!=&function || !(*ir).getTerminator()) return Downstream{};
    const llvm::MDNode* data=(*(*ir).getTerminator()).getMetadata((*stx_boot::current).metadata);
    if (!data || (*data).getNumOperands()!=4U) return Downstream{};
    std::array<std::optional<Cost>,4> parts{};
    for (Index k=0U;k<parts.size();++k) {
        const llvm::ConstantInt* value=
            llvm::mdconst::dyn_extract_or_null<llvm::ConstantInt>((*data).getOperand(k));
        if (value) parts[k]=(*value).getZExtValue();
    }
    if (!parts[0U] || !parts[2U]) return Downstream{};
    return Downstream{Demand{*parts[0U],parts[1U]},Demand{*parts[2U],parts[3U]},true};
}

void report(const Outcome& outcome) noexcept {
    if (!stx_boot::current) return;
    stx_boot::Report& report=(*stx_boot::current).report;
    ++report.machine_regions;
    report.machine_nodes+=outcome.nodes;
    report.issued+=outcome.picks;
    report.decisions+=outcome.choices;
    report.departures+=outcome.departures;
    report.guided+=outcome.signals;
    report.open_signals+=outcome.open_signals;
    report.guided_regions+=static_cast<Cost>(outcome.signals!=0U);
    report.guided_decisions+=outcome.choices*static_cast<Cost>(outcome.signals!=0U);
    report.stable+=static_cast<Cost>(!outcome.priced);
    report.strays.regions+=static_cast<Cost>(outcome.strays!=0U);
    report.strays.picks+=outcome.strays;
    report.strays.abandoned+=static_cast<Cost>(outcome.abandoned);
    if (!outcome.priced) return;
    const stx_priroda::dispatch::Dates& made=outcome.final.finish;
    const stx_priroda::dispatch::Dates& old=outcome.decision.before.finish;
    report.final.minimum+=made.minimum;
    report.final.padded+=made.padded;
    report.strays.broke_rule+=static_cast<Cost>(outcome.broke_rule);
    if (outcome.nodes==1U) report.machine.note_single(old);
    else report.machine.note(outcome.decision);
}
} // namespace stx_llvm
