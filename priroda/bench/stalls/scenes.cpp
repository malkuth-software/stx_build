#include "scenes.hpp"
#include <algorithm>
#include <array>
#include <limits>
#include <stdexcept>
#include <utility>

namespace stalls_study {
namespace {
constexpr Count nobody=std::numeric_limits<Count>::max();

[[nodiscard]] std::uint64_t mix(std::uint64_t value) noexcept {
    value=(value^(value>>30U))*0xbf58476d1ce4e5b9ULL;
    value=(value^(value>>27U))*0x94d049bb133111ebULL;
    const std::uint64_t result=value^(value>>31U);
    return result;
}

struct Tip { Value value{}; Tick ready{}; Bank bank{}; };

struct Slots {
    Count issue{};
    Count memory{};
    Count heavy{};
    [[nodiscard]] bool admits(const Kind kind) const noexcept {
        if (!issue) return false;
        if (kind==Kind::load || kind==Kind::store) return memory!=0U;
        if (kind==Kind::multiply || kind==Kind::divide) return heavy!=0U;
        return true;
    }
    void use(const Kind kind) noexcept {
        --issue;
        if (kind==Kind::load || kind==Kind::store) --memory;
        if (kind==Kind::multiply || kind==Kind::divide) --heavy;
    }
};

struct Service { Kind kind{}; Tick charge{}; };

[[nodiscard]] Service service(Stream& stream) noexcept {
    const Count pick=stream.choose(100U);
    if (pick<28U) return Service{Kind::load,8U};
    if (pick<68U) return Service{Kind::compute,1U};
    if (pick<92U) return Service{Kind::multiply,3U};
    return Service{Kind::divide,12U};
}

class Planter final {
public:
    Planter(const Shape& shape,const std::uint64_t seed) :
        shape_(shape),limits_(budget(shape.architecture)),stream_{mix(seed)} {}

    [[nodiscard]] Scene run() {
        scene_.planted.parameters.assign(1U,Bank::integer);
        spine_=Tip{Value{0U},0U,Bank::integer};
        Tick now=0U;
        bool closing=false;
        while (true) {
            Slots slots{limits_.issue,limits_.memory,1U};
            closing=scene_.planted.code.size()+tips_.size()>=shape_.sites;
            if (spine_.ready==now) {
                if (closing && tips_.empty()) break;
                advance_spine(now,closing,slots);
            }
            while (!closing && slots.issue && scene_.planted.code.size()+tips_.size()<shape_.sites) {
                if (stream_.chance(shape_.density)) fill(now,slots);
                else --slots.issue;
            }
            ++now;
        }
        scene_.planted.exports.push_back(spine_.value);
        scene_.floor=now;
        return std::move(scene_);
    }

private:
    [[nodiscard]] Count live(const Bank bank) const noexcept {
        Count total=static_cast<Count>(spine_.bank==bank);
        for (const Tip& tip : tips_) total+=static_cast<Count>(tip.bank==bank);
        return total;
    }

    [[nodiscard]] Value emit(const Service work,const Bank bank,const Tick now,
                             const std::span<const Value> inputs) {
        const Value value=scene_.planted.append(work.kind,bank,work.charge,inputs);
        scene_.endless.push_back(static_cast<unsigned char>(
            work.kind==Kind::load && stream_.chance(shape_.endless)));
        if (work.kind==Kind::load) loads_done_=std::max(loads_done_,now+work.charge);
        if (work.kind==Kind::store) store_done_=now+work.charge;
        return value;
    }

    // A tip that is available now, or nobody.
    [[nodiscard]] Count pick(const Tick now,const Count except) noexcept {
        const Count size=static_cast<Count>(tips_.size());
        if (!size) return nobody;
        const Count start=stream_.choose(size);
        for (Count k=0U;k<size;++k) {
            const Count i=(start+k)%size;
            if (i!=except && tips_[i].ready<=now) return i;
        }
        return nobody;
    }

    void drop(const Count tip) {
        tips_[tip]=tips_.back();
        tips_.pop_back();
    }

    void advance_spine(const Tick now,const bool closing,Slots& slots) {
        Service work=service(stream_);
        if (work.kind==Kind::load && now<store_done_) work=Service{Kind::compute,1U};
        std::array<Value,2> inputs{spine_.value,constant};
        Count width=1U;
        const Count tip=pick(now,nobody);
        if (tip!=nobody && (closing || stream_.chance(45U))) {
            inputs[1]=tips_[tip].value;
            width=2U;
            drop(tip);
        }
        slots.use(work.kind);
        const std::span<const Value> read(inputs.data(),width);
        const Value value=emit(work,Bank::integer,now,read);
        spine_=Tip{value,now+work.charge,Bank::integer};
    }

