#include <stx_priroda/stalls.hpp>
#include "scenes.hpp"

#include <algorithm>
#include <array>
#include <cinttypes>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <stdexcept>
#include <string_view>

// Small windows, the size most real ones have.
//   priroda-windows digest SEED SCENES   one number for every order chosen
//   priroda-windows time ARCH SITES SEED SCENES ROUNDS
namespace {
using namespace stx_priroda;
using stalls::Grain;
using stalls::Proposal;
using stalls_study::Disorder;
using stalls_study::Scene;
using stalls_study::Shape;
using stalls_study::Stream;

[[nodiscard]] Count number(const char* text) {
    const long value=std::strtol(text,nullptr,10);
    if (value<0) throw std::invalid_argument("number");
    return static_cast<Count>(value);
}

void fold(std::uint64_t& digest,const std::uint64_t value) noexcept {
    digest=(digest^value)*0x100000001b3ULL;
    digest^=digest>>29U;
}

void take(std::uint64_t& digest,const Proposal& result) {
    fold(digest,result.order.size());
    for (const Site site : result.order) fold(digest,site.index);
    fold(digest,result.after.time.lower());
    fold(digest,result.after.stretch);
    fold(digest,result.after.peak.integer);
    fold(digest,result.after.peak.vector);
}

// The scene, with a branch or a marker here and there if asked, so windows
// also start late and end open.
[[nodiscard]] Tape broken(const Tape& source,Stream& stream) {
    Tape tape{};
    tape.parameters=source.parameters;
    const Count args=static_cast<Count>(tape.parameters.size());
    std::vector<Value> name(args+source.code.size());
    for (Count i=0U;i<args;++i) name[i]=Value{i};
    std::vector<Value> inputs{};
    Count begin=0U;
    for (Count i=0U;i<source.code.size();++i) {
        const Operation& op=source.code[i];
        const Count pick=stream.choose(36U);
        if (pick==0U) static_cast<void>(tape.append(Kind::branch,Bank::none,1U,{}));
        if (pick==1U) static_cast<void>(tape.append(Kind::marker,Bank::none,0U,{}));
        if (pick==2U) static_cast<void>(tape.append(Kind::cut,Bank::none,0U,{}));
        inputs.clear();
        for (Count k=begin;k<op.inputs_end;++k) {
            const Value v=source.operands[k];
            inputs.push_back(v.id==constant.id?v:name[v.id]);
        }
        begin=op.inputs_end;
        name[args+i]=tape.append(op.kind,op.bank,op.charge,inputs);
    }
    for (const Value v : source.exports) tape.exports.push_back(name[v.id]);
    return tape;
}

void digest(const Count seed,const Count scenes) {
    constexpr std::array<Count,7> sizes{3U,10U,17U,30U,64U,100U,300U};
    std::array<std::uint64_t,3> sums{0xcbf29ce484222325ULL,0xcbf29ce484222325ULL,0xcbf29ce484222325ULL};
    std::uint64_t changed=0U;
    std::uint64_t cases=0U;
    for (Count s=0U;s<scenes;++s) {
        const Architecture architecture=s%2U?Architecture::arm64:Architecture::x86_64;
        const Shape shape{architecture,sizes[s%sizes.size()],60U+s%4U*10U,0U,s%3U!=0U};
        const Scene scene=stalls_study::plant(shape,seed+s);
        const Disorder kind=s%5U==4U?Disorder::shuffle:Disorder::drift;
        const Tape flat=stalls::rearranged(scene.planted,
                            stalls_study::disorder(scene,architecture,kind,s%5U*12U,seed+s));
        Stream stream{seed+s};
        const Tape open=broken(flat,stream);
        for (Count form=0U;form<3U;++form) {
            const Tape& tape=form==1U?open:flat;
            std::vector<Bound> services{};
            for (const Operation& op : tape.code) {
                if (form!=2U) break;
                const bool load=op.kind==Kind::load;
                if (load && stream.chance(20U)) services.push_back(Bound::at_least(op.charge));
                else if (load && stream.chance(20U)) services.push_back(Bound::within(op.charge,9U));
                else services.push_back(Bound::exact(op.charge));
            }
            for (const Grain grain : {Grain::site,Grain::block}) {
                const Proposal result=stalls::propose(tape,architecture,grain,services);
                take(sums[form],result);
                changed+=static_cast<std::uint64_t>(!result.order.empty());
                ++cases;
            }
        }
    }
    std::printf("plain %016" PRIx64 " open %016" PRIx64 " uncertain %016" PRIx64 " new %" PRIu64 " of %" PRIu64 "\n",
                sums[0],sums[1],sums[2],changed,cases);
}

// Processor time of this thread, so waiting for a busy machine is left out.
// Sharing a core still counts.
[[nodiscard]] double now() {
    std::timespec at{};
    if (clock_gettime(CLOCK_THREAD_CPUTIME_ID,&at)) throw std::runtime_error("clock");
    const double result=static_cast<double>(at.tv_sec)*1e9+static_cast<double>(at.tv_nsec);
    return result;
}

// A window as a compiler would hold it.
struct Held {
    std::vector<stalls::Row> rows{};
    std::vector<stalls::Edge> edges{};
    std::vector<stalls::LiveIn> live_in{};
    std::vector<stalls::LiveOut> live_out{};
    stalls::Graph graph{};
};

[[nodiscard]] Held hold(const Tape& tape,const Architecture architecture) {
    const Encoder model(tape,architecture);
    stalls::Extract extract(tape,model,architecture,{});
    Held held{};
    held.graph=extract.graph(0U,static_cast<Count>(tape.code.size()));
    held.rows.assign(held.graph.rows.begin(),held.graph.rows.end());
    held.edges.assign(held.graph.edges.begin(),held.graph.edges.end());
    held.live_in.assign(held.graph.live_in.begin(),held.graph.live_in.end());
    held.live_out.assign(held.graph.live_out.begin(),held.graph.live_out.end());
    held.graph.rows=held.rows;
    held.graph.edges=held.edges;
    held.graph.live_in=held.live_in;
    held.graph.live_out=held.live_out;
    return held;
}

// Seven windows in eight arrive in the planted order, which already meets
// the bound. The eighth has drifted.
void time(const Architecture architecture,const Count sites,const Count seed,const Count scenes,
          const Count rounds) {
    std::array<std::vector<Tape>,2> tapes{};
    std::array<std::uint64_t,2> size{};
    for (Count s=0U;s<scenes;++s) {
        const Scene scene=stalls_study::plant(Shape{architecture,sites,80U,0U,true},seed+s);
        if (scene.planted.code.size()<2U) continue;
        const Count kind=static_cast<Count>(s%8U==0U);
        const Count sweeps=kind?64U:0U;
        tapes[kind].push_back(stalls::rearranged(scene.planted,
            stalls_study::disorder(scene,architecture,Disorder::drift,sweeps,seed+s)));
        size[kind]+=tapes[kind].back().code.size();
    }
    std::array<double,2> best{1e300,1e300};
    Count changed=0U;
    for (Count round=0U;round<rounds;++round) {
        for (std::size_t kind=0U;kind<2U;++kind) {
            changed=0U;
            const double start=now();
            for (const Tape& tape : tapes[kind])
                changed+=static_cast<Count>(!stalls::propose(tape,architecture,Grain::site).order.empty());
            best[kind]=std::min(best[kind],now()-start);
        }
    }
    std::array<std::vector<Held>,2> graphs{};
    for (std::size_t kind=0U;kind<2U;++kind)
        for (const Tape& tape : tapes[kind]) graphs[kind].push_back(hold(tape,architecture));
    stalls::Planner planner{};
    std::array<double,2> bare{1e300,1e300};
    for (Count round=0U;round<rounds;++round) {
        for (std::size_t kind=0U;kind<2U;++kind) {
            const double start=now();
            for (const Held& held : graphs[kind])
                static_cast<void>(planner.order(held.graph,Grain::site));
            bare[kind]=std::min(bare[kind],now()-start);
        }
    }
    const char* name=architecture==Architecture::arm64?"arm64":"x86_64";
    std::printf("graph %s sites %u: mix %.0f ns/site, at the bound %.0f, drifted %.0f\n",name,sites,
                (bare[0]+bare[1])/static_cast<double>(size[0]+size[1]),bare[0]/static_cast<double>(size[0]),
                bare[1]/static_cast<double>(size[1]));
    std::printf("tape %s sites %u: mix %.0f ns/site, at the bound %.0f, drifted %.0f (%u of %zu improved)\n",
                name,sites,
                (best[0]+best[1])/static_cast<double>(size[0]+size[1]),best[0]/static_cast<double>(size[0]),
                best[1]/static_cast<double>(size[1]),changed,tapes[1].size());
}
} // namespace

int main(const int argc,char** argv) {
    try {
        const std::string_view mode=argc>1?argv[1]:"";
        if (mode=="digest" && argc==4) digest(number(argv[2]),number(argv[3]));
        else if (mode=="time" && argc==7) {
            const Architecture architecture=std::string_view(argv[2])=="arm64"?Architecture::arm64:Architecture::x86_64;
            time(architecture,number(argv[3]),number(argv[4]),number(argv[5]),number(argv[6]));
        } else {
            std::fputs("usage: priroda-windows digest SEED SCENES | time ARCH SITES SEED SCENES ROUNDS\n",stderr);
            return 2;
        }
        return 0;
    } catch (const std::exception& error) {
        std::fprintf(stderr,"priroda-windows: %s\n",error.what());
        return 1;
    }
}
