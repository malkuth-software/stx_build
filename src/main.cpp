#include <stx_priroda/flow.hpp>
#include <array>
#include <charconv>
#include <cinttypes>
#include <cstdio>
#include <exception>
#include <limits>
#include <stdexcept>
#include <string_view>

namespace {
using namespace stx_priroda;

void usage() {
    std::puts("stx-priroda encode <arm64|x86_64> <input.flow|-> <new.dna>\n"
              "stx-priroda inspect <file.dna>\n"
              "stx-priroda flow <file.dna>\n"
              "stx-priroda revise <base.dna> <root> <function> <revision.dna> <candidate>\n"
              "stx-priroda ticker <file.dna> <function|all>\n"
              "stx-priroda query <file.dna> <root> [<operation> <function> <arguments>...]\n"
              "With no operation, query reads one request per line until EOF.\n"
              "Operations use zero-based sites and gaps in the original order.\n"
              "  move F SITE GAP     split F GAP CHARGE      piece F GAP COST\n"
              "  extend F SITE COST  retime F SITE COST      edge F SITE SITE LAG\n"
              "  replace F VERSION   limits F SITE           summary F");
}

[[nodiscard]] Tick integer(const std::string_view field) {
    Tick value=0;
    if (field.empty()) throw std::invalid_argument("missing number");
    const char* end=field.data()+field.size();
    const std::from_chars_result read=std::from_chars(field.data(),end,value);
    if (read.ec!=std::errc{} || read.ptr!=end) throw std::invalid_argument("expected unsigned integer");
    return value;
}

[[nodiscard]] Count position(const std::string_view field) {
    const Tick value=integer(field);
    if (value>std::numeric_limits<Count>::max()) throw std::out_of_range("index");
    return static_cast<Count>(value);
}

void report(const Document& doc, const Function function) {
    const FunctionCost item=doc.program.cost(function);
    const Summary& cost=item.local;
    const Work& work=item.expanded;
    const Budget limit=budget(doc.program.architecture());
    const char* arch=doc.program.architecture()==Architecture::arm64 ? "arm64" : "x86_64";
    std::printf("{\"id\":%u,\"architecture\":\"%s\",\"sites\":%u,\"anchors\":%u,"
                "\"finish\":%" PRIu64 ",\"invocations\":%" PRIu64 ",\"unknown_calls\":%u,"
                "\"transform\":%" PRIu64 ",\"transport\":%" PRIu64 ",\"decision\":%" PRIu64 ","
                "\"call_overhead\":%" PRIu64 ",\"opaque\":%" PRIu64 ",\"loads\":%u,\"stores\":%u,"
                "\"local_peak\":[%u,%u,%u],\"register_budget\":[%u,%u],\"local_wait\":%" PRIu64 ","
                "\"operand_wait\":%" PRIu64 ",\"capacity_wait\":%" PRIu64 ","
                "\"control_wait\":%" PRIu64 ",\"memory_order_wait\":%" PRIu64 ","
                "\"drain_wait\":%" PRIu64 ",\"terminal_wait\":%" PRIu64 ","
                "\"index_bytes\":%" PRIu64 ",\"construction_visits\":%" PRIu64 "}\n",
                function.index,arch,cost.sites,cost.anchors,cost.finish,item.invocations,work.unknown_calls,
                work.transform,work.transport,work.decision,work.call,work.opaque,work.loads,work.stores,
                cost.peak.integer,cost.peak.vector,cost.peak.unresolved,limit.integer_values,limit.vector_values,
                cost.exposed_wait,cost.exposed_operands,cost.exposed_capacity,cost.exposed_control,
                cost.exposed_transport,cost.exposed_drain,cost.terminal_wait,cost.encoded_bytes,cost.site_visits);
}

[[nodiscard]] char bank_code(const Bank bank) {
    switch (bank) {
    case Bank::none: return '-';
    case Bank::integer: return 'i';
    case Bank::vector: return 'v';
    case Bank::unknown: return 'u';
    default: throw std::invalid_argument("bank outside the flow format");
    }
}

// Recover exactly the stored physical operand numbers. An image does
// not store the pre-rewrite site identities. A proof also needs the
// solver's new-position to old-site map. Ignore output on any error.
void emit_body(const Document& doc,const Function id) {
    const Program& book=doc.program;
    const Tape& tape=book.trace(id);
    const Contract contract=book.contract(id);
    const std::string& name=doc.labels.at(id.index);
    if (name.empty() || name.find_first_not_of(
        "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_.$-")!=std::string::npos)
        throw std::invalid_argument("unrepresentable label");
    const char* effect=contract.effects==Effects::ordered?"ordered":"independent";
    std::printf("body %s %" PRIu64 " %s %c ",name.c_str(),contract.identity,effect,bank_code(contract.result));
    if (tape.parameters.empty()) std::putchar('-');
    else if (tape.parameters.size()==1U && tape.parameters.front()==Bank::none)
        throw std::invalid_argument("ambiguous parameter bank");
    for (const Bank bank : tape.parameters) std::putchar(bank_code(bank));
    std::putchar('\n');
    const std::span<const Binding> calls=book.bindings(id);
    Count cursor=0;
    Count next=0;
    for (Count i=0;i<tape.code.size();++i) {
        const Operation& op=tape.code[i];
        Tick charge=op.charge;
        const bool bound=next<calls.size() && calls[next].call.index==i;
        if (bound) {
            const Tick child=book.cost(calls[next].callee).local.finish;
            if (child>charge) throw std::logic_error("negative call overhead");
            charge-=child;
        }
        std::printf("%s %c %" PRIu64,label(op.kind),bank_code(op.bank),charge);
        if (bound) {
            std::printf(" @%u",calls[next].callee.index);
            ++next;
        }
        for (;cursor<op.inputs_end;++cursor) {
            const Value value=tape.operands[cursor];
            if (value.id==constant.id) std::fputs(" _",stdout);
            else std::printf(" %u",value.id);
        }
        std::putchar('\n');
    }
    std::fputs("end",stdout);
    if (!tape.exports.empty()) std::printf(" %u",tape.exports.front().id);
    std::putchar('\n');
}

void ticker(const Document& doc, const Function function, const bool many) {
    const Encoder& index=doc.program.body(function);
    const Tape& tape=doc.program.trace(function);
    if (!many || function.index==0U) {
        if (many) std::fputs("body,",stdout);
        std::puts("site,kind,start,finish,completion,charge,wait,wait_source,balance,remaining,other_path,live_integer,live_vector,unresolved,operand_source,hidden_extra,recoverable");
    }
    for (Count i=0;i<tape.code.size();++i) {
        const Moment m=index.at(Site{i});
        const Pressure p=index.live(Gap{i+1U});
        if (many) std::printf("%u,",function.index);
        std::printf("%u,%s,%" PRIu64 ",%" PRIu64 ",%" PRIu64 ",%" PRIu64 ",%" PRIu64
                    ",%s,%" PRId64 ",%" PRIu64 ",%" PRIu64 ",%u,%u,%u,",
                    i,label(tape.code[i].kind),m.start,m.finish,m.completion,tape.code[i].charge,m.wait,cause(m.cause),
                    m.balance,m.tail,m.bypass,p.integer,p.vector,p.unresolved);
        if (m.cause==Wait::operand) std::printf("%u",m.operand_source);
        const Response measure=index.sensitivity(Site{i});
        if (const Sensitivity* range=std::get_if<Sensitivity>(&measure)) {
            std::printf(",%" PRIu64 ",%" PRIu64,(*range).hidden_extra,(*range).recoverable);
        } else {
            std::fputs(",,",stdout);
        }
        std::putchar('\n');
    }
}

void refusal(const Refusal value) {
    std::printf("{\"status\":\"refused\",\"reason\":\"%s\"}\n",reason(value));
}

void query(const Document& doc, const Function root, const std::span<const std::string_view> fields) {
    if (fields.size()<2U) throw std::invalid_argument("request shape");
    const Program& program=doc.program;
    const Function f{position(fields[1])};
    const std::string_view op=fields[0];
    if (op=="summary" && fields.size()==2U) {
        report(doc,f);
        return;
    }
    if (fields.size()<3U) throw std::invalid_argument("missing site");
    const Count id=position(fields[2]);
    if (op=="limits" && fields.size()==3U) {
        const Interval result=program.body(f).limits(Site{id});
        if (const Refusal* error=std::get_if<Refusal>(&result)) {
            refusal(*error);
        } else {
            const Limits range=std::get<Limits>(result);
            std::printf("{\"first_gap\":%u,\"last_gap\":%u}\n",range.first.index,range.last.index);
        }
        return;
    }
    Quote value=Refusal::range;
    if (op=="replace" && fields.size()==3U) {
        value=program.substitute(f,Function{id});
    } else if (op=="move" && fields.size()==4U) {
        value=program.move(f,Site{id},Gap{position(fields[3])});
    } else if (op=="extend" && fields.size()==4U) {
        value=program.extend(f,Site{id},integer(fields[3]));
    } else if (op=="retime" && fields.size()==4U) {
        value=program.retime(f,Site{id},integer(fields[3]));
    } else if (op=="split" && fields.size()==4U) {
        value=program.split(f,Gap{id},integer(fields[3]));
    } else if (op=="piece" && fields.size()==4U) {
        value=program.replace_piece(f,Gap{id},integer(fields[3]));
    } else if (op=="edge" && fields.size()==5U) {
        value=program.edge(f,Site{id},Site{position(fields[3])},integer(fields[4]));
    } else {
        throw std::invalid_argument("unknown request or arity");
    }
    if (const Refusal* error=std::get_if<Refusal>(&value)) {
        refusal(*error);
        return;
    }
    const Price answer=std::get<Price>(value);
    const Tick before=program.cost(root).local.finish;
    const bool symbolic=program.cost(root).expanded.unknown_calls!=0U;
    std::printf("{\"status\":\"priced\",\"basis\":\"%s\",\"before\":%" PRIu64 ",\"after\":%" PRIu64
                ",\"delta\":%" PRId64 ",\"visits\":%" PRIu64 ",\"unknown_calls\":%u",
                symbolic ? "fixed terms cancel" : "modeled",before,answer.finish,answer.delta,program.visits(f),
                program.cost(root).expanded.unknown_calls);
    if (op=="move") {
        const Encoder& index=program.body(f);
        const Inventory raw=index.move_pressure(Site{id},Gap{position(fields[3])});
        const Pressure live=std::get<Pressure>(raw);
        const Pressure old=std::get<Pressure>(index.carried(Site{id},Gap{id}));
        const Pressure now=std::get<Pressure>(index.carried(Site{id},Gap{position(fields[3])}));
        std::printf(",\"carried_before\":[%u,%u,%u],\"carried_after\":[%u,%u,%u]",
                    old.integer,old.vector,old.unresolved,now.integer,now.vector,now.unresolved);
        const Budget cap=budget(program.architecture());
        const bool holds=live.integer<=cap.integer_values && live.vector<=cap.vector_values && !live.unresolved;
        std::printf(",\"caller_peak\":[%u,%u,%u],\"within_known_budget\":%s",
                    live.integer,live.vector,live.unresolved,holds ? "true" : "false");
    }
    std::puts("}");
}

void requests(const Document& doc, const Function root) {
    std::array<char,1024> buffer{};
    while (std::fgets(buffer.data(),static_cast<int>(buffer.size()),stdin)!=nullptr) {
        std::string_view line(buffer.data());
        if (!line.empty() && line.back()=='\n') line.remove_suffix(1);
        else if (!std::feof(stdin)) throw std::invalid_argument("incomplete request");
        std::array<std::string_view,5> fields{};
        std::size_t n=0;
        while (!line.empty()) {
            const std::size_t i=line.find_first_not_of(" \t\r");
            if (i==std::string_view::npos) break;
            if (n==fields.size()) throw std::invalid_argument("excess fields");
            line.remove_prefix(i);
            fields[n]=line.substr(0,line.find_first_of(" \t\r"));
            line.remove_prefix(fields[n].size());
            ++n;
        }
        if (n==0U) continue;
        query(doc,root,std::span<const std::string_view>(fields.data(),n));
        if (std::fflush(stdout)!=0) throw std::runtime_error("output failed");
    }
    if (std::ferror(stdin)!=0) throw std::invalid_argument("incomplete request");
}

int run(const int argc, char** argv) {
    if (argc==1 || std::string_view(argv[1])=="--help") {
        usage();
        return 0;
    }
    if (argc<3) return 2;
    const std::string_view mode(argv[1]);
    if (mode=="encode" && argc==5) {
        const Architecture arch=architecture(argv[2]);
        const Document input=read_flow(argv[3],arch);
        const std::size_t size=write_image(input,argv[4]);
        std::printf("{\"format\":\"priroda.3\",\"bodies\":%u,\"encodings\":%u,\"bytes\":%zu}\n",
                    input.program.size(),input.program.shapes(),size);
        return 0;
    }
    Document doc=read_image(argv[2]);
    if (mode=="flow" && argc==3) {
        std::puts("stx.flow.1");
        for (Count i=0;i<doc.program.size();++i) emit_body(doc,Function{i});
        return 0;
    }
    if (mode=="inspect" && argc==3) {
        for (Count i=0;i<doc.program.size();++i) report(doc,Function{i});
        return 0;
    }
    if (argc<4) return 2;
    if (mode=="ticker" && argc==4 && std::string_view(argv[3])=="all") {
        for (Count i=0;i<doc.program.size();++i) ticker(doc,Function{i},true);
        return 0;
    }
    const Function root{position(argv[3])};
    if (mode=="revise" && argc==7) {
        doc.program.select(root);
        const Function target{position(argv[4])};
        const Document revisions=read_image(argv[5]);
        const Function alternative{position(argv[6])};
        const Quote value=doc.program.substitute(target,revisions.program,alternative);
        if (const Refusal* error=std::get_if<Refusal>(&value)) {
            refusal(*error);
            return 0;
        }
        const Price answer=std::get<Price>(value);
        const Tick weight=doc.program.visits(target);
        std::printf("{\"status\":\"priced\",\"before\":%" PRIu64 ",\"after\":%" PRIu64
                    ",\"delta\":%" PRId64 ",\"visits\":%" PRIu64 ",\"unknown_calls\":%u}\n",
                    doc.program.cost(root).local.finish,answer.finish,answer.delta,weight,
                    doc.program.cost(root).expanded.unknown_calls);
        return 0;
    }
    if (mode=="ticker" && argc==4) {
        ticker(doc,root,false);
        return 0;
    }
    if (mode!="query" || argc>9) return 2;
    doc.program.select(root);
    if (argc==4) {
        requests(doc,root);
    } else {
        std::array<std::string_view,5> fields{};
        for (int i=4;i<argc;++i) fields[static_cast<std::size_t>(i-4)]=argv[i];
        query(doc,root,std::span<const std::string_view>(fields.data(),static_cast<std::size_t>(argc-4)));
    }
    return 0;
}
}

int main(const int argc, char** argv) {
    try {
        const int status=run(argc,argv);
        if (status==2) usage();
        if (std::fflush(stdout)!=0) return 1;
        return status;
    } catch (const std::exception& error) {
        std::fprintf(stderr,"stx-priroda: %s\n",error.what());
        return 1;
    }
}