    void fill(const Tick now,Slots& slots) {
        const Bank bank=shape_.vectors && stream_.chance(45U)?Bank::vector:Bank::integer;
        const Count limit=bank==Bank::vector?limits_.vector_values:limits_.integer_values;
        const Count a=pick(now,nobody);
        const bool room=live(bank)<limit;
        if (room && (a==nobody || stream_.chance(35U))) {
            Service work=stream_.chance(70U)?Service{Kind::load,8U}:Service{Kind::compute,1U};
            if (work.kind==Kind::load && (now<store_done_ || !slots.admits(work.kind)))
                work=Service{Kind::compute,1U};
            slots.use(work.kind);
            const Value value=emit(work,bank,now,std::span<const Value>(&constant,1U));
            tips_.push_back(Tip{value,now+work.charge,bank});
            return;
        }
        if (a==nobody) {
            --slots.issue;
            return;
        }
        const Bank own=tips_[a].bank;
        const bool quiet=now>=loads_done_ && now>=store_done_;
        if (quiet && slots.admits(Kind::store) && stream_.chance(20U)) {
            const Value from=tips_[a].value;
            slots.use(Kind::store);
            const Value effect=emit(Service{Kind::store,1U},Bank::none,now,std::span<const Value>(&from,1U));
            static_cast<void>(effect);
            drop(a);
            return;
        }
        Service work=service(stream_);
        if (!slots.admits(work.kind) || (work.kind==Kind::load && now<store_done_))
            work=Service{Kind::compute,1U};
        std::array<Value,2> inputs{tips_[a].value,constant};
        Count width=1U;
        Count b=pick(now,a);
        if (b!=nobody && tips_[b].bank==own && stream_.chance(40U)) {
            inputs[1]=tips_[b].value;
            width=2U;
            // A read that does not end the value makes a fork.
            if (stream_.chance(30U)) b=nobody;
        } else b=nobody;
        slots.use(work.kind);
        const std::span<const Value> read(inputs.data(),width);
        const Value value=emit(work,own,now,read);
        tips_[a]=Tip{value,now+work.charge,own};
        if (b!=nobody) drop(b);
    }

