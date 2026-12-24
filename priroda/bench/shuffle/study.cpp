#include "cases.hpp"
#include <algorithm>
#include <array>
#include <charconv>
#include <chrono>
#include <cinttypes>
#include <cstdio>
#include <limits>
#include <stdexcept>
#include <string_view>

namespace {
using namespace shuffle_study;
using Clock=std::chrono::steady_clock;
using dispatch::Policy;
using dispatch::Scene;
using dispatch::Result;
using Wide=std::uint64_t;
constexpr Count batch=200;
constexpr std::array<Architecture,2> machines{Architecture::arm64,Architecture::x86_64};
constexpr std::array<Policy,3> policies{Policy::longest,Policy::conserve,Policy::slack};
constexpr std::array<const char*,3> labels{"longest","conserve","slack"};

struct Bin {
    Count size{};
    Count feasible_input{};
    Count input_optimal{};
    Count input_joint{};
    Count optimal{};
    Count joint{};
    Count recovered{};
    Count repaired{};
    Count already_kept{};
    Count joint_recovered{};
    Count complete{};
    Count matched_witness{};
    Count improved{};
    Count regressed{};
    Count lower_peak{};
    Count higher_peak{};
    Count over{};
    Count near{};
    Count worst_gap{};
    Count worst_id{};
    Wide summed_input{};
    Wide summed_output{};
    Wide summed_bound{};
    Wide summed_peak{};
    Wide summed_witness{};
    Wide work{};
    Wide forks{};
    Wide order_tag{};
};

// No graph construction, grading, allocation or output inside a timed batch.
// Keep the complete order to make every decision observable after the clock.
struct Series {
    std::vector<Wide> cold{};
    std::vector<Wide> warm{};
    std::vector<Wide> single{};
    std::array<Bin,strata> bins{};
    Count first_miss{std::numeric_limits<Count>::max()};
    Count first_block{std::numeric_limits<Count>::max()};
    Count first_regression{std::numeric_limits<Count>::max()};
    void reserve(const Count count) {
        cold.reserve(count);
        warm.reserve(count);
        single.reserve(count);
    }
};

struct Workspace {
    std::array<Case,batch> cases{};
    std::array<Result,batch> measured{};
    std::array<Result,batch> repeated{};
    std::array<Scene,batch> plans{};
    Scene scratch{};
};

[[nodiscard]] bool same(const Result& a,const Result& b) {
    if (a.index()!=b.index()) return false;
    if (std::holds_alternative<dispatch::Failure>(a)) {
        const bool ok=std::get<dispatch::Failure>(a)==std::get<dispatch::Failure>(b);
        return ok;
    }
    const Order& x=std::get<Order>(a);
    const Order& y=std::get<Order>(b);
    if (x.length!=y.length || x.finish!=y.finish || x.peak.integer!=y.peak.integer ||
        x.peak.vector!=y.peak.vector || x.peak.unresolved!=y.peak.unresolved) return false;
    for (Count i=0;i<x.length;++i) {
        if (x.sites[i].index!=y.sites[i].index) return false;
    }
    return true;
}

void inspect(const Count number,const Case& item,const Count model,const Result& result,
             Series& series,const bool full) {
    const Architecture arch=machines[model];
    const Check& evidence=item.evidence[model];
    const Budget limits=budget(arch);
    const Count floor=static_cast<Count>(item.scrambled.parameters.size());
    const bool feasible=evidence.input.peak<=limits.integer_values;
    const bool optimal=feasible && evidence.input.finish==evidence.bound;
    const bool joint=optimal && evidence.input.peak==floor;
    Bin& bin=series.bins[number%strata];
    ++bin.size;
    bin.feasible_input+=static_cast<Count>(feasible);
    bin.input_optimal+=static_cast<Count>(optimal);
    bin.input_joint+=static_cast<Count>(joint);
    bin.forks+=item.forks;
    if (std::holds_alternative<dispatch::Failure>(result)) {
        if (std::get<dispatch::Failure>(result)!=dispatch::Failure::storage)
            throw std::logic_error("unexpected failure");
        series.first_block=std::min(series.first_block,number);
        return;
    }
    const Order& plan=std::get<Order>(result);
    const Cost observed=replay(item.scrambled,plan,arch);
    if (plan.finish!=observed.finish || plan.peak.integer!=observed.peak ||
        observed.finish<evidence.bound || observed.peak<floor || observed.peak>limits.integer_values ||
        plan.peak.vector || plan.peak.unresolved) throw std::logic_error("invalid dispatch");
    if (full || number%997U==0U) independent_check(item.scrambled,plan,arch);
    ++bin.complete;
    const Count gap=observed.finish-evidence.bound;
    const bool matched=gap==0U;
    const bool both=matched && observed.peak==floor;
    bin.optimal+=static_cast<Count>(matched);
    bin.joint+=static_cast<Count>(both);
    bin.recovered+=static_cast<Count>(matched && !optimal);
    bin.repaired+=static_cast<Count>(!feasible);
    bin.already_kept+=static_cast<Count>(matched && optimal);
    bin.joint_recovered+=static_cast<Count>(both && !joint);
    bin.matched_witness+=static_cast<Count>(observed.finish<=evidence.witness.finish);
    bin.improved+=static_cast<Count>(feasible && observed.finish<evidence.input.finish);
    const bool regression=feasible && observed.finish>evidence.input.finish;
    bin.regressed+=static_cast<Count>(regression);
    bin.lower_peak+=static_cast<Count>(observed.peak<evidence.input.peak);
    bin.higher_peak+=static_cast<Count>(observed.peak>evidence.input.peak);
    bin.over+=static_cast<Count>(observed.finish>evidence.witness.finish);
    bin.near+=static_cast<Count>(gap<=1U);
    if (gap>bin.worst_gap) {
        bin.worst_gap=gap;
        bin.worst_id=number;
    }
    if (gap!=0U) series.first_miss=std::min(series.first_miss,number);
    if (regression) series.first_regression=std::min(series.first_regression,number);
    bin.summed_bound+=evidence.bound;
    bin.summed_input+=evidence.input.finish;
    bin.summed_output+=observed.finish;
    bin.summed_peak+=observed.peak;
    bin.summed_witness+=evidence.witness.finish;
    for (const Operation& job : item.scrambled.code) bin.work+=job.charge;
    for (Count i=0;i<plan.length;++i) bin.order_tag=bin.order_tag*131U+plan.sites[i].index+1U;
}

[[nodiscard]] Wide elapsed(const Clock::time_point start) {
    const Clock::time_point end=Clock::now();
    const std::chrono::nanoseconds ns=std::chrono::duration_cast<std::chrono::nanoseconds>(end-start);
    const Wide cost=static_cast<Wide>(ns.count());
    return cost;
}

void benchmark(Workspace& data,const Count model,const Policy policy,const Count first,
               Series& series,const bool full) {
    const Architecture arch=machines[model];
    const Clock::time_point begin=Clock::now();
    for (Count k=0;k<batch;++k) {
        const dispatch::Validation status=data.scratch.prepare(data.cases[k].scrambled);
        if (std::holds_alternative<dispatch::Failure>(status)) throw std::logic_error("input rejected");
        data.measured[k]=data.scratch.schedule(arch,policy);
    }
    series.cold.push_back(elapsed(begin));
    const Clock::time_point hot=Clock::now();
    for (Count k=0;k<batch;++k) data.repeated[k]=data.plans[k].schedule(arch,policy);
    series.warm.push_back(elapsed(hot));
    const Count example=((first/batch)*73U)%batch;
    const Clock::time_point once=Clock::now();
    const dispatch::Validation status=data.scratch.prepare(data.cases[example].scrambled);
    const Result single=data.scratch.schedule(arch,policy);
    series.single.push_back(elapsed(once));
    if (!std::holds_alternative<std::monostate>(status) || !same(single,data.measured[example]))
        throw std::logic_error("isolated result differs");
    for (Count k=0;k<batch;++k) {
        if (!same(data.repeated[k],data.measured[k])) throw std::logic_error("unstable dispatch");
        inspect(first+k,data.cases[k],model,data.measured[k],series,full);
    }
}

void emit_bin(const Bin& b,const Count n) {
    std::printf("bin,%u",n);
    const std::array<Wide,27> cells{
        b.size,b.feasible_input,b.input_optimal,b.input_joint,b.optimal,b.joint,
        b.recovered,b.repaired,b.already_kept,b.joint_recovered,b.complete,
        b.matched_witness,b.improved,b.regressed,b.lower_peak,b.higher_peak,b.over,b.near,
        b.worst_gap,b.worst_id,b.summed_input,b.summed_output,b.summed_bound,b.summed_peak,
        b.summed_witness,b.work,b.forks
    };
    for (const Wide v : cells) std::printf(",%" PRIu64,v);
    std::printf(",%" PRIu64 "\n",b.order_tag);
}

void emit_series(const std::string_view label,std::vector<Wide>& samples,const Count divisor) {
    std::sort(samples.begin(),samples.end());
    Wide total=0;
    for (const Wide cost : samples) total+=cost;
    std::printf("time,%.*s,%zu,%u,%" PRIu64,static_cast<int>(label.size()),label.data(),samples.size(),divisor,total);
    for (const Count percentile : {50U,90U,95U,99U,100U}) {
        const std::size_t index=(samples.size()*percentile+99U)/100U-1U;
        std::printf(",%" PRIu64,samples[index]);
    }
    std::putchar('\n');
}

[[nodiscard]] Wide number(const std::string_view text) {
    Wide value=0U;
    const char* end=text.data()+text.size();
    const std::from_chars_result result=std::from_chars(text.data(),end,value);
    if (result.ec!=std::errc{} || result.ptr!=end) throw std::invalid_argument("expected number");
    return value;
}

void exclude_pilot(Identities& history,const Population group,const Count count) {
    Identities pilot(count);
    Generator factory(group,count,11799U,pilot);
    Case sample{};
    for (Count i=0;i<count;++i) {
        factory.next(i,sample);
        const bool inserted=history.insert(sample.geometry);
        static_cast<void>(inserted);
    }
}

void run(const Population group,const Count count,const Wide seed,const bool full,Identities& history) {
    Generator factory(group,count,seed,history);
    std::vector<Workspace> storage(1);
    Workspace& data=storage.front();
    std::array<std::array<Series,3>,2> results{};
    for (std::array<Series,3>& row : results) for (Series& s : row) s.reserve(count/batch);
    for (Count offset=0;offset<count;offset+=batch) {
        for (Count j=0;j<batch;++j) {
            factory.next(offset+j,data.cases[j]);
            const dispatch::Validation status=data.plans[j].prepare(data.cases[j].scrambled);
            if (!std::holds_alternative<std::monostate>(status)) throw std::logic_error("invalid sample");
        }
        for (Count a=0;a<2U;++a) {
            const Count machine=(a+offset/batch)%2U;
            for (Count k=0;k<3U;++k) {
                const Count p=(k+offset/batch)%3U;
                benchmark(data,machine,policies[p],offset,results[machine][p],full);
            }
        }
        if ((offset+batch)%100000U==0U) {
            std::fprintf(stderr,"%s %u/%u\n",group==Population::open?"open":"certified",offset+batch,count);
        }
    }
    const SampleCounts detail=factory.counts();
    std::printf("sample,%s,%u,%" PRIu64 ",%" PRIu64 ",%" PRIu64 ",%" PRIu64 ",%" PRIu64 ",%" PRIu64 ",%s\n",
                group==Population::open?"open":"certified",count,seed,detail.proposals,detail.discarded,
                detail.duplicate,detail.identity,detail.digest,full?"all":"sample");
    std::puts("fields,length,count,feasible_input,input_optimal,input_joint,optimal,joint,recovered,repaired,"
              "kept,joint_recovered,complete,met_witness,improved,regressed,lower_peak,higher_peak,over,near,"
              "worst_gap,worst_id,input_time,output_time,bound_time,peak,witness_time,work,forks,order_tag");
    for (Count i=0;i<2U;++i) {
        for (Count p=0;p<3U;++p) {
            Series& series=results[i][p];
            std::printf("series,%s,%s,%u,%u,%u\n",i?"x86_64":"arm64",labels[p],
                        series.first_miss,series.first_block,series.first_regression);
            for (Count k=0;k<strata;++k) emit_bin(series.bins[k],first_size+k);
            emit_series("full",series.cold,batch);
            emit_series("warm",series.warm,batch);
            emit_series("single",series.single,1U);
        }
    }
    if (std::fflush(stdout)!=0 || std::ferror(stdout)) throw std::runtime_error("study output");
}
}

int main(const int argc,char** argv) {
    if (argc!=5) {
        std::fputs("usage: priroda-million paired|certified|open COUNT SEED all|sample\n",stderr);
        return 2;
    }
    try {
        const std::string_view group=argv[1];
        const Wide count=number(argv[2]);
        const Wide seed=number(argv[3]);
        const std::string_view checks=argv[4];
        if ((group!="certified" && group!="open" && group!="paired") || !count || count>2000000U || count%batch ||
            (checks!="all" && checks!="sample")) throw std::invalid_argument("invalid study arguments");
        const Count n=static_cast<Count>(count);
        if (group=="paired") {
            Identities history(2U*n+80000U);
            exclude_pilot(history,Population::certified,20000U);
            exclude_pilot(history,Population::open,60000U);
            run(Population::certified,n,seed,checks=="all",history);
            run(Population::open,n,seed+1U,checks=="all",history);
        } else {
            Identities history(n);
            run(group=="open"?Population::open:Population::certified,n,seed,checks=="all",history);
        }
        if (std::fflush(stdout)!=0 || std::ferror(stdout)) return 1;
        return 0;
    } catch (const std::exception& failure) {
        std::fprintf(stderr,"study failed: %s\n",failure.what());
        return 1;
    }
}
