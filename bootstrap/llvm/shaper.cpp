#include "shaper.hpp"
#include "index.hpp"
#include <boundary.hpp>
#include <ready_bridge.hpp>
#include "branches.hpp"
#include "windows.hpp"
#include <llvm/CodeGen/MachineBasicBlock.h>
#include <llvm/IR/CFG.h>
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
#include <memory>
#include <utility>

namespace stx_boot {
namespace {
using llvm::BasicBlock;
using llvm::Function;
using llvm::Instruction;
using stx_llvm::Hints;

// Regions that LLVM's queue kept from following their route. Those that
// would have been refused against their incoming order are named.
struct Strays {
    Cost regions{};
    Cost picks{};
    Cost broke_rule{};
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
    Cost stable{};
    Metrics macro{};
    Metrics stall{};
    Sinking branches{};
    Paths paths{};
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
       <<",\"relieved\":"<<data.relieved<<",\"unbounded\":"<<data.unbounded
       <<",\"rejected_lower\":"<<data.rejected_lower<<",\"rejected_upper\":"<<data.rejected_upper
       <<",\"rejected_live\":"<<data.rejected_live<<",\"restored\":"<<data.restored
       <<",\"singles\":"<<data.singles;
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

void print(llvm::raw_ostream& out,const Paths& data) {
    const Ends& ends=data.ends;
    out<<"{\"paths\":"<<data.paths<<",\"blocks\":"<<data.blocks<<",\"passed_over\":"<<data.passed_over
       <<",\"sites\":"<<data.sites<<",\"exits\":"<<data.exits<<",\"exits_earlier\":"<<data.exits_earlier
       <<",\"changed\":"<<data.changed<<",\"risen\":"<<data.risen<<",\"risen_loads\":"<<data.risen_loads
       <<",\"settled\":"<<data.settled<<",\"held_loads\":"<<data.held_loads<<",\"held_stores\":"<<data.held_stores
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
       <<",\"capped\":"<<data.capped<<",\"gate\":";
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
       <<",\"stable\":"<<report.stable<<",\"conditions\":"<<report.branches.branches
       <<",\"sunk\":"<<report.branches.delayed<<",\"sunk_blocks\":"<<report.branches.blocks
       <<",\"sink\":";
    print(out,report.branches.gate);
    out<<",\"macro\":";
    print(out,report.macro);
    out<<",\"stall\":";
    print(out,report.stall);
    out<<",\"branches\":";
    print(out,report.paths);
    out<<",\"machine\":{\"gate\":";
    print(out,report.machine);
    print(out,"final",report.final);
    out<<",\"strayed_regions\":"<<report.strays.regions<<",\"strayed_picks\":"<<report.strays.picks
       <<",\"strayed_broke_rule\":"<<report.strays.broke_rule<<"}}\n";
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
    bool changed{};
};
struct Result {
    Weight local{};
    Cost expected{};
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
};

[[nodiscard]] Index compressed(const Cost cost) noexcept {
    const Index steps=static_cast<Index>(std::bit_width(cost));
    return steps;
}

struct Engine {
    Report report{};
    std::unique_ptr<llvm::MemoryBuffer> image{};
    std::optional<View> index{};
    unsigned metadata{};
    std::array<llvm::MDNode*,16> marks{};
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
    Windows windows{};
    Proofs proofs{};
    Branches paths_beyond{};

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
            // Object files carry no block frequencies.
            return Child{*child,(*child).work};
        }
        const Unit id=(*found).second;
        if (network.component(id)==parent) return std::nullopt;
        if (network.component(id)<parent) llvm::report_fatal_error("caller before child");
        const Definition& child=functions[id.id];
        ++report.nested_calls;
        report.shaped_children+=static_cast<Cost>(child.changed);
        return Child{child.revised,child.expected};
    }

