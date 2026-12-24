#include <stx_priroda/program.hpp>
#include <algorithm>
#include <limits>
#include <stdexcept>
#include <utility>

namespace stx_priroda {
namespace {
constexpr Count function_limit = 262144;
constexpr Tick price_limit = std::numeric_limits<std::int64_t>::max();

[[nodiscard]] Count bucket(const Tape& tape) noexcept {
    Tick code=tape.parameters.size();
    for (const Bank bank : tape.parameters) code=code*17U+static_cast<unsigned>(bank);
    for (const Operation& op : tape.code) {
        code=code*67U+static_cast<unsigned>(op.kind)*4U+static_cast<unsigned>(op.bank);
        code=code*131U+op.charge;
        code=code*257U+op.inputs_end;
    }
    for (const Value input : tape.operands) code=code*257U+input.id;
    for (const Value output : tape.exports) code=code*257U+output.id;
    const Tick mixed=code*11400714819323198485ULL;
    const Count index=static_cast<Count>(mixed>>52U);
    return index;
}

[[nodiscard]] bool equal_tape(const Tape& a, const Tape& b) noexcept {
    if (a.code.size()!=b.code.size() || a.parameters!=b.parameters || a.operands.size()!=b.operands.size() ||
        a.exports.size()!=b.exports.size()) return false;
    for (std::size_t i=0;i<a.code.size();++i) {
        const Operation& x=a.code[i];
        const Operation& y=b.code[i];
        if (x.kind!=y.kind || x.bank!=y.bank || x.charge!=y.charge || x.inputs_end!=y.inputs_end) return false;
    }
    for (std::size_t i=0;i<a.operands.size();++i) {
        if (a.operands[i].id!=b.operands[i].id) return false;
    }
    for (std::size_t i=0;i<a.exports.size();++i) {
        if (a.exports[i].id!=b.exports[i].id) return false;
    }
    return true;
}

void increase(Tick& total, const Tick amount) {
    if (amount > price_limit - total) throw std::overflow_error("expanded time overflow");
    total += amount;
}

void increase(Count& total, const Count amount) {
    if (amount > std::numeric_limits<Count>::max() - total) throw std::overflow_error("expanded count overflow");
    total += amount;
}

void accumulate_work(Work& target, const Work& source) {
    increase(target.transform,source.transform);
    increase(target.transport,source.transport);
    increase(target.call,source.call);
    increase(target.decision,source.decision);
    increase(target.opaque,source.opaque);
    increase(target.unknown_calls,source.unknown_calls);
    increase(target.calls,source.calls);
    increase(target.loads,source.loads);
    increase(target.stores,source.stores);
}

[[nodiscard]] Bank bank_of(const Tape& tape, const Value id) {
    if (id.id < tape.parameters.size()) return tape.parameters[id.id];
    const Bank result = tape.code.at(id.id - tape.parameters.size()).bank;
    return result;
}
}

Program::Program(const Architecture architecture) : architecture_(architecture) {}

Program::Program(Program&& other) noexcept {
    *this = std::move(other);
}

Program& Program::operator=(Program&& other) noexcept {
    if (this != &other) {
        bodies_ = std::move(other.bodies_);
        multiplicity_ = std::move(other.multiplicity_);
        architecture_ = other.architecture_;
        root_ = other.root_;
        sites_ = other.sites_;
        operands_ = other.operands_;
        parameters_ = other.parameters_;
        shapes_ = other.shapes_;
        dictionary_ = other.dictionary_;
        other.bodies_.clear();
        other.multiplicity_.clear();
        other.root_ = Function{};
        other.sites_ = 0U;
        other.operands_ = 0U;
        other.parameters_ = 0U;
        other.shapes_ = 0U;
        other.dictionary_.fill(0U);
    }
    return *this;
}

Function Program::add(const Contract contract, Tape tape, const std::span<const Binding> bindings) {
    if (contract.identity == 0U || (contract.effects != Effects::ordered && contract.effects != Effects::independent))
        throw std::invalid_argument("missing contract");
    if (bodies_.size() >= function_limit || tape.code.size() > maximum_sites-sites_ ||
        tape.operands.size() > maximum_operands-operands_ || bindings.size() > tape.code.size() ||
        tape.parameters.size() > maximum_sites-parameters_ || tape.exports.size() > 1U) {
        throw std::length_error("body or aggregate capacity");
    }
    if (contract.result != Bank::none) {
        if (tape.exports.size()!=1U || bank_of(tape,tape.exports[0]) != contract.result)
            throw std::invalid_argument("return contract");
    } else if (!tape.exports.empty()) {
        throw std::invalid_argument("unexpected result");
    }
    Body node{};
    node.contract = contract;
    node.references.assign(bindings.begin(),bindings.end());
    node.cost.invocations = 1U;
    Tick child_cost = 0;
    Count next = 0;
    for (const Binding link : bindings) {
        const Count site = link.call.index;
        if (site < next || site >= tape.code.size() || link.callee.index >= bodies_.size())
            throw std::invalid_argument("expected unique ordered bindings and prior callees");
        next = site+1U;
        Operation& op = tape.code[site];
        const Body& child = bodies_[link.callee.index];
        const Tape& arguments=trace(link.callee);
        if ((op.kind != Kind::call && op.kind != Kind::fixed_call && op.kind != Kind::ordered_call) ||
            (op.kind == Kind::call && child.contract.effects != Effects::independent) ||
            op.bank != child.contract.result) throw std::invalid_argument("call contract");
        const Count first = site == 0U ? 0U : tape.code[site-1U].inputs_end;
        if (first > op.inputs_end || op.inputs_end > tape.operands.size() ||
            op.inputs_end-first != arguments.parameters.size()) throw std::invalid_argument("call arity");
        for (Count i = first; i < op.inputs_end; ++i) {
            if (tape.operands[i].id != constant.id &&
                bank_of(tape,tape.operands[i]) != arguments.parameters[i-first])
                throw std::invalid_argument("argument contract");
        }
        increase(op.charge,child.cost.local.finish);
        increase(child_cost,child.cost.local.finish);
        increase(node.cost.invocations,child.cost.invocations);
        accumulate_work(node.cost.expanded,child.cost.expanded);
    }
    const Function id{static_cast<Count>(bodies_.size())};
    const Count key=bucket(tape);
    const Count previous=dictionary_[key];
    const Count sites=static_cast<Count>(tape.code.size());
    const Count operands=static_cast<Count>(tape.operands.size());
    const Count parameters=static_cast<Count>(tape.parameters.size());
    const bool hit=previous!=0U && equal_tape(tape,trace(Function{previous-1U}));
    if (hit) {
        node.representative=Function{previous-1U};
        node.cost.local=bodies_[previous-1U].cost.local;
        node.cost.local.site_visits=0;
        node.cost.local.encoded_bytes=0;
    } else {
        node.representative=id;
        node.code=std::make_unique<Encoder>(tape,architecture_);
        node.cost.local=(*node.code).summary();
        node.original=std::make_unique<Tape>(std::move(tape));
    }
    Work work = node.cost.local.work;
    work.call -= child_cost;
    accumulate_work(node.cost.expanded,work);
    bodies_.push_back(std::move(node));
    if (!hit) {
        dictionary_[key]=id.index+1U;
        ++shapes_;
    }
    sites_+=sites;
    operands_+=operands;
    parameters_+=parameters;
    return id;
}

void Program::select(const Function root) {
    if (root.index >= bodies_.size()) throw std::out_of_range("root");
    std::vector<Tick> weight(static_cast<std::size_t>(root.index)+1U,0U);
    weight[root.index] = 1U;
    for (Count n=root.index+1U; n>0U; --n) {
        const Count i=n-1U;
        if (weight[i]==0U) continue;
        for (const Binding edge : bodies_[i].references) increase(weight[edge.callee.index],weight[i]);
    }
    multiplicity_.swap(weight);
    root_=root;
}

FunctionCost Program::cost(const Function target) const {
    const FunctionCost result = bodies_.at(target.index).cost;
    return result;
}

Tick Program::visits(const Function target) const {
    if (target.index >= bodies_.size() || multiplicity_.empty()) throw std::out_of_range("unselected function");
    if (target.index >= multiplicity_.size()) return 0U;
    return multiplicity_[target.index];
}

Quote Program::scale(const Function target, const Quote local) const noexcept {
    if (const Refusal* error=std::get_if<Refusal>(&local)) return *error;
    if (target.index >= multiplicity_.size() || multiplicity_[target.index]==0U) return Refusal::range;
    const Tick weight=multiplicity_[target.index];
    const Tick current=bodies_[root_.index].cost.local.finish;
    const std::int64_t delta=std::get<Price>(local).delta;
    const Tick magnitude=static_cast<Tick>(delta<0 ? -delta : delta);
    const Tick space=delta<0 ? current : price_limit-current;
    if (magnitude>space/weight) return Refusal::invalid_charge;
    const Tick total=weight*magnitude;
    const Tick updated=delta<0 ? current-total : current+total;
    const std::int64_t difference=static_cast<std::int64_t>(updated)-static_cast<std::int64_t>(current);
    return Price{updated,difference};
}

Quote Program::move(const Function target, const Site anchor, const Gap destination) const noexcept {
    if (target.index >= bodies_.size()) return Refusal::range;
    const Quote local=body(target).move(anchor,destination);
    return scale(target,local);
}

Quote Program::extend(const Function target, const Site site, const Tick extra) const noexcept {
    if (target.index >= bodies_.size()) return Refusal::range;
    const Quote local=body(target).extend(site,extra);
    return scale(target,local);
}

Quote Program::substitute(const Function target, const Function candidate) const noexcept {
    return substitute(target,*this,candidate);
}

Quote Program::substitute(const Function target, const Program& revisions, const Function candidate) const noexcept {
    if (target.index>=bodies_.size() || candidate.index>=revisions.bodies_.size()) return Refusal::range;
    const Body& original=bodies_[target.index];
    const Body& revised=revisions.bodies_[candidate.index];
    if (architecture_!=revisions.architecture_) return Refusal::incompatible;
    // High-bit identities come from a single LLVM module. Matching ordinals
    // from two compilations cannot establish a substitution contract.
    if (this!=&revisions && (original.contract.identity & (Tick{1}<<63U))!=0U)
        return Refusal::incompatible;
    if ((this!=&revisions || target.index!=candidate.index) &&
        (original.cost.expanded.unknown_calls!=0U || revised.cost.expanded.unknown_calls!=0U))
        return Refusal::incompatible;
    if (original.contract.identity!=revised.contract.identity ||
        trace(target).parameters!=revisions.trace(candidate).parameters ||
        original.contract.effects!=revised.contract.effects || original.contract.result!=revised.contract.result)
        return Refusal::incompatible;
    const Tick replacement=revised.cost.local.finish;
    const std::int64_t difference=static_cast<std::int64_t>(replacement)-
                                  static_cast<std::int64_t>(original.cost.local.finish);
    return scale(target,Price{replacement,difference});
}
Quote Program::retime(const Function target, const Site site, const Tick duration) const noexcept {
    if (target.index >= bodies_.size()) return Refusal::range;
    const Quote local=body(target).retime(site,duration);
    return scale(target,local);
}

Quote Program::edge(const Function target, const Site from, const Site to, const Tick extra) const noexcept {
    if (target.index >= bodies_.size()) return Refusal::range;
    if (extra!=0U && bodies_[target.index].cost.expanded.unknown_calls!=0U &&
        !body(target).same_piece(from,to)) return Refusal::incompatible;
    const Quote local=body(target).edge(from,to,extra);
    return scale(target,local);
}

Quote Program::split(const Function target, const Gap gap, const Tick duration) const noexcept {
    if (target.index >= bodies_.size()) return Refusal::range;
    const Quote local=body(target).split(gap,duration);
    return scale(target,local);
}

Quote Program::replace_piece(const Function target, const Gap gap, const Tick duration) const noexcept {
    if (target.index >= bodies_.size()) return Refusal::range;
    const Quote local=body(target).replace_piece(gap,duration);
    return scale(target,local);
}

const Encoder& Program::body(const Function target) const & {
    const Body& record = bodies_.at(target.index);
    return *bodies_[record.representative.index].code;
}

const Tape& Program::trace(const Function target) const & {
    const Body& record=bodies_.at(target.index);
    return *bodies_[record.representative.index].original;
}

Function Program::representative(const Function target) const {
    return bodies_.at(target.index).representative;
}

std::span<const Binding> Program::bindings(const Function target) const & {
    const Body& node=bodies_.at(target.index);
    const std::span<const Binding> links(node.references);
    return links;
}

Contract Program::contract(const Function target) const {
    const Contract value=bodies_.at(target.index).contract;
    return value;
}

Count Program::size() const noexcept {
    const Count count = static_cast<Count>(bodies_.size());
    return count;
}
} // namespace stx_priroda
