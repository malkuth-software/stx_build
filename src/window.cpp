#include <stx_priroda/blocks.hpp>
#include <algorithm>
#include <limits>
#include <stdexcept>

namespace stx_priroda::stalls {
namespace {
constexpr Count none=std::numeric_limits<Count>::max();

[[nodiscard]] Count begin(const Tape& tape,const Count i) noexcept {
    if (!i) return 0U;
    return tape.code[i-1U].inputs_end;
}

[[nodiscard]] bool drain(const Kind kind) noexcept {
    const bool result=kind==Kind::call || kind==Kind::fixed_call || kind==Kind::opaque ||
                      kind==Kind::cut || kind==Kind::ordered_call || kind==Kind::external_call;
    return result;
}

[[nodiscard]] dispatch::Lane lane(const Kind kind) noexcept {
    if (kind==Kind::load || kind==Kind::store) return dispatch::Lane::memory;
    if (kind==Kind::multiply || kind==Kind::divide) return dispatch::Lane::product;
    return dispatch::Lane::ordinary;
}

void withdraw(Pressure& count,const Bank bank) {
    Count* column=nullptr;
    if (bank==Bank::integer) column=&count.integer;
    if (bank==Bank::vector) column=&count.vector;
    if (bank==Bank::unknown) column=&count.unresolved;
    if (column==nullptr) return;
    if (!*column) throw std::logic_error("window storage underflow");
    --*column;
}
} // namespace

bool fence(const Kind kind) noexcept {
    const bool result=drain(kind) || kind==Kind::branch || kind==Kind::marker;
    return result;
}

Tick probe(const Tape& tape,const Architecture architecture,const std::span<const Bound> services) {
    Tick longest=1U;
    for (Count i=0U;i<tape.code.size();++i) {
        if (fence(tape.code[i].kind)) continue;
        const std::optional<Tick> highest=services.empty()?std::nullopt:services[i].upper();
        longest=std::max(longest,highest?*highest:tape.code[i].charge);
    }
    const Tick result=std::min<Tick>(longest,horizon)*budget(architecture).integer_values;
    return result;
}

// A drain waits for everything before it, so no demand crosses one. The
// demand sets priorities only and saturates.
Frame::Frame(const Tape& tape,const Architecture architecture,const std::span<const Bound> services) {
    const Count args=static_cast<Count>(tape.parameters.size());
    const Count n=static_cast<Count>(tape.code.size());
    if (!services.empty()) {
        if (services.size()!=n) throw std::invalid_argument("one service bound per site");
        for (Count i=0U;i<n;++i)
            if (services[i].lower()!=tape.code[i].charge) throw std::invalid_argument("service bound");
    }
    unknown=probe(tape,architecture,services);
    last.assign(args+n,0U);
    demand.assign(args+n,0U);
    names.assign(args+n,none);
    for (const Value v : tape.exports) last[v.id]=n+1U;
    Count floor=n;
    std::vector<Count> piece(n,0U);
    for (Count end=n;end>0U;--end) {
        const Count i=end-1U;
        if (drain(tape.code[i].kind)) floor=i;
        piece[i]=floor;
    }
    for (Count end=n;end>0U;--end) {
        const Count i=end-1U;
        const Operation& op=tape.code[i];
        const Tick below=op.charge+demand[args+i];
        const Count chain=static_cast<Count>(std::min<Tick>(below,horizon/2U));
        for (Count k=begin(tape,i);k<op.inputs_end;++k) {
            const Count id=tape.operands[k].id;
            if (id==constant.id) continue;
            last[id]=std::max(last[id],end);
            if (id<args || drain(op.kind) || piece[id-args]!=piece[i]) continue;
            demand[id]=std::max(demand[id],chain);
        }
    }
}

Window::Window(const Tape& tape,const Encoder& baseline,const Encoder& slow,const Architecture architecture,
               Frame& frame,const Range range,const std::span<const Bound> services) :
    architecture_(architecture) {
    if (range.first>=range.end || range.end>tape.code.size()) throw std::out_of_range("window");
    const Count args=static_cast<Count>(tape.parameters.size());
    const Count n=range.end-range.first;
    services_.resize(n);
    banks_.resize(n);
    kept_.resize(n);
    endless_.resize(n);
    drained_=range.end==tape.code.size() || drain(tape.code[range.end].kind);
    Tick known=0U;
    for (Count i=0U;i<n;++i) {
        const Count at=range.first+i;
        const Operation& op=tape.code[at];
        if (fence(op.kind)) throw std::invalid_argument("fence inside a window");
        Tick above=0U;
        if (!services.empty()) {
            const std::optional<Tick> highest=services[at].upper();
            if (highest) above=*highest-op.charge;
            else {
                bounded_=false;
                endless_[i]=1U;
                above=frame.unknown;
            }
        }
        certain_&=above==0U;
        // Neither term can wrap: charges are limited and so is each check.
        known+=op.charge+std::min(above,horizon);
        if (known>=horizon/2U) throw std::length_error("window work exceeds the clock");
        kept_[i]=static_cast<unsigned char>(frame.last[args+at]>range.end);
        const Count downstream=kept_[i]?frame.demand[args+at]:0U;
        services_[i]=dispatch::Service{lane(op.kind),static_cast<Count>(op.charge),
                                       static_cast<Count>(above),downstream};
        banks_[i]=op.bank;
    }
    connect(tape,range,frame.names);
    index_readers();
    // Dates relative to the first possible launch in this window. After a
    // drain everything has arrived.
    Dates base{};
    if (range.first) {
        const Moment early=baseline.at(Site{range.first-1U});
        const Moment late=slow.at(Site{range.first-1U});
        const Kind kind=tape.code[range.first-1U].kind;
        const bool gate=drain(kind) || kind==Kind::branch;
        base=gate?Dates{early.finish,late.finish}:Dates{early.start,late.start};
    }
    through_=baseline.live(Gap{range.first});
    for (Count k=0U;k<outside_.size();++k) {
        const Count id=outside_[k];
        Dates when{};
        if (id>=args) {
            const Tick early=baseline.at(Site{id-args}).finish;
            const Tick late=slow.at(Site{id-args}).finish;
            when.minimum=std::max(early,base.minimum)-base.minimum;
            when.padded=std::max(late,base.padded)-base.padded;
        }
        arrivals_.push_back(when);
        kept_.push_back(static_cast<unsigned char>(frame.last[id]>range.end));
        if (holders_[n+k]) withdraw(through_,banks_[n+k]);
    }
}

void Window::connect(const Tape& tape,const Range range,std::vector<Count>& names) {
    const Count args=static_cast<Count>(tape.parameters.size());
    const Count n=size();
    const Count own=args+range.first;
    const Count operands=begin(tape,range.end)-begin(tape,range.first);
    reads_end_.resize(n);
    // Each access adds at most one edge to and one edge from a store.
    reads_.reserve(operands+2U*static_cast<std::size_t>(n));
    std::vector<Count> seen{};
    seen.assign(static_cast<std::size_t>(n)+operands,none);
    std::vector<Count> since{};
    Count store=none;
    for (Count i=0U;i<n;++i) {
        const Operation& op=tape.code[range.first+i];
        for (Count k=begin(tape,range.first+i);k<op.inputs_end;++k) {
            const Count id=tape.operands[k].id;
            if (id==constant.id) continue;
            Count value=id-own;
            if (id<own) {
                Count& name=names[id];
                if (name==none) {
                    name=n+static_cast<Count>(outside_.size());
                    outside_.push_back(id);
                    banks_.push_back(id<args?tape.parameters[id]:tape.code[id-args].bank);
                }
                value=name;
            }
            if (seen[value]==i) continue;
            seen[value]=i;
            reads_.push_back(Read{value,banks_[value]!=Bank::none});
        }
        if (op.kind==Kind::load || op.kind==Kind::store) {
            // The value may already be read as data. That read covers both.
            if (store!=none && seen[store]!=i) reads_.push_back(Read{store,false});
            if (op.kind==Kind::store) {
                for (const Count load : since)
                    if (seen[load]!=i) reads_.push_back(Read{load,false});
                since.clear();
                store=i;
            } else since.push_back(i);
        }
        reads_end_[i]=static_cast<Count>(reads_.size());
    }
    for (const Count id : outside_) names[id]=none;
}

void Window::index_readers() {
    const Count count=values();
    readers_end_.assign(count,0U);
    holders_.assign(count,0U);
    for (const Read& read : reads_) {
        ++readers_end_[read.value];
        holders_[read.value]+=static_cast<Count>(read.holds);
    }
    Count total=0U;
    for (Count v=0U;v<count;++v) {
        const Count here=readers_end_[v];
        readers_end_[v]=total;
        total+=here;
    }
    readers_.resize(total);
    for (Count i=0U;i<size();++i) {
        for (const Read& read : reads(i)) {
            Count& at=readers_end_[read.value];
            readers_[at]=Reader{i,read.holds};
            ++at;
        }
    }
}

std::span<const Read> Window::reads(const Count site) const & noexcept {
    const Count first=site?reads_end_[site-1U]:0U;
    const std::span<const Read> all(reads_);
    return all.subspan(first,reads_end_[site]-first);
}

std::span<const Reader> Window::readers(const Count value) const & noexcept {
    const Count first=value?readers_end_[value-1U]:0U;
    const std::span<const Reader> all(readers_);
    return all.subspan(first,readers_end_[value]-first);
}
} // namespace stx_priroda::stalls
