#include <stx_priroda/encoder.hpp>
#include <algorithm>
#include <array>
#include <bit>
#include <functional>
#include <limits>
#include <stdexcept>

namespace stx_priroda {
namespace {
constexpr Count block_size = 32U;

[[nodiscard]] bool boundary(const Kind kind) noexcept {
    const bool split = kind == Kind::call || kind == Kind::fixed_call ||
                       kind == Kind::opaque || kind == Kind::cut ||
                       kind == Kind::ordered_call || kind == Kind::external_call;
    return split;
}
[[nodiscard]] bool wall(const Kind kind) noexcept {
    const bool locked = kind == Kind::opaque || kind == Kind::fixed_call || kind == Kind::branch ||
                        kind == Kind::ordered_call || kind == Kind::external_call;
    return locked;
}
[[nodiscard]] bool movable(const Kind kind) noexcept {
    const bool answer = kind == Kind::cut || kind == Kind::call ||
                        kind == Kind::ordered_call || kind == Kind::external_call;
    return answer;
}

[[nodiscard]] bool ordered(const Kind kind) noexcept {
    const bool answer = kind == Kind::ordered_call || kind == Kind::external_call;
    return answer;
}

[[nodiscard]] bool effect_boundary(const Kind kind) noexcept {
    // An ordered invocation may cross only independent arithmetic. Its
    // unknown body term cancels only if the invocation itself is preserved.
    const bool answer = kind != Kind::compute && kind != Kind::multiply && kind != Kind::decision;
    return answer;
}

void charge(const Operation& op, Work& work) {
    switch (op.kind) {
    case Kind::compute:
    case Kind::multiply:
    case Kind::divide:
        work.transform += op.charge;
        break;
    case Kind::load:
    case Kind::store:
        work.transport += op.charge;
        if (op.kind == Kind::load) ++work.loads;
        else ++work.stores;
        break;
    case Kind::decision:
    case Kind::branch:
        work.decision += op.charge;
        break;
    case Kind::call:
    case Kind::fixed_call:
    case Kind::ordered_call:
        work.call += op.charge;
        ++work.calls;
        break;
    case Kind::opaque:
    case Kind::external_call:
        work.opaque += op.charge;
        ++work.unknown_calls;
        break;
    case Kind::cut:
    case Kind::marker:
        if (op.charge != 0U) throw std::invalid_argument("nonzero structural marker");
        break;
    default:
        throw std::invalid_argument("unknown operation");
    }
}

[[nodiscard]] Count begin_inputs(const Tape& tape, const Count i) noexcept {
    if (i == 0U) return 0U;
    return tape.code[i - 1U].inputs_end;
}

struct Key {
    Tick time{};
    Wait why{Wait::none};
    Count operand{constant.id};
    void await_until(const Tick value, const Wait source) noexcept {
        if (time < value) {
            time = value;
            why = source;
        }
    }
};

template<unsigned Width> struct Queue {
    std::array<Tick, Width> slots{};
    Count first{};
    void insert(const Tick next) noexcept {
        slots[first] = next;
        first = (first + 1U) % Width;
    }
};

template<unsigned Width, unsigned Memory> struct Resources {
    Queue<Width> issue{};
    Queue<Memory> memory{};
    Tick order{};
    Tick gate{};
    Tick store{};
    Tick any_memory{};
    Tick heavy{};
};

struct Scratch {
    std::vector<Tick> ready{};
    std::vector<Tick> demand{};
};

struct Window {
    Count begin{};
    Count end{};
    Count erased{};
};

// The queue is the ordered stream's reservation history. The forward sweep
// uses the preceding W starts. The dual uses the next W starts in reverse.
// In both directions instructions outside the window are already retired.
template<unsigned Width, unsigned Memory, typename Output>
[[nodiscard]] Tick forward(const Tape& tape, const Window area, Scratch& temp, Output& output) {
    Resources<Width,Memory> state{};
    const Count args = static_cast<Count>(tape.parameters.size());
    Tick completion = 0;
    for (Count i = area.begin; i < area.end; ++i) {
        if (i == area.erased) {
            output.gap_advance(i,completion);
            continue;
        }
        const Operation& op = tape.code[i];
        const bool issue = op.kind != Kind::marker;
        const bool memory = op.kind == Kind::load || op.kind == Kind::store;
        const bool heavy = op.kind == Kind::multiply || op.kind == Kind::divide;
        Key start{state.order, Wait::none};
        if (issue) start.await_until(state.issue.slots[state.issue.first],Wait::issue);
        if (memory) {
            start.await_until(state.memory.slots[state.memory.first],Wait::memory_port);
            start.await_until(state.store,Wait::memory_order);
            if (op.kind == Kind::store) start.await_until(state.any_memory,Wait::memory_order);
        }
        if (heavy) start.await_until(state.heavy,Wait::heavy_unit);
        start.await_until(state.gate,Wait::control);
        for (Count j = begin_inputs(tape,i); j < op.inputs_end; ++j) {
            const Count id = tape.operands[j].id;
            if (id != constant.id && id >= args + area.begin && id - args != area.erased) {
                const Tick available=temp.ready[id - args];
                if (available>start.time) {
                    start.time=available;
                    start.why=Wait::operand;
                    start.operand=id-args;
                }
            }
        }
        const Tick end = start.time + op.charge;
        const Tick elapsed = start.time - state.order;
        state.order = start.time;
        if (issue) state.issue.insert(start.time + 1U);
        if (memory) {
            state.memory.insert(start.time + 1U);
            state.any_memory = std::max(end,state.any_memory);
            if (op.kind == Kind::store) state.store = std::max(end,start.time + 1U);
        }
        if (heavy) state.heavy = start.time + 1U;
        if (op.kind == Kind::branch) state.gate = end;
        completion = std::max(completion,end);
        temp.ready[i] = end;
        temp.demand[i] = 0U;
        output.event(i,start,end,elapsed,completion);
        output.gap_advance(i,completion);
    }
    return completion;
}

template<unsigned Width, unsigned Memory, typename Output>
void backward(const Tape& tape, const Window area, Scratch& temp, Output& output) {
    Resources<Width,Memory> state{};
    const Count args = static_cast<Count>(tape.parameters.size());
    for (Count k = area.end; k > area.begin; --k) {
        const Count i = k - 1U;
        if (i == area.erased) {
            output.gap_recede(i,state.order);
            continue;
        }
        const Operation& op = tape.code[i];
        const bool issue = op.kind != Kind::marker;
        const bool memory = op.kind == Kind::load || op.kind == Kind::store;
        const bool heavy = op.kind == Kind::multiply || op.kind == Kind::divide;
        Tick completion = temp.demand[i];
        if (op.kind == Kind::branch) completion = std::max(completion,state.order);
        if (op.kind == Kind::store) completion = std::max(completion,state.any_memory);
        if (op.kind == Kind::load) completion = std::max(completion,state.store);
        Tick start = std::max(completion + op.charge,state.order);
        if (issue) start = std::max(start,state.issue.slots[state.issue.first]);
        if (memory) start = std::max(start,state.memory.slots[state.memory.first]);
        if (heavy) start = std::max(start,state.heavy);
        if (op.kind == Kind::store && state.any_memory != 0U) {
            start = std::max(start,state.any_memory + 1U);
        }
        for (Count j = begin_inputs(tape,i); j < op.inputs_end; ++j) {
            const Count id = tape.operands[j].id;
            if (id != constant.id && id >= args + area.begin && id - args != area.erased) {
                Tick& demand = temp.demand[id - args];
                demand = std::max(demand,start);
            }
        }
        if (issue) state.issue.insert(start + 1U);
        if (memory) {
            state.memory.insert(start + 1U);
            state.any_memory = start;
            if (op.kind == Kind::store) state.store = start;
        }
        if (heavy) state.heavy = start + 1U;
        state.order = start;
        output.tail(i,start,completion);
        output.gap_recede(i,start);
    }
}

struct Life {
    Count first{std::numeric_limits<Count>::max()};
    Count last{};
    Count previous{};
    Bank bank{};
    void read(const Count gap) noexcept {
        if (last == gap) return;
        previous = last;
        last = gap;
        first = std::min(first,gap);
    }
};

[[nodiscard]] Count& counter(Pressure& pressure, const Bank bank) {
    switch (bank) {
    case Bank::integer: return pressure.integer;
    case Bank::vector: return pressure.vector;
    case Bank::unknown: return pressure.unresolved;
    default: throw std::invalid_argument("wrong register bank");
    }
}

[[nodiscard]] Pressure maximum_of(const Pressure a, const Pressure b) noexcept {
    const Pressure result{std::max(a.integer,b.integer),std::max(a.vector,b.vector),
                          std::max(a.unresolved,b.unresolved)};
    return result;
}

[[nodiscard]] Pressure corrected(Pressure original, const Bank output, const Pressure counts, const bool earlier) {
    if (earlier) {
        if (output != Bank::none) ++counter(original,output);
        original.integer -= counts.integer;
        original.vector -= counts.vector;
        original.unresolved -= counts.unresolved;
    } else {
        original.integer += counts.integer;
        original.vector += counts.vector;
        original.unresolved += counts.unresolved;
        if (output != Bank::none) --counter(original,output);
    }
    return original;
}

} // namespace

Budget budget(const Architecture architecture) {
    switch (architecture) {
    case Architecture::arm64: return Budget{8,8,2,1};
    case Architecture::x86_64: return Budget{6,4,4,2};
    // Of 31 integer registers the platform, frame and link registers are
    // spoken for. On x86-64 it is the stack and frame pointers of 16.
    case Architecture::arm64_line: return Budget{28,32,1,1};
    case Architecture::x86_64_line: return Budget{14,16,1,1};
    default: throw std::invalid_argument("unknown architecture");
    }
}

Value Tape::append(const Kind kind, const Bank result, const Tick duration, const std::span<const Value> inputs) {
    if (code.size() >= maximum_sites || parameters.size() > maximum_sites ||
        operands.size() > maximum_operands || inputs.size() > maximum_operands - operands.size()) {
        throw std::length_error("tape capacity");
    }
    if (kind > Kind::external_call || result > Bank::unknown)
        throw std::invalid_argument("unknown operation or bank");
    if (duration > maximum_charge) throw std::invalid_argument("charge exceeds limit");
    const Count id = static_cast<Count>(parameters.size()+code.size());
    for (const Value value : inputs) {
        if (value.id != constant.id && value.id >= id) throw std::invalid_argument("noncausal operand");
    }
    // A caller may be copying from the existing operand buffer. Stage the
    // source range before extending either vector in that case.
    const std::size_t prior = operands.size();
    const std::less<const Value*> precedes{};
    if (!inputs.empty() && !operands.empty() && !precedes(inputs.data(),operands.data()) &&
        precedes(inputs.data(),operands.data()+prior)) {
        const std::vector<Value> saved(inputs.begin(),inputs.end());
        operands.insert(operands.end(),saved.begin(),saved.end());
    } else if (!inputs.empty()) {
        operands.insert(operands.end(),inputs.begin(),inputs.end());
    }
    try {
        code.push_back(Operation{kind,result,static_cast<Count>(operands.size()),duration});
    } catch (...) {
        operands.resize(prior);
        throw;
    }
    return Value{id};
}

Encoder::Encoder(const Tape& tape, const Architecture architecture) {
    const Budget limits = budget(architecture);
    const std::size_t size = tape.code.size();
    if (size > maximum_sites || tape.parameters.size() > maximum_sites ||
        tape.operands.size() > maximum_operands || tape.exports.size() > maximum_operands) {
        throw std::length_error("trace exceeds limits");
    }
    aggregate_.sites = static_cast<Count>(size);
    for (const Bank bank : tape.parameters) {
        if (bank > Bank::unknown) throw std::invalid_argument("unknown parameter bank");
    }
    Count offset = 0;
    for (const Operation& op : tape.code) {
        if (op.bank > Bank::unknown) throw std::invalid_argument("unknown operation bank");
        if (op.inputs_end < offset || op.inputs_end > tape.operands.size() || op.charge > maximum_charge)
            throw std::invalid_argument("invalid operation");
        if (op.kind != Kind::marker && op.kind != Kind::cut && op.charge == 0)
            throw std::invalid_argument("zero duration");
        charge(op,aggregate_.work);
        if (boundary(op.kind)) ++aggregate_.anchors;
        offset = op.inputs_end;
    }
    if (offset != tape.operands.size()) throw std::invalid_argument("unbound operands");
    timeline_.resize(size);
    cuts_.resize(size+1);
    pressure_.resize(size+1U);
    pieces_.reserve(static_cast<std::size_t>(aggregate_.anchors)+1U);
    Piece current{};
    for (Count i = 0; i < size; ++i) {
        if (boundary(tape.code[i].kind)) {
            current.end = i;
            current.movable = movable(tape.code[i].kind);
            pieces_.push_back(current);
            current = Piece{};
            current.begin = i+1U;
        }
        cuts_[i].piece = static_cast<Count>(pieces_.size()) - static_cast<Count>(boundary(tape.code[i].kind));
    }
    current.end = static_cast<Count>(size);
    pieces_.push_back(current);
    cuts_.back().piece = static_cast<Count>(pieces_.size()-1U);
    encode_lifetimes(tape);
    encode_times(tape,limits);
    encode_bypasses(tape,limits);
    account_storage();
}

void Encoder::account_storage() noexcept {
    aggregate_.encoded_bytes = timeline_.capacity()*sizeof(Moment) + cuts_.capacity()*sizeof(Cut) +
        (pressure_.capacity()+maxima_.capacity())*sizeof(Pressure) + pieces_.capacity()*sizeof(Piece) +
        changes_.capacity()*sizeof(Change);
}

void Encoder::encode_times(const Tape& tape, const Budget machine) {
    struct Original {
        Summary& summary;
        std::vector<Cut>& cuts;
        std::vector<Moment>& timeline;
        Tick base{};
        Tick pace{};
        void gap_advance(const Count i, const Tick value) { cuts[i+1U].prefix = value; }
        void gap_recede(const Count i, const Tick value) { cuts[i].suffix = value; }
        void tail(const Count i, const Tick value, const Tick after) {
            timeline[i].tail = value;
            timeline[i].after_result = after;
        }
        void event(const Count i, const Key start, const Tick end, const Tick wait, const Tick done) {
            Moment& item = timeline[i];
            item.start = base + start.time;
            item.finish = base + end;
            item.completion = base + done;
            item.cause = start.why;
            item.operand_source = start.operand;
            item.wait = wait;
            if (end != start.time) ++pace;
            item.balance = static_cast<std::int64_t>(pace) - static_cast<std::int64_t>(item.completion);
            summary.exposed_wait += wait;
            switch (start.why) {
            case Wait::operand: summary.exposed_operands += wait; break;
            case Wait::control: summary.exposed_control += wait; break;
            case Wait::memory_order: summary.exposed_transport += wait; break;
            case Wait::issue:
            case Wait::memory_port:
            case Wait::heavy_unit: summary.exposed_capacity += wait; break;
            default: break;
            }
        }
    };
    struct Joined {
        std::vector<Cut>& cuts;
        Count erased{};
        void gap_advance(const Count i, const Tick value) {
            if (i >= erased) cuts[i+1U].left_join = value;
        }
        void gap_recede(const Count i, const Tick value) {
            if (i <= erased) cuts[i].right_join = value;
        }
        void tail(Count,Tick,Tick) {}
        void event(Count,Key,Tick,Tick,Tick) {}
    };
    Scratch temp{};
    temp.ready.resize(tape.code.size());
    temp.demand.resize(tape.code.size());
    Original original{aggregate_,cuts_,timeline_};
    for (Piece& piece : pieces_) {
        const Window area{piece.begin,piece.end,aggregate_.sites};
        if (machine.issue == 2U) {
            piece.cost = forward<2,1>(tape,area,temp,original);
            backward<2,1>(tape,area,temp,original);
        } else if (machine.issue == 1U) {
            piece.cost = forward<1,1>(tape,area,temp,original);
            backward<1,1>(tape,area,temp,original);
        } else {
            piece.cost = forward<4,2>(tape,area,temp,original);
            backward<4,2>(tape,area,temp,original);
        }
        aggregate_.site_visits += 2U*(piece.end-piece.begin);
        if (cuts_[piece.begin].suffix != piece.cost) throw std::logic_error("inconsistent sweep");
        original.base += piece.cost;
        if (piece.end == aggregate_.sites) break;
        const Tick duration = tape.code[piece.end].charge;
        Moment& call = timeline_[piece.end];
        call.start = original.base;
        if (piece.begin!=piece.end) {
            call.wait=call.start-timeline_[piece.end-1U].start;
            aggregate_.exposed_drain+=call.wait;
            aggregate_.exposed_wait+=call.wait;
        }
        original.base += duration;
        original.pace += duration;
        call.finish = original.base;
        call.completion = original.base;
        call.balance = static_cast<std::int64_t>(original.pace) - static_cast<std::int64_t>(original.base);
        call.cause = Wait::drain;
    }
    aggregate_.finish = original.base;
    if (pieces_.back().begin<aggregate_.sites) {
        aggregate_.terminal_wait=aggregate_.finish-timeline_.back().start;
    }
    const Tick charged=aggregate_.work.call+aggregate_.work.opaque;
    if (aggregate_.exposed_wait+charged+aggregate_.terminal_wait!=aggregate_.finish)
        throw std::logic_error("elapsed time did not reconcile");
    for (Count p = 0; p < pieces_.size(); ++p) {
        Piece& a = pieces_[p];
        const Tick end = a.end < aggregate_.sites ? timeline_[a.end].start : aggregate_.finish;
        const Tick remainder = aggregate_.finish - end;
        for (Count i = a.begin; i < a.end; ++i) {
            timeline_[i].tail += remainder;
            timeline_[i].after_result += remainder;
        }
        if (a.end == aggregate_.sites) break;
        Moment& call = timeline_[a.end];
        call.tail = remainder;
        call.after_result = aggregate_.finish-call.finish;
        if (!a.movable) continue;
        const Piece& b = pieces_[p+1U];
        const Window joined{a.begin,b.end,a.end};
        Joined output{cuts_,a.end};
        if (machine.issue == 2U) {
            a.joined = forward<2,1>(tape,joined,temp,output);
            backward<2,1>(tape,joined,temp,output);
        } else if (machine.issue == 1U) {
            a.joined = forward<1,1>(tape,joined,temp,output);
            backward<1,1>(tape,joined,temp,output);
        } else {
            a.joined = forward<4,2>(tape,joined,temp,output);
            backward<4,2>(tape,joined,temp,output);
        }
        aggregate_.site_visits += 2U*(b.end-a.begin-1U);
    }
}

namespace {
// Charge every site that lies strictly between the endpoints of an operand
// or memory edge. An issue-to-issue edge also bypasses its source's duration.
void cover(std::vector<Tick>& table, const Count n, const Count begin, const Count end, const Tick cost) {
    Count low = n+begin;
    Count high = n+end;
    while (low < high) {
        if ((low & 1U) != 0U) {
            table[low] = std::max(table[low],cost);
            ++low;
        }
        if ((high & 1U) != 0U) {
            --high;
            table[high] = std::max(table[high],cost);
        }
        low /= 2U;
        high /= 2U;
    }
}
}

void Encoder::encode_bypasses(const Tape& tape, const Budget machine) {
    const Count n = aggregate_.sites;
    const Count args = static_cast<Count>(tape.parameters.size());
    std::vector<Tick> pending(2U*n,0U);
    for (const Piece& piece : pieces_) {
        const Tick outside = piece.end < n ? aggregate_.finish-timeline_[piece.end].start : 0U;
        std::array<Count,4> issue{n,n,n,n};
        std::array<Count,2> memory{n,n};
        Count services = 0;
        Count accesses = 0;
        Count heavy = n;
        Count next_memory = n;
        Count next_store = n;
        for (Count j=piece.end; j>piece.begin; --j) {
            const Count i = j-1U;
            const Operation& op = tape.code[i];
            Moment& site = timeline_[i];
            const Tick next = j < n ? timeline_[j].tail : 0U;
            const Tick previous = i == 0U ? 0U : timeline_[i-1U].completion;
            site.bypass = std::max(previous+outside,site.start+next);
            for (Count k=begin_inputs(tape,i); k<op.inputs_end; ++k) {
                const Count id = tape.operands[k].id;
                if (id == constant.id || id < args+piece.begin) continue;
                const Count source = id-args;
                cover(pending,n,source+1U,i,timeline_[source].finish+site.tail);
            }
            if (op.kind != Kind::marker) {
                Count& successor = issue[services%machine.issue];
                if (successor != n) cover(pending,n,i,successor,site.start+1U+timeline_[successor].tail);
                successor=i;
                ++services;
            }
            if (op.kind==Kind::multiply || op.kind==Kind::divide) {
                if (heavy != n) cover(pending,n,i,heavy,site.start+1U+timeline_[heavy].tail);
                heavy=i;
            }
            if (op.kind==Kind::load || op.kind==Kind::store) {
                Count& successor = memory[accesses%machine.memory];
                if (successor != n) cover(pending,n,i,successor,site.start+1U+timeline_[successor].tail);
                successor=i;
                ++accesses;
                const Count consumer = op.kind==Kind::load ? next_store : next_memory;
                if (consumer != n) cover(pending,n,i+1U,consumer,site.finish+timeline_[consumer].tail);
                next_memory=i;
                if (op.kind==Kind::store) next_store=i;
            }
        }
    }
    for (Count i=1;i<n;++i) {
        pending[2U*i] = std::max(pending[2U*i],pending[i]);
        pending[2U*i+1U] = std::max(pending[2U*i+1U],pending[i]);
    }
    for (Count i=0;i<n;++i) timeline_[i].bypass=std::max(timeline_[i].bypass,pending[n+i]);
}

void Encoder::encode_lifetimes(const Tape& tape) {
    const Count args = static_cast<Count>(tape.parameters.size());
    const Count n = aggregate_.sites;
    const Count gaps = n+1U;
    std::vector<Life> life(args+n);
    for (Count i = 0; i < args; ++i) life[i].bank = tape.parameters[i];
    Count previous_wall = 0;
    Count previous_effect = 0;
    for (Count i = 0; i < n; ++i) {
        const Operation& op = tape.code[i];
        life[args+i].bank = op.bank;
        Piece& piece = pieces_[cuts_[i].piece];
        Count minimum = 0;
        for (Count j = begin_inputs(tape,i); j < op.inputs_end; ++j) {
            const Count id = tape.operands[j].id;
            if (id == constant.id) continue;
            if (id >= args+i) throw std::invalid_argument("noncausal input");
            life[id].read(i+1U);
            if (id >= args) minimum = std::max(minimum, id-args+1U);
        }
        if (piece.end == i) {
            piece.previous_wall = ordered(op.kind) ? previous_effect : previous_wall;
            piece.first = minimum;
        }
        if (wall(op.kind)) previous_wall = i+1U;
        if (effect_boundary(op.kind)) previous_effect = i+1U;
    }
    for (const Value value : tape.exports) {
        if (value.id >= life.size()) throw std::invalid_argument("missing output");
        life[value.id].read(gaps);
    }
    // Each active value occupies [creation gap, last read gap). The input
    // is first checked above. Deletions at the same gap precede new births.
    for (Count i = 0; i < life.size(); ++i) {
        const Life& state = life[i];
        if (state.bank == Bank::none || state.last == 0U || state.last == gaps) continue;
        ++counter(pressure_[state.last],state.bank);
    }
    Pressure current{};
    for (Count i = 0; i < args; ++i) {
        if (life[i].last != 0U && life[i].bank != Bank::none) ++counter(current,life[i].bank);
    }
    pressure_[0] = current;
    for (Count i = 0; i < n; ++i) {
        Pressure& dying = pressure_[i+1U];
        current.integer -= dying.integer;
        current.vector -= dying.vector;
        current.unresolved -= dying.unresolved;
        const Life& made = life[args+i];
        if (made.bank != Bank::none && made.last != 0U) ++counter(current,made.bank);
        dying = current;
    }
    prepare_maxima();
    Count following_wall = n;
    Count following_effect = n;
    std::vector<Count> seen(life.size(),std::numeric_limits<Count>::max());
    struct EarlierChange {
        bool operator()(const Change a, const Change b) const noexcept {
            const bool earlier = a.gap < b.gap;
            return earlier;
        }
    };
    for (Count k = n; k > 0U; --k) {
        const Count i = k-1U;
        const Operation& op = tape.code[i];
        Piece& piece = pieces_[cuts_[i].piece];
        if (piece.end == i && piece.movable) {
            piece.next_wall = ordered(op.kind) ? following_effect : following_wall;
            const Life& own = life[args+i];
            piece.last = own.first < gaps ? own.first-1U : n;
            if (own.last != 0U) piece.output = own.bank;
            piece.first_change = static_cast<Count>(changes_.size());
            for (Count j = begin_inputs(tape,i); j < op.inputs_end; ++j) {
                const Count id = tape.operands[j].id;
                if (id == constant.id) continue;
                const Life& input = life[id];
                if (seen[id] != 2U*i && input.bank != Bank::none && input.last == k) {
                    changes_.push_back(Change{input.previous,input.bank});
                    seen[id] = 2U*i;
                }
            }
            piece.middle_change = static_cast<Count>(changes_.size());
            for (Count j = begin_inputs(tape,i); j < op.inputs_end; ++j) {
                const Count id = tape.operands[j].id;
                if (id == constant.id) continue;
                const Life& input = life[id];
                if (input.bank == Bank::none || input.last == gaps) continue;
                if (seen[id] == 2U*i+1U) continue;
                changes_.push_back(Change{input.last,input.bank});
                seen[id] = 2U*i+1U;
            }
            piece.end_change = static_cast<Count>(changes_.size());
            std::sort(changes_.begin()+piece.first_change,changes_.begin()+piece.middle_change,EarlierChange{});
            std::sort(changes_.begin()+piece.middle_change,changes_.end(),EarlierChange{});
        }
        if (wall(op.kind)) following_wall = i;
        if (effect_boundary(op.kind)) following_effect = i;
    }
}

Summary Encoder::summary() const noexcept { return aggregate_; }

Moment Encoder::at(const Site site) const {
    const Moment value = timeline_.at(site.index);
    return value;
}
Pressure Encoder::live(const Gap gap) const {
    if (gap.index > aggregate_.sites) throw std::out_of_range("gap");
    return pressure_[gap.index];
}

std::span<const Moment> Encoder::ticker() const & noexcept {
    const std::span<const Moment> range(timeline_);
    return range;
}

// A sparse table of aligned blocks serves arbitrarily long interiors in
// two reads. The two partial blocks together visit at most 62 entries.
void Encoder::prepare_maxima() {
    const Count size = aggregate_.sites+1U;
    const Count blocks = size/block_size;
    const Count levels = static_cast<Count>(std::bit_width(blocks));
    maxima_.resize(blocks*levels);
    for (Count i=0;i<blocks;++i) {
        Pressure value{};
        for (Count j=0;j<block_size;++j) value=maximum_of(value,pressure_[i*block_size+j]);
        maxima_[i]=value;
    }
    for (Count level=1;level<levels;++level) {
        const Count length=Count{1}<<level;
        const Count prior=(level-1U)*blocks;
        for (Count i=0;i+length<=blocks;++i) {
            maxima_[level*blocks+i]=maximum_of(maxima_[prior+i],maxima_[prior+i+length/2U]);
        }
    }
    aggregate_.peak=maximum(0U,size);
}

Pressure Encoder::maximum(const Count first, const Count end) const noexcept {
    const Count left=(first+block_size-1U)/block_size;
    const Count right=end/block_size;
    Pressure result{};
    if (left>=right) {
        for (Count i=first;i<end;++i) result=maximum_of(result,pressure_[i]);
        return result;
    }
    const Count level=static_cast<Count>(std::bit_width(right-left))-1U;
    const Count length=Count{1}<<level;
    const Count base=level*((aggregate_.sites+1U)/block_size);
    result=maximum_of(maxima_[base+left],maxima_[base+right-length]);
    for (Count i=first;i<left*block_size;++i) result=maximum_of(result,pressure_[i]);
    for (Count i=right*block_size;i<end;++i) result=maximum_of(result,pressure_[i]);
    return result;
}

Quote Encoder::price(const Tick result) const noexcept {
    const std::int64_t difference = static_cast<std::int64_t>(result) - static_cast<std::int64_t>(aggregate_.finish);
    return Price{result,difference};
}

Interval Encoder::limits(const Site anchor) const noexcept {
    if (anchor.index >= aggregate_.sites) return Refusal::range;
    const Piece& piece = pieces_[cuts_[anchor.index].piece];
    if (anchor.index != piece.end || !piece.movable) return Refusal::fixed_boundary;
    const Limits range{Gap{std::max(piece.first,piece.previous_wall)},Gap{std::min(piece.last,piece.next_wall)}};
    return range;
}

Quote Encoder::move(const Site anchor, const Gap target) const noexcept {
    const Count at = anchor.index;
    const Count gap = target.index;
    if (at >= aggregate_.sites || gap > aggregate_.sites) return Refusal::range;
    const Count p = cuts_[at].piece;
    const Piece& a = pieces_[p];
    if (a.end != at || !a.movable) return Refusal::fixed_boundary;
    if (gap < a.first) return Refusal::predecessor;
    if (gap > a.last) return Refusal::consumer;
    if (gap < a.previous_wall || gap > a.next_wall) return Refusal::effect_boundary;
    if (gap == at || gap == at+1U) return price(aggregate_.finish);
    const Cut& dest = cuts_[gap];
    const Piece& b = pieces_[p+1U];
    const Tick outside = aggregate_.finish-a.cost-b.cost;
    Tick value = 0;
    if (dest.piece == p) {
        value = outside+dest.prefix+dest.right_join;
    } else if (dest.piece == p+1U) {
        value = outside+dest.left_join+dest.suffix;
    } else {
        value = outside-pieces_[dest.piece].cost+a.joined+dest.prefix+dest.suffix;
    }
    return price(value);
}

Inventory Encoder::move_pressure(const Site anchor, const Gap target) const noexcept {
    const Quote check = move(anchor,target);
    if (const Refusal* error = std::get_if<Refusal>(&check)) return *error;
    const Count at = anchor.index;
    const Count gap = target.index;
    if (gap == at || gap == at+1U) return aggregate_.peak;
    const Piece& piece = pieces_[cuts_[at].piece];
    const bool earlier = gap < at;
    const Count start = earlier ? gap : at+1U;
    const Count end = earlier ? at+1U : gap+1U;
    const Count low = earlier ? piece.first_change : piece.middle_change;
    const Count high = earlier ? piece.middle_change : piece.end_change;
    Pressure result = maximum(0U,earlier ? start+1U : start);
    result = maximum_of(result,maximum(earlier ? end : end-1U,aggregate_.sites+1U));
    Pressure counts{};
    Count cursor = start;
    for (Count i = low; i < high && changes_[i].gap < end; ++i) {
        if (cursor < changes_[i].gap) {
            const Pressure segment = maximum(cursor,changes_[i].gap);
            result = maximum_of(result,corrected(segment,piece.output,counts,earlier));
            cursor = changes_[i].gap;
        }
        ++counter(counts,changes_[i].bank);
    }
    const Pressure final_segment = maximum(cursor,end);
    result = maximum_of(result,corrected(final_segment,piece.output,counts,earlier));
    return result;
}

Inventory Encoder::carried(const Site anchor, const Gap target) const noexcept {
    const Quote check=move(anchor,target);
    if (const Refusal* error=std::get_if<Refusal>(&check)) return *error;
    const Piece& piece=pieces_[cuts_[anchor.index].piece];
    Pressure held{};
    if (target.index<=anchor.index) {
        held=pressure_[target.index];
        for (Count j=piece.first_change;j<piece.middle_change && changes_[j].gap<=target.index;++j) {
            --counter(held,changes_[j].bank);
        }
    } else {
        held=pressure_[target.index];
        if (piece.output!=Bank::none) --counter(held,piece.output);
    }
    return held;
}

bool Encoder::same_piece(const Site a, const Site b) const noexcept {
    const bool same=a.index<aggregate_.sites && b.index<aggregate_.sites &&
                    cuts_[a.index].piece==cuts_[b.index].piece;
    return same;
}

Quote Encoder::split(const Gap position, const Tick duration) const noexcept {
    if (position.index > aggregate_.sites) return Refusal::range;
    if (duration > maximum_charge) return Refusal::invalid_charge;
    const Cut& cut = cuts_[position.index];
    const Tick value = aggregate_.finish-pieces_[cut.piece].cost+cut.prefix+cut.suffix+duration;
    return price(value);
}

Quote Encoder::replace_piece(const Gap within, const Tick replacement) const noexcept {
    if (within.index > aggregate_.sites) return Refusal::range;
    if (replacement > maximum_charge) return Refusal::invalid_charge;
    const Tick result = aggregate_.finish-pieces_[cuts_[within.index].piece].cost+replacement;
    return price(result);
}

Quote Encoder::call_price(const Site anchor, const Tick duration) const noexcept {
    if (anchor.index >= aggregate_.sites) return Refusal::range;
    if (duration > maximum_charge) return Refusal::invalid_charge;
    if (pieces_[cuts_[anchor.index].piece].end != anchor.index) return Refusal::fixed_boundary;
    const Moment& call = timeline_[anchor.index];
    const Tick revised = aggregate_.finish-(call.finish-call.start)+duration;
    return price(revised);
}

Quote Encoder::edge(const Site producer, const Site consumer, const Tick extra) const noexcept {
    if (producer.index >= aggregate_.sites || consumer.index >= aggregate_.sites) return Refusal::range;
    if (producer.index >= consumer.index) return Refusal::backward_edge;
    if (extra > maximum_charge) return Refusal::invalid_charge;
    if (extra!=0U && aggregate_.work.unknown_calls!=0U && !same_piece(producer,consumer))
        return Refusal::incompatible;
    const Tick via = timeline_[producer.index].finish + extra + timeline_[consumer.index].tail;
    return price(std::max(aggregate_.finish,via));
}

Quote Encoder::extend(const Site site, const Tick extra) const noexcept {
    if (site.index >= aggregate_.sites) return Refusal::range;
    if (extra > maximum_charge) return Refusal::invalid_charge;
    const Moment& prior = timeline_[site.index];
    const Tick via = prior.finish+extra+prior.after_result;
    return price(std::max(aggregate_.finish,via));
}

Quote Encoder::retime(const Site site, const Tick duration) const noexcept {
    if (site.index >= aggregate_.sites) return Refusal::range;
    if (duration == 0U || duration > maximum_charge) return Refusal::invalid_charge;
    const Moment& current = timeline_[site.index];
    if (current.start==current.finish) return Refusal::invalid_charge;
    const Tick changed = current.start+duration+current.after_result;
    const Tick result = std::max(current.bypass,changed);
    return price(result);
}

Response Encoder::sensitivity(const Site site) const noexcept {
    if (site.index>=aggregate_.sites) return Refusal::range;
    const Moment& current=timeline_[site.index];
    if (current.start==current.finish) return Refusal::invalid_charge;
    const Tick via=current.finish+current.after_result;
    const Tick floor=std::max(current.bypass,current.start+1U+current.after_result);
    if (via>aggregate_.finish || floor>aggregate_.finish) return Refusal::incompatible;
    return Sensitivity{aggregate_.finish-via,aggregate_.finish-floor};
}

const char* reason(const Refusal refusal) noexcept {
    switch (refusal) {
    case Refusal::range: return "out of range";
    case Refusal::fixed_boundary: return "fixed boundary";
    case Refusal::predecessor: return "crosses operand producer";
    case Refusal::consumer: return "crosses result consumer";
    case Refusal::effect_boundary: return "crosses opaque effect or branch";
    case Refusal::backward_edge: return "requires changed order";
    case Refusal::invalid_charge: return "charge outside bounds";
    default: return "incompatible interface";
    }
}

const char* cause(const Wait wait) noexcept {
    switch (wait) {
    case Wait::none: return "none";
    case Wait::issue: return "issue";
    case Wait::memory_port: return "memory port";
    case Wait::heavy_unit: return "heavy unit";
    case Wait::operand: return "operand";
    case Wait::memory_order: return "memory order";
    case Wait::control: return "control";
    case Wait::drain: return "drain";
    default: return "unknown";
    }
}

} // namespace stx_priroda
