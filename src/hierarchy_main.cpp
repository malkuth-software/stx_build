#include <stx_priroda/hierarchy.hpp>
#include <stx_priroda/flow.hpp>
#include <charconv>
#include <cinttypes>
#include <cstdio>
#include <exception>
#include <limits>
#include <optional>
#include <stdexcept>
#include <string_view>
#include <utility>

namespace {
using namespace stx_priroda;
using namespace stx_priroda::hierarchy;
constexpr Count all=std::numeric_limits<Count>::max();

[[nodiscard]] Count number(const std::string_view text) {
    const char* end=text.data()+text.size();
    Count value{};
    const std::from_chars_result parsed=std::from_chars(text.data(),end,value);
    if (parsed.ec!=std::errc{} || parsed.ptr!=end || value==all) throw std::invalid_argument("invalid body");
    return value;
}

void verify(const Program& graph,const Function id,const hierarchy::Price price,const Tick expected_wait) {
    const Expansion actual=expand(graph,id,4000000U);
    if (actual.finish!=price.elapsed || actual.invocations!=graph.cost(id).invocations ||
        actual.waits!=expected_wait || actual.peak.integer!=price.peak.integer ||
        actual.peak.vector!=price.peak.vector || actual.peak.unresolved!=price.peak.unresolved) {
        std::fprintf(stderr,"independent replay failed at body %u\n",id.index);
        throw std::logic_error("different expanded price or pressure");
    }
}

// Optional stdin contract, one numeric triple per line. Input never
// selects a different callee or changes the body that will be replayed.
void read_guidance(std::vector<Hint>& destination) {
    std::array<char,96> buffer{};
    while (std::fgets(buffer.data(),static_cast<int>(buffer.size()),stdin)) {
        const std::string_view text(buffer.data());
        if (text.empty() || text.back()!='\n' || destination.size()>=maximum_sites)
            throw std::length_error("invalid guidance line");
        const std::size_t first=text.find(' ');
        const std::size_t last=text.rfind(' ');
        if (first==std::string_view::npos || first==last) throw std::invalid_argument("expected triple");
        const Function body{number(text.substr(0,first))};
        const Site site{number(text.substr(first+1U,last-first-1U))};
        const Count ticks=number(text.substr(last+1U,text.size()-last-2U));
        destination.push_back(Hint{body,site,ticks});
    }
    if (std::ferror(stdin)!=0) throw std::runtime_error("incomplete guidance");
}

void level(const Level& row) {
    std::printf("{\"windows\":%u,\"blocked\":%u,\"changed\":%u,\"accepted\":%u}",
                row.proposed,row.blocked,row.reordered,row.committed);
}

void frames(const hierarchy::Price& price,const Budget limits,const Count opaque) {
    const Frames& f=price.frames;
    const Pressure local=f.local_peak;
    const bool complete=!opaque && !local.unresolved &&
                        local.integer<=limits.integer_values && local.vector<=limits.vector_values;
    std::printf("{\"local_peak\":[%u,%u,%u],\"complete\":%s,\"pairs\":",
                local.integer,local.vector,local.unresolved,complete?"true":"false");
    if (complete) std::printf("[%" PRIu64 ",%" PRIu64 "]",f.integer_pairs,f.vector_pairs);
    else std::fputs("null",stdout);
    std::putchar('}');
}

void show(const Document& document,const Solution& result,const Function id,
          const bool checked,const Storage storage,const Depth depth) {
    const Record& r=result.records[id.index];
    const FunctionCost full=result.program.cost(id);
    const char* name=document.labels.at(id.index).c_str();
    const Pressure& old=r.original.peak;
    const Pressure& peak=r.selected.peak;
    const Budget limits=budget(document.program.architecture());
    const bool fits=peak.integer<=limits.integer_values && peak.vector<=limits.vector_values && !peak.unresolved;
    std::printf("{\"body\":%u,\"label\":\"%s\",\"depth\":%u,\"invocations\":%" PRIu64
                ",\"opaque\":%u,\"sites\":%u,\"before\":%" PRIu64 ",\"inherited\":%" PRIu64
                ",\"micro\":%" PRIu64 ",\"groups\":%" PRIu64 ",\"after\":%" PRIu64
                ",\"own_before\":%" PRIu64 ",\"own_after\":%" PRIu64
                ",\"wait_before\":%" PRIu64 ",\"wait_after\":%" PRIu64
                ",\"peak_before\":[%u,%u,%u],\"peak_after\":[%u,%u,%u],\"fits_known\":%s,"
                "\"call_moves\":%u,\"verified\":%s,\"semantic_permission\":false,\"leaves\":",
                id.index,name,r.depth,full.invocations,r.opaque,full.local.sites,r.original.elapsed,
                r.inherited.elapsed,r.micro.elapsed,r.regions.elapsed,r.selected.elapsed,
                r.original.elapsed-r.child_before,r.selected.elapsed-r.child_after,
                r.waits_before,r.waits_after,old.integer,old.vector,old.unresolved,
                peak.integer,peak.vector,peak.unresolved,fits?"true":"false",r.call_moves,checked?"true":"false");
    level(r.leaves);
    std::fputs(",\"islands\":",stdout);
    level(r.groups);
    if (depth==Depth::strands) {
        std::printf(",\"strands\":%" PRIu64 ",\"stalls\":",r.strands.elapsed);
        level(r.stalls);
        const std::optional<Tick> upper=r.cost.upper();
        std::printf(",\"cost\":[%" PRIu64 ",",r.cost.lower());
        if (upper) std::printf("%" PRIu64 "]",*upper);
        else std::fputs("null]",stdout);
    }
    std::fputs(",\"calls\":",stdout);
    level(r.calls);
    if (storage==Storage::save_across_calls) {
        std::fputs(",\"frames_before\":",stdout);
        frames(r.original,limits,r.opaque);
        std::fputs(",\"frames_after\":",stdout);
        frames(r.selected,limits,r.opaque);
    }
    const Pressure minimum=r.minimum.peak;
    const bool time_ok=fits && r.opaque==0U && r.minimum.elapsed==r.selected.elapsed;
    const bool joint=time_ok && peak.integer==minimum.integer && peak.vector==minimum.vector;
    std::printf(",\"time_bound\":%" PRIu64 ",\"peak_bound\":[%u,%u,%u],"
                "\"finish_certified\":%s,\"joint_certified\":%s",
                r.minimum.elapsed,minimum.integer,minimum.vector,minimum.unresolved,
                time_ok?"true":"false",joint?"true":"false");
    std::printf(",\"guided\":%u,\"read_only\":%s,\"tightened_calls\":%u,\"bindings\":[",
                r.guided,r.read_only?"true":"false",r.tightened_calls);
    bool first=true;
    for (const Binding b : result.program.bindings(id)) {
        if (!first) std::putchar(',');
        std::printf("[%u,%u]",b.call.index,b.callee.index);
        first=false;
    }
    std::fputs("],\"order\":[",stdout);
    first=true;
    for (const Site pos : r.order) {
        if (!first) std::putchar(',');
        std::printf("%u",pos.index);
        first=false;
    }
    std::puts("]}");
}

int run(const int argc,char** argv) {
    if (argc<3) {
        std::fputs("usage: stx-hierarchy arm64|x86_64 FILE.flow [--body N] [--verify] [--guide] [--frames] [--strands] [--save NEW.dna]\n",stderr);
        return 2;
    }
    const Architecture arch=architecture(argv[1]);
    Count selected=all;
    bool checked=false;
    bool guided=false;
    Storage storage=Storage::resident;
    Depth depth=Depth::islands;
    const char* output=nullptr;
    for (int i=3;i<argc;++i) {
        const std::string_view option(argv[i]);
        if (option=="--verify") checked=true;
        else if (option=="--frames") storage=Storage::save_across_calls;
        else if (option=="--strands") depth=Depth::strands;
        else if (option=="--guide") guided=true;
        else if (option=="--body" && i+1<argc) {
            ++i;
            selected=number(argv[i]);
        } else if (option=="--save" && i+1<argc) {
            ++i;
            output=argv[i];
        } else throw std::invalid_argument("unknown option");
    }
    if (guided && std::string_view(argv[2])=="-") throw std::invalid_argument("stdin already in use");
    Document doc=read_flow(argv[2],arch);
    if (selected!=all && selected>=doc.program.size()) throw std::out_of_range("missing body");
    std::vector<Hint> hints{};
    if (guided) read_guidance(hints);
    Solution solution=solve(doc.program,hints,storage,depth);
    for (Count i=0;i<doc.program.size();++i) {
        if (selected!=all && selected!=i) continue;
        const Function id{i};
        if (checked) {
            const Record& row=solution.records[i];
            verify(doc.program,id,row.original,row.waits_before);
            verify(solution.program,id,row.selected,row.waits_after);
        }
        show(doc,solution,id,checked,storage,depth);
    }
    if (output) {
        doc.program=std::move(solution.program);
        const std::size_t size=write_image(doc,output);
        if (!size) throw std::runtime_error("empty image");
    }
    return 0;
}
}

int main(const int argc,char** argv) {
    try {
        const int status=run(argc,argv);
        if (std::fflush(stdout)!=0 || std::ferror(stdout)) return 1;
        return status;
    } catch (const std::exception& error) {
        std::fprintf(stderr,"stx-hierarchy: %s\n",error.what());
        return 1;
    }
}
