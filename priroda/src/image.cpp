#include <stx_priroda/image.hpp>
#include <array>
#include <limits>
#include <stdexcept>
#include <utility>

namespace stx_priroda {
namespace {
constexpr std::array<std::uint8_t,8> magic{'P','R','I','R','O','D','A',3};
constexpr Tick ceiling=4000000000000000000ULL;
constexpr Count record_limit=262144;

void check(const bool valid) {
    if (!valid) throw std::invalid_argument("invalid or unsupported Priroda image");
}

// Detect accidental transfer damage. This checksum is not authentication.
[[nodiscard]] Tick checksum(const std::span<const std::uint8_t> bytes) noexcept {
    Tick sum=14695981039346656037ULL;
    for (const std::uint8_t value : bytes) {
        sum ^= value;
        sum *= 1099511628211ULL;
    }
    return sum;
}

struct Writer {
    std::vector<std::uint8_t> bytes{};
    void byte(const std::uint8_t value) {
        if (bytes.size()>=Image::byte_limit) throw std::length_error("image too large");
        bytes.push_back(value);
    }
    void put(Tick value) {
        while (value>=128U) {
            byte(static_cast<std::uint8_t>((value&127U)|128U));
            value>>=7U;
        }
        byte(static_cast<std::uint8_t>(value));
    }
    void work(const Work& stats) {
        put(stats.transform);
        put(stats.transport);
        put(stats.decision);
        put(stats.call);
        put(stats.opaque);
        put(stats.unknown_calls);
        put(stats.calls);
        put(stats.loads);
        put(stats.stores);
    }
};

struct Reader {
    std::span<const std::uint8_t> bytes{};
    std::size_t offset{};
    [[nodiscard]] std::uint8_t byte() {
        check(offset<bytes.size());
        const std::uint8_t value=bytes[offset];
        ++offset;
        return value;
    }
    [[nodiscard]] Tick get(const Tick limit=ceiling) {
        Tick result=0;
        for (unsigned shift=0;shift<=63U;shift+=7U) {
            const std::uint8_t v=byte();
            if (shift==63U) check(v<=1U);
            result |= static_cast<Tick>(v&127U)<<shift;
            if (v<128U) {
                check((shift==0U || v!=0U) && result<=limit);
                return result;
            }
        }
        throw std::invalid_argument("unterminated integer");
    }
    [[nodiscard]] Count small(const Count maximum=std::numeric_limits<Count>::max()) {
        const Tick value=get(maximum);
        const Count result=static_cast<Count>(value);
        return result;
    }
    [[nodiscard]] Count length(const Count cap) {
        const Count count=small(cap);
        check(count<=bytes.size()-offset);
        return count;
    }
    [[nodiscard]] Bank bank() {
        const std::uint8_t value=byte();
        check(value<=static_cast<unsigned>(Bank::unknown));
        return static_cast<Bank>(value);
    }
    [[nodiscard]] Work work() {
        Work result{};
        constexpr Tick maximum=std::numeric_limits<std::int64_t>::max();
        result.transform=get(maximum);
        result.transport=get(maximum);
        result.decision=get(maximum);
        result.call=get(maximum);
        result.opaque=get(maximum);
        result.unknown_calls=small();
        result.calls=small();
        result.loads=small();
        result.stores=small();
        return result;
    }
};

[[nodiscard]] bool anchor(const Kind kind) noexcept {
    const bool held=kind==Kind::call || kind==Kind::fixed_call || kind==Kind::opaque ||
                    kind==Kind::cut || kind==Kind::ordered_call || kind==Kind::external_call;
    return held;
}

void shape(const Tape& tape, Writer& out) {
    out.put(tape.parameters.size());
    for (const Bank bank : tape.parameters) out.byte(static_cast<std::uint8_t>(bank));
    out.put(tape.code.size());
    out.put(tape.operands.size());
    Count offset=0;
    Count next=static_cast<Count>(tape.parameters.size());
    for (const Operation& op : tape.code) {
        const unsigned tag=static_cast<unsigned>(op.kind)*4U+static_cast<unsigned>(op.bank);
        out.byte(static_cast<std::uint8_t>(tag));
        out.put(op.charge);
        out.put(op.inputs_end-offset);
        while (offset<op.inputs_end) {
            const Count input=tape.operands[offset].id;
            out.put(input==constant.id ? 0U : next-input);
            ++offset;
        }
        ++next;
    }
    out.put(tape.exports.size());
    for (const Value value : tape.exports) out.put(value.id);
}

void recover(Tape& tape, Reader& in, const Count available, const Count operands, const Count parameters) {
    const Count args=in.length(parameters);
    tape.parameters.resize(args);
    for (Bank& bank : tape.parameters) bank=in.bank();
    const Count n=in.length(available);
    const Count total=in.length(operands);
    check(static_cast<std::size_t>(n)*3U+total<=in.bytes.size()-in.offset);
    tape.code.resize(n);
    tape.operands.resize(total);
    Count offset=0;
    for (Count i=0;i<n;++i) {
        const std::uint8_t tag=in.byte();
        check(tag/4U<=static_cast<unsigned>(Kind::external_call));
        Operation& op=tape.code[i];
        op.kind=static_cast<Kind>(tag/4U);
        op.bank=static_cast<Bank>(tag%4U);
        op.charge=in.get(maximum_charge);
        check((op.kind==Kind::marker || op.kind==Kind::cut)==(op.charge==0));
        op.inputs_end=offset+in.small(total-offset);
        while (offset<op.inputs_end) {
            const Count delta=in.small(args+i);
            tape.operands[offset]=delta==0U ? constant : Value{args+i-delta};
            ++offset;
        }
    }
    check(offset==total);
    const Count outputs=in.length(1U);
    if (outputs!=0U) {
        check(args+n!=0U);
        tape.exports.push_back(Value{in.small(args+n-1U)});
    }
}
}

void Image::pack(const Document& source, std::vector<std::uint8_t>& output) {
    const Program& book=source.program;
    check(book.size()==source.labels.size());
    Writer data{};
    const std::size_t estimate=static_cast<std::size_t>(book.sites_)*28U+book.operands_+256U;
    data.bytes.reserve(estimate);
    for (const std::uint8_t v : magic) data.byte(v);
    data.byte(static_cast<std::uint8_t>(book.architecture_));
    data.put(book.size());
    for (Count i=0;i<book.size();++i) {
        const Program::Body& body=book.bodies_[i];
        const Encoder& index=book.body(Function{i});
        const Summary& stats=index.aggregate_;
        const std::string& label=source.labels[i];
        check(label.size()<=4096U);
        data.put(label.size());
        for (const char c : label) data.byte(static_cast<std::uint8_t>(c));
        const Tick automatic=(Tick{1}<<63U)+i+1U;
        data.put(body.contract.identity==automatic ? 0U : body.contract.identity);
        data.byte(static_cast<std::uint8_t>(body.contract.result));
        data.byte(static_cast<std::uint8_t>(body.contract.effects));
        data.put(i-body.representative.index);
        if (body.representative.index==i) shape(*body.original,data);
        data.put(body.references.size());
        for (const Binding ref : body.references) {
            data.put(ref.call.index);
            data.put(ref.callee.index);
        }
        if (!body.references.empty()) {
            data.work(body.cost.expanded);
            data.put(body.cost.invocations);
        }
        if (body.representative.index!=i) continue;
        data.work(stats.work);
        data.put(stats.finish);
        data.put(stats.exposed_wait);
        data.put(stats.exposed_transport);
        data.put(stats.exposed_operands);
        data.put(stats.exposed_control);
        data.put(stats.exposed_capacity);
        data.put(stats.anchors);
        Tick last=0;
        Count location=0U;
        for (const Moment& m : index.timeline_) {
            data.put(m.start-last);
            data.put(stats.finish-m.start-m.tail);
            data.put(stats.finish-m.finish-m.after_result);
            data.put(stats.finish-m.bypass);
            data.byte(static_cast<std::uint8_t>(m.cause));
            if (m.cause==Wait::operand) data.put(location-m.operand_source);
            ++location;
            last=m.start;
        }
        for (const Encoder::Cut& gap : index.cuts_) {
            data.put(gap.left_join);
            data.put(gap.right_join);
        }
        for (const Pressure point : index.pressure_) {
            data.put(point.integer);
            data.put(point.vector);
            data.put(point.unresolved);
        }
        for (const Encoder::Piece& piece : index.pieces_) {
            data.put(piece.end-piece.begin);
            if (!piece.movable) continue;
            data.put(piece.joined);
            data.put(piece.first);
            data.put(piece.last);
            data.put(piece.previous_wall);
            data.put(piece.next_wall);
            data.byte(static_cast<std::uint8_t>(piece.output));
            data.put(piece.middle_change-piece.first_change);
            data.put(piece.end_change-piece.middle_change);
            for (Count k=piece.first_change;k<piece.end_change;++k) {
                const Encoder::Change& change=index.changes_[k];
                data.put(static_cast<Tick>(change.gap)*4U+static_cast<unsigned>(change.bank));
            }
        }
    }
    const Tick sum=checksum(data.bytes);
    for (unsigned shift=0;shift<64U;shift+=8U) data.byte(static_cast<std::uint8_t>(sum>>shift));
    output.swap(data.bytes);
}

Document Image::open(const std::span<const std::uint8_t> bytes) {
    check(bytes.size()>=18U && bytes.size()<=byte_limit);
    Reader data{bytes.first(bytes.size()-8U)};
    Tick stored=0;
    for (unsigned i=0;i<8U;++i) stored|=static_cast<Tick>(bytes[bytes.size()-8U+i])<<(i*8U);
    check(checksum(data.bytes)==stored);
    for (const std::uint8_t v : magic) check(data.byte()==v);
    const std::uint8_t profile=data.byte();
    check(profile<=static_cast<unsigned>(Architecture::x86_64));
    Document result(static_cast<Architecture>(profile));
    Program& program=result.program;
    const Count count=data.length(record_limit);
    check(static_cast<std::size_t>(count)*6U<=data.bytes.size()-data.offset);
    result.labels.reserve(count);
    program.bodies_.reserve(count);
    Count parameters=maximum_sites;
    for (Count id=0;id<count;++id) {
        const Count length=data.length(4096U);
        std::string label{};
        label.reserve(length);
        for (Count c=0;c<length;++c) label.push_back(static_cast<char>(data.byte()));
        result.labels.push_back(std::move(label));
        Program::Body body{};
        const Tick key=data.get(std::numeric_limits<Tick>::max());
        body.contract.identity=key==0U ? (Tick{1}<<63U)+id+1U : key;
        body.contract.result=data.bank();
        const std::uint8_t effect=data.byte();
        check(effect<=static_cast<unsigned>(Effects::independent));
        body.contract.effects=static_cast<Effects>(effect);
        body.representative=Function{id-data.small(id)};
        const bool unique=body.representative.index==id;
        if (unique) {
            body.original=std::make_unique<Tape>();
            recover(*body.original,data,maximum_sites-program.sites_,maximum_operands-program.operands_,parameters);
            ++program.shapes_;
        } else {
            check(program.bodies_[body.representative.index].representative.index==body.representative.index);
        }
        const Tape& tape=unique ? *body.original : program.trace(body.representative);
        check(tape.parameters.size()<=parameters && tape.code.size()<=maximum_sites-program.sites_ &&
              tape.operands.size()<=maximum_operands-program.operands_);
        const Count n=static_cast<Count>(tape.code.size());
        parameters-=static_cast<Count>(tape.parameters.size());
        program.parameters_+=static_cast<Count>(tape.parameters.size());
        program.sites_+=n;
        program.operands_+=static_cast<Count>(tape.operands.size());
        const Count bindings=data.length(n);
        body.references.reserve(bindings);
        Count next_binding=0;
        for (Count i=0;i<bindings;++i) {
            check(id!=0U);
            const Count site=data.small(n-1U);
            check(site>=next_binding);
            next_binding=site+1U;
            const Count target=data.small(id-1U);
            check(tape.code[site].kind==Kind::call || tape.code[site].kind==Kind::fixed_call ||
                  tape.code[site].kind==Kind::ordered_call);
            body.references.push_back(Binding{Site{site},Function{target}});
        }
        if (bindings!=0U) {
            body.cost.expanded=data.work();
            body.cost.invocations=data.get(std::numeric_limits<std::int64_t>::max());
        } else {
            body.cost.invocations=1U;
        }
        if (!unique) {
            body.cost.local=program.bodies_[body.representative.index].cost.local;
            body.cost.local.encoded_bytes=0U;
            if (bindings==0U) body.cost.expanded=body.cost.local.work;
            program.bodies_.push_back(std::move(body));
            continue;
        }
        body.code=std::unique_ptr<Encoder>(new Encoder());
        Encoder& index=*body.code;
        Summary& stats=index.aggregate_;
        stats.sites=n;
        stats.work=data.work();
        stats.finish=data.get();
        stats.exposed_wait=data.get(stats.finish);
        stats.exposed_transport=data.get(stats.finish);
        stats.exposed_operands=data.get(stats.finish);
        stats.exposed_control=data.get(stats.finish);
        stats.exposed_capacity=data.get(stats.finish);
        stats.anchors=data.small(n);
        check(static_cast<std::size_t>(n)*10U<=data.bytes.size()-data.offset);
        index.timeline_.resize(n);
        index.cuts_.resize(n+1U);
        index.pressure_.resize(n+1U);
        Tick previous=0;
        Tick complete=0;
        Tick pace=0;
        Tick ordered=0;
        Count calls=0;
        for (Count i=0;i<n;++i) {
            const Operation& op=tape.code[i];
            Moment& m=index.timeline_[i];
            m.start=previous+data.get(stats.finish-previous);
            check(op.charge<=stats.finish-m.start);
            m.finish=m.start+op.charge;
            complete=std::max(complete,m.finish);
            m.completion=complete;
            m.tail=stats.finish-m.start-data.get(stats.finish-m.start);
            m.after_result=stats.finish-m.finish-data.get(stats.finish-m.finish);
            m.bypass=stats.finish-data.get(stats.finish);
            const std::uint8_t why=data.byte();
            check(why<=static_cast<unsigned>(Wait::drain));
            m.cause=static_cast<Wait>(why);
            if (m.cause==Wait::operand) {
                const Count distance=data.small(i);
                check(distance!=0U);
                m.operand_source=i-distance;
            }
            if (anchor(op.kind)) {
                ++calls;
                check(m.start>=ordered);
                m.wait=m.start-ordered;
                stats.exposed_drain+=m.wait;
                pace+=op.charge;
                ordered=m.finish;
            } else {
                check(m.start>=ordered);
                m.wait=m.start-ordered;
                ordered=m.start;
                if (op.charge>0) ++pace;
            }
            m.balance=static_cast<std::int64_t>(pace)-static_cast<std::int64_t>(m.completion);
            previous=m.start;
        }
        check(calls==stats.anchors && complete==stats.finish);
        check(ordered<=complete);
        stats.terminal_wait=complete-ordered;
        check(stats.exposed_drain<=stats.exposed_wait);
        for (Encoder::Cut& gap : index.cuts_) {
            gap.left_join=data.get();
            gap.right_join=data.get();
            check(gap.left_join<=stats.finish && gap.right_join<=stats.finish);
        }
        for (Pressure& value : index.pressure_) {
            value.integer=data.small(2U*maximum_sites);
            value.vector=data.small(2U*maximum_sites);
            value.unresolved=data.small(2U*maximum_sites);
        }
        index.prepare_maxima();
        index.pieces_.reserve(calls+1U);
        Count start=0;
        for (Count p=0;p<=calls;++p) {
            Encoder::Piece part{};
            part.begin=start;
            part.end=start+data.small(n-start);
            const Tick base=start!=0U ? index.timeline_[start-1U].finish : 0U;
            const Tick end=part.end==n ? stats.finish : index.timeline_[part.end].start;
            check(base<=end);
            part.cost=end-base;
            const Tick rest=stats.finish-end;
            for (Count i=start;i<=part.end;++i) {
                Encoder::Cut& gap=index.cuts_[i];
                gap.piece=p;
                if (i!=start) {
                    check(index.timeline_[i-1U].completion>=base);
                    gap.prefix=index.timeline_[i-1U].completion-base;
                    check(gap.prefix<=part.cost);
                }
                if (i!=part.end) {
                    check(!anchor(tape.code[i].kind) && index.timeline_[i].tail>=rest);
                    gap.suffix=index.timeline_[i].tail-rest;
                    check(gap.suffix<=part.cost);
                }
            }
            if (p<calls) {
                check(part.end<n && anchor(tape.code[part.end].kind));
                const Kind kind=tape.code[part.end].kind;
                part.movable=kind==Kind::call || kind==Kind::cut ||
                             kind==Kind::ordered_call || kind==Kind::external_call;
            } else {
                check(part.end==n);
            }
            if (part.movable) {
                part.joined=data.get(stats.finish);
                part.first=data.small(n);
                part.last=data.small(n);
                part.previous_wall=data.small(n);
                part.next_wall=data.small(n);
                part.output=data.bank();
                check(part.first<=part.end && part.previous_wall<=part.end &&
                      part.last>part.end && part.next_wall>part.end);
                part.first_change=static_cast<Count>(index.changes_.size());
                const Count limit=2U*static_cast<Count>(tape.operands.size());
                part.middle_change=part.first_change+data.length(limit-part.first_change);
                part.end_change=part.middle_change+data.length(limit-part.middle_change);
                for (Count j=part.first_change;j<part.end_change;++j) {
                    const Count value=data.small(4U*n+3U);
                    const Bank bank=static_cast<Bank>(value%4U);
                    check(bank!=Bank::none);
                    const Count at=value/4U;
                    if (j!=part.first_change && j!=part.middle_change) check(at>=index.changes_.back().gap);
                    index.changes_.push_back(Encoder::Change{at,bank});
                }
            }
            index.pieces_.push_back(part);
            start=part.end+1U;
        }
        index.account_storage();
        body.cost.local=stats;
        if (bindings==0U) body.cost.expanded=stats.work;
        program.bodies_.push_back(std::move(body));
    }
    check(data.offset==data.bytes.size());
    return result;
}
} // namespace stx_priroda