    void paths_in(Function& body) {
        labels.clear();
        arcs.clear();
        paths.clear();
        Index number=0U;
        for (BasicBlock& block : body) {
            if (number>=vertex_limit) llvm::report_fatal_error("too many blocks");
            labels.try_emplace(&block,Unit{number});
            ++number;
            const Cost local=block.size();
            paths.push_back(Weight{local,local,1U,0U,0U});
        }
        if (number<2U) return;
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

    void mark(BasicBlock& block,const Hints hints) {
        const Index key=hints.delay+4U*hints.output;
        if (!key) return;
        if (key>=marks.size()) llvm::report_fatal_error("bad downstream hint");
        if (!marks[key]) {
            llvm::LLVMContext& context=block.getContext();
            llvm::IntegerType* type=llvm::Type::getInt32Ty(context);
            llvm::Constant* literal=llvm::ConstantInt::get(type,key);
            marks[key]=llvm::MDNode::get(context,llvm::ConstantAsMetadata::get(literal));
        }
        (*block.getTerminator()).setMetadata(metadata,marks[key]);
    }

    void attach(Instruction& op,Op& item,Result& result,const Index parent,const Visits visits) {
        const llvm::CallBase* call=llvm::dyn_cast<llvm::CallBase>(&op);
        if (!call) return;
        const Function* target=(*call).getCalledFunction();
        if (target && (*target).isIntrinsic()) return;
        const std::optional<Child> child=target?lookup(*target,parent):std::nullopt;
        if (!child) {
            ++report.unknown_calls;
            item.kind=Kind::fixed;
            result.local.flags|=opaque;
            return;
        }
        // Use the full nested price in the enclosing summary. Only the
        // priority receives a compressed delay, never a movement license.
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
        if (item.kind!=Kind::call) return;
        ++report.anchors;
        const Index service=std::max(1U,compressed(weight.chain));
        const Index demand=compressed((*child).expected);
        item.service=Service{Lane::ordinary,service,0U,demand};
        item.bounded=weight.flags==0U;
        item.hint=std::min(3U,1U+demand/8U);
    }

    [[nodiscard]] Result process(const Unit node,const Index component,const llvm::DataLayout& layout) {
        Definition& def=functions[node.id];
        Function& body=*def.body;
        Result result{};
        const Cost moves=report.macro.changed+report.stall.changed+report.branches.delayed+report.paths.changed;
        const bool skip=body.hasFnAttribute(llvm::Attribute::OptimizeNone) ||
                        body.hasFnAttribute(llvm::Attribute::Naked);
        llvm::AAResults& aliases=proofs.aliases(body);
        if (!skip) windows.sink(body,layout,aliases,report.branches);
        const llvm::BlockFrequencyInfo& frequencies=proofs.frequencies(body);
        paths_in(body);
        const Index incoming=initial[node.id].incoming;
        report.reverse_context+=static_cast<Cost>(incoming!=0U);
        Index number=0U;
        for (BasicBlock& block : body) {
            const Weight& path=paths[number++];
            const Visits visit=visits(frequencies.getBlockFreq(&block).getFrequency(),
                                      frequencies.getEntryFreq().getFrequency());
            if (block.size()>stx_priroda::maximum_sites) llvm::report_fatal_error("IR block capacity");
            ops.clear();
            Index boundary=0U;
            Cost fixed=0U;
            Instruction* terminator=block.getTerminator();
            const bool local=!(skip || block.isEHPad());
            for (Instruction& op : block) {
                Op item=local?describe(op,layout):Op{&op};
                attach(op,item,result,component,visit);
                boundary=std::max(boundary,item.hint);
                if (item.kind==Kind::fixed || item.kind==Kind::call) ++fixed;
                if (item.kind!=Kind::fixed) {
                    // The actual terminal use and successors' nested
                    // geometry supply live-out demand, without guessing a path.
                    for (const llvm::User* user : op.users()) {
                        const Instruction* use=llvm::dyn_cast<Instruction>(user);
                        if (!use) continue;
                        if (use==terminator || (*use).getParent()!=&block) {
                            const Index tail=1U+static_cast<Index>(path.depth>1U)+
                                             static_cast<Index>(incoming!=0U);
                            item.service.demand=std::max(item.service.demand,tail);
                            ++report.conditional_inputs;
                            break;
                        }
                    }
                }
                ops.push_back(item);
            }
            const Exposure outer=windows.run(ops,Phase::anchors,aliases,visit,report.macro);
            const Exposure inner=windows.run(ops,Phase::stalls,aliases,visit,report.stall);
            const Cost elapsed=inner.fast+fixed;
            add(result.local.work,elapsed,result.local.flags);
            add(result.local_time,elapsed,result.local.flags);
            Index unused=0U;
            add(result.expected,scale(elapsed,visit),unused);
            const bool delay=inner.padded>inner.fast || outer.padded>outer.fast;
            const Index tail=std::max(boundary,std::min(3U,inner.downstream));
            if (local) mark(block,Hints{static_cast<Index>(delay),tail});
        }
        if (!skip) paths_beyond.run(body,layout,proofs,report.paths);
        proofs.retire(body);
        const Cost after=report.macro.changed+report.stall.changed+report.branches.delayed+report.paths.changed;
        result.changed=after!=moves;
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
            }
        }
        if (llvm::verifyModule(module,&llvm::errs())) llvm::report_fatal_error("invalid shaped IR");
    }
};

thread_local std::unique_ptr<Engine> current{};
} // namespace

Scope::Scope() {
    const char* setting=std::getenv("STX_SHAPING");
    if (!setting || std::string_view(setting)!="on" || current) return;
    current=std::make_unique<Engine>();
    active_=true;
}

Scope::~Scope() {
    if (!active_) return;
    if ((*current).report.modules) deliver((*current).report);
    current.reset();
}

void reshape(llvm::Module& module) {
    if (!current) return;
    try {
        if (!module.getTargetTriple().isAArch64()) llvm::report_fatal_error("wrong bootstrap target");
        (*current).load();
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

Hints hints(const llvm::Function& function,const llvm::MachineBasicBlock* block) noexcept {
    if (!stx_boot::current || !block || !(*stx_boot::current).metadata) return Hints{};
    const llvm::BasicBlock* ir=(*block).getBasicBlock();
    if (!ir || (*ir).getParent()!=&function || !(*ir).getTerminator()) return Hints{};
    const llvm::MDNode* data=(*(*ir).getTerminator()).getMetadata((*stx_boot::current).metadata);
    if (!data || (*data).getNumOperands()!=1U) return Hints{};
    const llvm::ConstantInt* value=llvm::mdconst::dyn_extract<llvm::ConstantInt>((*data).getOperand(0U));
    if (!value) return Hints{};
    const Index mask=static_cast<Index>((*value).getLimitedValue(15U));
    return Hints{mask%4U,mask/4U};
}

bool settled(const llvm::MachineBasicBlock& block) noexcept {
    const llvm::BasicBlock* ir=block.getBasicBlock();
    if (!stx_boot::current || !ir || !(*ir).getTerminator()) return false;
    const bool marked=(*(*ir).getTerminator()).hasMetadata("stx.settled");
    return marked;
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
    report.guided_regions+=static_cast<Cost>(outcome.signals!=0U);
    report.guided_decisions+=outcome.choices*static_cast<Cost>(outcome.signals!=0U);
    report.stable+=static_cast<Cost>(!outcome.priced);
    report.strays.regions+=static_cast<Cost>(outcome.strays!=0U);
    report.strays.picks+=outcome.strays;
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