    Shape shape_{};
    Budget limits_{};
    Stream stream_{};
    Scene scene_{};
    Tip spine_{};
    std::vector<Tip> tips_{};
    Tick loads_done_{};
    Tick store_done_{};
};

[[nodiscard]] Count begin(const Tape& tape,const Count i) noexcept {
    if (!i) return 0U;
    return tape.code[i-1U].inputs_end;
}

[[nodiscard]] bool conflicts(const Kind a,const Kind b) noexcept {
    const bool memory=(a==Kind::load || a==Kind::store) && (b==Kind::load || b==Kind::store);
    const bool result=memory && (a==Kind::store || b==Kind::store);
    return result;
}

[[nodiscard]] bool reads(const Tape& tape,const Count site,const Count value) noexcept {
    for (Count k=begin(tape,site);k<tape.code[site].inputs_end;++k)
        if (tape.operands[k].id==value) return true;
    return false;
}

[[nodiscard]] Count& of(Pressure& count,const Bank bank) {
    if (bank==Bank::integer) return count.integer;
    if (bank==Bank::vector) return count.vector;
    return count.unresolved;
}

void drift(const Tape& tape,const Architecture architecture,const Count sweeps,Stream& stream,
           std::vector<Site>& order) {
    const Budget limits=budget(architecture);
    const Encoder model(tape,architecture);
    const Count args=static_cast<Count>(tape.parameters.size());
    const Count n=static_cast<Count>(tape.code.size());
    std::vector<Pressure> gaps(n+1U);
    for (Count g=0U;g<=n;++g) gaps[g]=model.live(Gap{g});
    std::vector<Count> last(args+n,nobody);
    for (Count i=0U;i<n;++i)
        for (Count k=begin(tape,i);k<tape.code[i].inputs_end;++k)
            if (tape.operands[k].id!=constant.id) last[tape.operands[k].id]=i;
    for (const Value v : tape.exports) last[v.id]=n;
    const std::uint64_t steps=std::uint64_t{sweeps}*n;
    for (std::uint64_t s=0U;s<steps;++s) {
        const Count k=stream.choose(n-1U);
        const Count a=order[k].index;
        const Count b=order[k+1U].index;
        if (reads(tape,b,args+a) || conflicts(tape.code[a].kind,tape.code[b].kind)) continue;
        Pressure between=gaps[k];
        for (Count j=begin(tape,b);j<tape.code[b].inputs_end;++j) {
            const Count v=tape.operands[j].id;
            if (v==constant.id || last[v]!=b || reads(tape,a,v)) continue;
            bool again=false;
            for (Count i=begin(tape,b);i<j;++i) again|=tape.operands[i].id==v;
            if (!again) --of(between,v<args?tape.parameters[v]:tape.code[v-args].bank);
        }
        if (tape.code[b].bank!=Bank::none && last[args+b]!=nobody) ++of(between,tape.code[b].bank);
        if (between.integer>limits.integer_values || between.vector>limits.vector_values) continue;
        for (Count j=begin(tape,b);j<tape.code[b].inputs_end;++j) {
            const Count v=tape.operands[j].id;
            if (v!=constant.id && last[v]==b && reads(tape,a,v)) last[v]=a;
        }
        gaps[k+1U]=between;
        std::swap(order[k],order[k+1U]);
    }
}

void shuffle(const Tape& tape,Stream& stream,std::vector<Site>& order) {
    const Count args=static_cast<Count>(tape.parameters.size());
    const Count n=static_cast<Count>(tape.code.size());
    std::vector<std::vector<Count>> next(n);
    std::vector<Count> missing(n,0U);
    std::vector<Count> since{};
    Count store=nobody;
    for (Count i=0U;i<n;++i) {
        for (Count k=begin(tape,i);k<tape.code[i].inputs_end;++k) {
            const Count v=tape.operands[k].id;
            if (v==constant.id || v<args) continue;
            next[v-args].push_back(i);
            ++missing[i];
        }
        const Kind kind=tape.code[i].kind;
        if (kind!=Kind::load && kind!=Kind::store) continue;
        if (store!=nobody) {
            next[store].push_back(i);
            ++missing[i];
        }
        if (kind==Kind::load) since.push_back(i);
        else {
            for (const Count load : since) {
                next[load].push_back(i);
                ++missing[i];
            }
            since.clear();
            store=i;
        }
    }
    std::vector<Count> open{};
    for (Count i=0U;i<n;++i) if (!missing[i]) open.push_back(i);
    for (Count k=0U;k<n;++k) {
        if (open.empty()) throw std::logic_error("no legal continuation");
        const Count at=stream.choose(static_cast<Count>(open.size()));
        const Count site=open[at];
        open[at]=open.back();
        open.pop_back();
        order[k]=Site{site};
        for (const Count to : next[site]) {
            --missing[to];
            if (!missing[to]) open.push_back(to);
        }
    }
}
} // namespace

std::uint64_t Stream::draw() noexcept {
    state+=0x9e3779b97f4a7c15ULL;
    const std::uint64_t number=mix(state);
    return number;
}

Count Stream::choose(const Count n) noexcept {
    const Count number=static_cast<Count>(((draw()>>32U)*n)>>32U);
    return number;
}

bool Stream::chance(const Count percent) noexcept {
    const bool result=choose(100U)<percent;
    return result;
}

Scene plant(const Shape& shape,const std::uint64_t seed) {
    Planter planter(shape,seed);
    Scene scene=planter.run();
    const Encoder model(scene.planted,shape.architecture);
    const Summary summary=model.summary();
    const Budget limits=budget(shape.architecture);
    if (summary.finish!=scene.floor || summary.peak.integer>limits.integer_values ||
        summary.peak.vector>limits.vector_values) throw std::logic_error("planted schedule is not a witness");
    return scene;
}

std::vector<Site> disorder(const Scene& scene,const Architecture architecture,const Disorder kind,
                           const Count sweeps,const std::uint64_t seed) {
    const Count n=static_cast<Count>(scene.planted.code.size());
    std::vector<Site> order(n);
    for (Count i=0U;i<n;++i) order[i]=Site{i};
    Stream stream{mix(seed^0x5bd1e995U)};
    if (kind==Disorder::drift) drift(scene.planted,architecture,sweeps,stream,order);
    else shuffle(scene.planted,stream,order);
    return order;
}
} // namespace stalls_study
