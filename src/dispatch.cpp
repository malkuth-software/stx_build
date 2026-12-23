#include <stx_priroda/dispatch.hpp>
#include <algorithm>
#include <bit>
#include <limits>

namespace stx_priroda::dispatch {
namespace {
using Mask = std::uint32_t;
using Values = std::uint64_t;
using Key = std::uint64_t;

// Bits 0..28 are operations. A permanent reader keeps an export alive.
constexpr Mask outside = Mask{1} << 31U;
constexpr Mask reader_bits = outside - 1U;
constexpr Count rank_bits = 5U;
constexpr Count max_tail = capacity * maximum_delay;
static_assert(capacity < 32U && capacity + input_capacity < 64U);
static_assert(max_tail < (1U << (32U-rank_bits)));
static_assert(max_tail + maximum_delay + capacity < std::numeric_limits<Count>::max());

[[nodiscard]] Mask mask_if(const bool active) noexcept {
    const Mask all = 0U - static_cast<Mask>(active);
    return all;
}

[[nodiscard]] Count first(const Mask bits) noexcept {
    const Count index = static_cast<Count>(std::countr_zero(bits));
    return index;
}

[[nodiscard]] Count first_value(const Values bits) noexcept {
    const Count index = static_cast<Count>(std::countr_zero(bits));
    return index;
}

[[nodiscard]] bool recognized(const Bank kind) noexcept {
    const bool valid = kind==Bank::integer || kind==Bank::vector;
    return valid;
}
}

Validation Scene::prepare(const Tape& input) noexcept {
    return index<false>(input,nullptr);
}

Validation Scene::prepare_scope(const Tape& input,const Interface& boundary) noexcept {
    return index<true>(input,&boundary);
}

template<bool scope>
Validation Scene::index(const Tape& input,const Interface* boundary) noexcept {
    length_=0;
    if (input.code.empty() || input.code.size()>capacity || input.parameters.size()>input_capacity ||
        input.operands.size()>capacity*max_values || input.exports.size()>max_values)
        return Failure::extent;
    parameters_=static_cast<Count>(input.parameters.size());
    const Count n=static_cast<Count>(input.code.size());
    const Count values=parameters_+n;
    std::fill_n(uses_.begin(),values,0U);
    storage_=Storage{};
    vector_values_=0;
    loads_stores_=0;
    heavy_=0;
    drains_=0;
    initial_=0;
    horizon_=0;
    Values valid{};
    for (Count i=0;i<parameters_;++i) {
        const Bank bank=input.parameters[i];
        if (!recognized(bank)) return Failure::unsupported;
        valid |= Values{1}<<i;
        vector_values_ |= static_cast<Values>(bank==Bank::vector)<<i;
    }
    Mask last_store=0;
    Mask reads_since_store=0;
    Mask effects=0;
    Mask ordered=0;
    Count cursor=0;
    for (Count i=0;i<n;++i) {
        const Operation& op=input.code[i];
        if (op.inputs_end<cursor || op.inputs_end>input.operands.size()) return Failure::operand;
        if (op.charge==0U || op.charge>maximum_delay) return Failure::duration;
        const bool unit=scope && (op.kind==Kind::compute || op.kind==Kind::call ||
                        op.kind==Kind::ordered_call || op.kind==Kind::external_call);
        if (op.kind==Kind::store ? op.bank!=Bank::none : !recognized(op.bank) && !(unit && op.bank==Bank::none))
            return Failure::unsupported;
        const Mask bit=Mask{1}<<i;
        Work& job=work_[i];
        job=Work{};
        job.charge=static_cast<Count>(op.charge);
        switch (op.kind) {
        case Kind::load:
            job.parents=last_store;
            reads_since_store|=bit;
            loads_stores_|=bit;
            break;
        case Kind::store:
            job.parents=last_store|reads_since_store;
            reads_since_store=0;
            last_store=bit;
            loads_stores_|=bit;
            break;
        case Kind::multiply:
        case Kind::divide:
            heavy_|=bit;
            break;
        case Kind::call:
            // A movable callee may still read the shared world. Retain
            // both directions of its ordering with potentially aliasing writes.
            if constexpr (scope) {
                job.parents=last_store;
                reads_since_store|=bit;
            }
            [[fallthrough]];
        case Kind::ordered_call:
        case Kind::external_call:
            if constexpr (!scope) return Failure::unsupported;
            drains_|=bit;
            break;
        case Kind::decision:
        case Kind::compute:
            break;
        default:
            return Failure::unsupported;
        }
        if constexpr (scope) {
            const Mask extra=(*boundary).predecessors[i];
            if (extra>=bit) return Failure::operand;
            job.parents|=extra;
            job.rank=(*boundary).demand[i];
            if (job.rank>maximum_delay) return Failure::duration;
            // Ordered calls may only pass independent arithmetic. Lock
            // their order against every memory effect, division and call.
            const bool barrier=op.kind==Kind::ordered_call || op.kind==Kind::external_call;
            const bool effect=barrier || op.kind==Kind::call || op.kind==Kind::load ||
                              op.kind==Kind::store || op.kind==Kind::divide;
            if (effect) {
                job.parents|=ordered;
                if (barrier) {
                    job.parents|=effects;
                    ordered=bit;
                }
                effects|=bit;
            }
        }
        // Repeated operands share one storage lifetime. Explicit input
        // identities must refer to earlier producers or live parameters.
        for (;cursor<op.inputs_end;++cursor) {
            const Count value=input.operands[cursor].id;
            if (value==constant.id) continue;
            if (value>=parameters_+i || ((valid>>value)&1U)==0U) return Failure::operand;
            job.reads|=Values{1}<<value;
            uses_[value]|=bit;
        }
        job.parents|=static_cast<Mask>(job.reads>>parameters_);
        initial_|=bit & mask_if(job.parents==0U);
        const Count id=parameters_+i;
        valid|=static_cast<Values>(op.bank!=Bank::none)<<id;
        vector_values_|=static_cast<Values>(op.bank==Bank::vector)<<id;
    }
    if (cursor!=input.operands.size()) return Failure::operand;
    for (const Value output : input.exports) {
        if (output.id>=values || ((valid>>output.id)&1U)==0U) return Failure::operand;
        uses_[output.id]|=outside;
    }
    for (Count v=0;v<values;++v) {
        const Mask use=uses_[v];
        const Mask last=use & mask_if(std::has_single_bit(use));
        const Mask vector=mask_if(((vector_values_>>v)&1U)!=0U);
        storage_.free_integers|=last & ~vector;
        storage_.free_vectors|=last & vector;
        if (v<parameters_) {
            storage_.integers+=static_cast<Count>(use!=0U && vector==0U);
            storage_.vectors+=static_cast<Count>(use!=0U && vector!=0U);
        } else {
            const Mask birth=(Mask{1}<<(v-parameters_)) & mask_if(use!=0U);
            storage_.new_integers|=birth & ~vector;
            storage_.new_vectors|=birth & vector;
        }
    }
    // Reverse longest paths. Earlier input position breaks exact ties.
    for (Count end=n;end>0U;--end) {
        const Count i=end-1U;
        Work& job=work_[i];
        const Count tail=job.rank+job.charge;
        if constexpr (scope) {
            if (tail>max_tail) return Failure::duration;
        }
        for (Mask m=job.parents;m!=0U;m&=m-1U) {
            Work& previous=work_[first(m)];
            previous.rank=std::max(previous.rank,tail);
            previous.children|=Mask{1}<<i;
        }
        horizon_=std::max(horizon_,tail);
        job.rank=((max_tail-tail)<<rank_bits)|i;
    }
    length_=n;
    return std::monostate{};
}

Result Scene::schedule(const Architecture arch,const Policy policy,const Entry& entry) const noexcept {
    if (length_==0U) return Failure::unprepared;
    if (arch!=Architecture::arm64 && arch!=Architecture::x86_64) return Failure::machine;
    const Budget limits=budget(arch);
    if (entry.carried.unresolved!=0U || entry.carried.integer>limits.integer_values ||
        entry.carried.vector>limits.vector_values) return Failure::storage;
    switch (policy) {
    case Policy::longest:
        return select<Policy::longest>(limits,entry);
    case Policy::conserve:
        return select<Policy::conserve>(limits,entry);
    case Policy::slack:
        return select<Policy::slack>(limits,entry);
    default: return Failure::unsupported;
    }
}

template<Policy rule>
Result Scene::select(const Budget limits,const Entry& entry) const noexcept {
    if (drains_!=0U) return issue<rule,true,true>(limits,entry);
    if (vector_values_==0U) return issue<rule,false,false>(limits,entry);
    return issue<rule,true,false>(limits,entry);
}

template<Policy rule,bool vectors,bool drains>
Result Scene::issue(const Budget limits,const Entry& entry) const noexcept {
    Storage space=storage_;
    space.integers+=entry.carried.integer;
    space.vectors+=entry.carried.vector;
    if (space.integers>limits.integer_values || space.vectors>limits.vector_values)
        return Failure::storage;
    const Count floor_i=space.integers;
    const Count floor_v=space.vectors;
    Count bound=horizon_;
    std::array<Count,capacity> ready{};
    for (Count a=0;a<parameters_;++a) {
        const Count date=entry.ready[a];
        if (date==0U) continue;
        if (date>maximum_delay) return Failure::duration;
        for (Mask m=uses_[a]&reader_bits;m!=0U;m&=m-1U) {
            Count& at=ready[first(m)];
            at=std::max(at,date);
            if constexpr (rule==Policy::slack) {
                const Count tail=max_tail-(work_[first(m)].rank>>rank_bits);
                bound=std::max(bound,date+tail);
            }
        }
    }
    Order result{};
    result.length=length_;
    result.peak=Pressure{space.integers,space.vectors,0U};
    Mask pending=(Mask{1}<<length_)-1U;
    Mask frontier=initial_;
    Mask invalid=0U;
    Count now=0;
    Count issued=0;
    Count memory=0;
    Count heavy=0;
    for (Count step=0;step<length_;++step) {
        // An operation needs another slot only when it produces a live
        // result and releases no argument in the same bank.
        const Mask opens_i=space.new_integers & ~space.free_integers;
        const Mask opens_v=vectors ? space.new_vectors & ~space.free_vectors : 0U;
        const Mask blocked_i=opens_i & mask_if(space.integers==limits.integer_values);
        const Mask blocked_v=opens_v & mask_if(space.vectors==limits.vector_values);
        Mask permitted=frontier & ~(blocked_i|blocked_v);
        if (permitted==0U) return Failure::storage;
        if constexpr (rule==Policy::conserve) {
            const Mask expand_i=opens_i & mask_if(space.integers>=floor_i);
            const Mask expand_v=opens_v & mask_if(space.vectors>=floor_v);
            const Mask compact=permitted & ~(expand_i|expand_v);
            if (compact!=0U) permitted=compact;
        }
        // Only the current tick can be occupied. The key compares earliest
        // launch, then greatest remaining delay, then original site ID.
        Mask busy=mask_if(issued==limits.issue);
        busy|=loads_stores_ & mask_if(memory==limits.memory);
        busy|=heavy_ & mask_if(heavy!=0U);
        if constexpr (drains) busy&=~drains_;
        Key best=std::numeric_limits<Key>::max();
        Key compact_key=std::numeric_limits<Key>::max();
        const Mask extra_i=opens_i & mask_if(space.integers==result.peak.integer);
        const Mask extra_v=opens_v & mask_if(space.vectors==result.peak.vector);
        const Mask extra=extra_i|extra_v;
        for (Mask m=permitted;m!=0U;m&=m-1U) {
            const Count i=first(m);
            const Count slot=now+((busy>>i)&1U);
            Count t=std::max(slot,ready[i]);
            if constexpr (drains) {
                const Count must_drain=mask_if(((drains_>>i)&1U)!=0U);
                const Count outstanding=static_cast<Count>(result.finish)&must_drain;
                t=std::max(t,outstanding);
            }
            const Key key=(Key{t}<<32U)|work_[i].rank;
            best=std::min(best,key);
            if constexpr (rule==Policy::slack) {
                const Key block=Key{0}-Key{(extra>>i)&1U};
                compact_key=std::min(compact_key,key|block);
            }
        }
        if constexpr (rule==Policy::slack) {
            // Use slack to close live ranges. If the compact operation
            // would consume the last available slot, include that tick.
            const bool at_floor=result.peak.integer==floor_i && (!vectors || result.peak.vector==floor_v);
            const bool choice=compact_key!=std::numeric_limits<Key>::max() && compact_key!=best;
            if (at_floor && choice) {
                const Count remaining=max_tail-(static_cast<Count>(best)>>rank_bits);
                const Count early=static_cast<Count>(best>>32U);
                const Count late=static_cast<Count>(compact_key>>32U);
                const Mask chosen=Mask{1}<<(best&31U);
                const Mask alternate=Mask{1}<<(compact_key&31U);
                const Mask pair=chosen|alternate;
                const Count same_tick=mask_if(late==now);
                const bool collision=((pair&heavy_)==pair) ||
                      ((pair&loads_stores_)==pair && ((memory&same_tick)+1U>=limits.memory)) ||
                      ((issued&same_tick)+1U>=limits.issue);
                const Count latest=std::max(early,bound-remaining);
                if (late+static_cast<Count>(collision)<=latest) best=compact_key;
            }
            const Count tail=max_tail-(static_cast<Count>(best)>>rank_bits);
            bound=std::max(bound,static_cast<Count>(best>>32U)+tail);
        }
        const Count id=static_cast<Count>(best&31U);
        const Count t=static_cast<Count>(best>>32U);
        const Mask bit=Mask{1}<<id;
        const Work& job=work_[id];
        // Independent of candidate ranking. An output bit must be live,
        // enabled and free of pending predecessors when committed.
        invalid|=bit & ~(pending & frontier);
        invalid|=job.parents & pending;
        const Count done=t+job.charge;
        const Mask same=mask_if(t==now);
        issued=(issued&same)+1U;
        memory=(memory&same)+((loads_stores_>>id)&1U);
        heavy=(heavy&same)+((heavy_>>id)&1U);
        now=t;
        if constexpr (drains) {
            if ((drains_&bit)!=0U) {
                now=done;
                issued=0U;
                memory=0U;
                heavy=0U;
            }
        }
        result.sites[step]=Site{id};
        result.finish=std::max(result.finish,Tick{done});
        pending^=bit;
        frontier^=bit;
        for (Mask m=job.children;m!=0U;m&=m-1U) {
            const Count child=first(m);
            ready[child]=std::max(ready[child],done);
            const Mask open=mask_if((work_[child].parents&pending)==0U);
            frontier|=(Mask{1}<<child)&open;
        }
        // A remaining use set can become a singleton only when one of
        // its readers issues. Update just those last-reader masks.
        for (Values m=job.reads;m!=0U;m&=m-1U) {
            const Count v=first_value(m);
            const Mask use=uses_[v] & (pending|outside);
            const Mask last=use & mask_if(std::has_single_bit(use));
            const Mask vector=mask_if(vectors && ((vector_values_>>v)&1U)!=0U);
            space.free_vectors|=last & vector;
            space.free_integers|=last & ~vector;
            const Count retired=static_cast<Count>(use==0U);
            space.integers-=retired & ~vector;
            space.vectors-=retired & vector;
        }
        space.integers+=(space.new_integers>>id)&1U;
        if constexpr (vectors) space.vectors+=(space.new_vectors>>id)&1U;
        result.peak.integer=std::max(result.peak.integer,space.integers);
        result.peak.vector=std::max(result.peak.vector,space.vectors);
    }
    if (pending || invalid) return Failure::dependency;
    return result;
}

const char* reason(const Failure failure) noexcept {
    switch (failure) {
    case Failure::unprepared: return "unprepared scene";
    case Failure::extent: return "scene outside bounded extent";
    case Failure::duration: return "unsupported duration or arrival";
    case Failure::operand: return "invalid data dependency";
    case Failure::machine: return "invalid machine budget";
    case Failure::storage: return "dispatch could not satisfy storage limits";
    case Failure::dependency: return "unverified dependency order";
    default: return "unsupported operation or bank";
    }
}

} // namespace stx_priroda::dispatch
