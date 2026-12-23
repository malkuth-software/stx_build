// Fetch sequences for code layout, from a recorded call trace.
//
//   fetch segments FUNCS TRACE OUT
//       Rebuild a layout-free fetch sequence from calls.cpp's trace windows.
//       FUNCS: one line per function of the instrumented binary, sorted by offset:
//              "offset size id stock_size" (id -1: no function of the same name in stock)
//       OUT:   int32 triples (id, lo, hi), byte ranges in the stock function's own
//              coordinates; (-1, 0, 0) starts a new window.
//   fetch count SEGMENTS LAYOUT
//       For one layout ("start" per id, one per line, in id order), the LRU stack-distance
//       histogram at 64- and 128-byte lines and 4 and 16 KiB pages, and a 3-way,
//       256-set, 64-byte-line cache (Cortex-A72 L1I geometry). Prints JSON.
//   fetch compose SEGMENTS LAYOUT LINE SIZE...
//       The sixth pass's store summary per region (a region: consecutive segments of one
//       function), composed along the sequence, against the direct count. Prints JSON.
//
// The rebuild: at an entry the caller's lines are fetched forward from its last position to
// the call site (a backward jump fetches only the site's line), and the callee's first line
// is fetched. At an exit the function's lines from its last position are fetched, at most
// 256 bytes and never past its end. Offsets inside a function are scaled from the
// instrumented size to the stock size.
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <unordered_map>
#include <sstream>
#include <string>
#include <vector>

namespace {
using Word=std::uint32_t;
using Count=std::uint64_t;
using Id=std::int32_t;

struct Function {
    Word offset{};
    Word size{};
    Id id{};
    Word stock_size{};
};

struct Segment {
    Id id{};
    std::int32_t lo{};
    std::int32_t hi{};
};

struct Frame {
    std::size_t function{};
    Word position{};
};

[[nodiscard]] std::vector<Function> read_functions(const char* path) {
    std::vector<Function> out{};
    std::ifstream in(path);
    Function f{};
    long long id{};
    while (in>>f.offset>>f.size>>id>>f.stock_size) {
        f.id=static_cast<Id>(id);
        out.push_back(f);
    }
    return out;
}

[[nodiscard]] std::size_t find_function(const std::vector<Function>& fs,const Word at) {
    const auto it=std::upper_bound(fs.begin(),fs.end(),at,
        [](const Word a,const Function& f){ return a<f.offset; });
    if (it==fs.begin()) return fs.size();
    const std::size_t k=static_cast<std::size_t>(it-fs.begin())-1U;
    if (at>=fs[k].offset+fs[k].size) return fs.size();
    return k;
}

[[nodiscard]] Word scale(const Function& f,const Word offset) {
    if (!f.size) return 0U;
    const Count s=Count{offset}*Count{f.stock_size}/Count{f.size};
    return static_cast<Word>(std::min<Count>(s,f.stock_size?f.stock_size-1U:0U));
}

class Rebuild final {
public:
    Rebuild(const std::vector<Function>& fs,std::FILE* out) : fs_(fs),out_(out) {}

    void window() {
        stack_.clear();
        emit(Segment{-1,0,0});
    }

    void enter(const Word callee,const Word site) {
        const std::size_t c=find_function(fs_,site);
        if (c<fs_.size()) {
            while (!stack_.empty() && stack_.back().function!=c) {
                bool below=false;
                for (const Frame& f : stack_) below|=f.function==c;
                if (!below) break;
                stack_.pop_back();
            }
            if (stack_.empty() || stack_.back().function!=c) stack_.push_back(Frame{c,scale(fs_[c],site-fs_[c].offset)});
            Frame& top=stack_.back();
            const Word to=scale(fs_[c],site-fs_[c].offset);
            if (to>=top.position) fetch(c,top.position,to+4U);
            else fetch(c,to,to+4U);
            top.position=to;
        }
        const std::size_t g=find_function(fs_,callee);
        if (g<fs_.size()) {
            stack_.push_back(Frame{g,0U});
            fetch(g,0U,4U);
        }
    }

    void leave(const Word fn) {
        const std::size_t g=find_function(fs_,fn);
        if (g>=fs_.size()) return;
        bool on=false;
        for (const Frame& f : stack_) on|=f.function==g;
        if (!on) return;
        while (stack_.back().function!=g) stack_.pop_back();
        const Frame top=stack_.back();
        stack_.pop_back();
        fetch(g,top.position,std::min<Word>(top.position+256U,fs_[g].stock_size));
    }
private:
    void fetch(const std::size_t f,const Word lo,const Word hi) {
        const Function& fn=fs_[f];
        if (fn.id<0 || !fn.stock_size) return;
        const Word h=std::min<Word>(std::max<Word>(hi,lo+1U),fn.stock_size);
        if (lo>=h) return;
        emit(Segment{fn.id,static_cast<std::int32_t>(lo),static_cast<std::int32_t>(h)});
    }
    void emit(const Segment& s) { std::fwrite(&s,sizeof s,1,out_); }

    const std::vector<Function>& fs_;
    std::FILE* out_;
    std::vector<Frame> stack_{};
};

int segments(const char* funcs,const char* trace,const char* out) {
    const std::vector<Function> fs=read_functions(funcs);
    std::FILE* in=std::fopen(trace,"rb");
    std::FILE* o=std::fopen(out,"wb");
    if (!in || !o) return 2;
    Count head[4]{};
    if (std::fread(head,sizeof head,1,in)!=1) return 3;
    const Count window=head[2];
    Rebuild r(fs,o);
    std::vector<Word> buf(1U<<20U);
    Count events=0,words=0;
    Word pending=0;
    bool half=false;
    r.window();
    for (;;) {
        const std::size_t n=std::fread(buf.data(),sizeof(Word),buf.size(),in);
        if (!n) break;
        for (std::size_t i=0;i<n;++i) {
            const Word w=buf[i];
            ++words;
            if (half) { r.enter(pending,w); half=false; continue; }
            if (events && events%window==0) r.window();
            ++events;
            if (w&(Word{1}<<31U)) r.leave(w&~(Word{1}<<31U));
            else { pending=w; half=true; }
        }
    }
    std::fclose(in); std::fclose(o);
    std::printf("{\"events\":%llu,\"words\":%llu,\"recorded_events\":%llu,\"period\":%llu,\"window\":%llu,\"overflow\":%llu}\n",
        static_cast<unsigned long long>(events),static_cast<unsigned long long>(words),
        static_cast<unsigned long long>(head[0]),static_cast<unsigned long long>(head[1]),
        static_cast<unsigned long long>(head[2]),static_cast<unsigned long long>(head[3]));
    return 0;
}

[[nodiscard]] std::vector<Segment> read_segments(const char* path) {
    std::vector<Segment> out{};
    std::FILE* in=std::fopen(path,"rb");
    if (!in) return out;
    std::fseek(in,0,SEEK_END);
    const long bytes=std::ftell(in);
    std::fseek(in,0,SEEK_SET);
    out.resize(static_cast<std::size_t>(bytes)/sizeof(Segment));
    if (std::fread(out.data(),sizeof(Segment),out.size(),in)!=out.size()) out.clear();
    std::fclose(in);
    return out;
}

[[nodiscard]] std::vector<Count> read_layout(const char* path) {
    std::vector<Count> out{};
    std::ifstream in(path);
    Count a{};
    while (in>>a) out.push_back(a);
    return out;
}


struct Hash {
    std::size_t operator()(const Count x) const noexcept { return static_cast<std::size_t>(x*0x9E3779B97F4A7C15ULL); }
};

// Counts present stamps; a Fenwick tree over a time axis.
class Stamps final {
public:
    void reset(const std::size_t n) { tree_.assign(n+2U,0); }
    void add(std::size_t i,const int v) { for (++i;i<tree_.size();i+=i&(~i+1U)) tree_[i]+=v; }
    [[nodiscard]] long long prefix(std::size_t i) const {   // stamps < i
        long long s=0;
        for (;i;i-=i&(~i+1U)) s+=tree_[i];
        return s;
    }
private:
    std::vector<int> tree_{};
};

// Exact LRU stack distances over one window's block sequence, all store sizes at once.
class Distances final {
public:
    explicit Distances(const std::size_t limit) : hist_(limit+1U,0U) {}

    void run(const std::vector<Count>& blocks) {
        const std::size_t n=blocks.size();
        stamps_.reset(n);
        last_.clear();
        last_.reserve(1U<<16U);
        for (std::size_t t=0;t<n;++t) {
            const Count b=blocks[t];
            const auto it=last_.find(b);
            if (it==last_.end()) { ++cold_; last_.emplace(b,t); }
            else {
                const std::size_t p=it->second;
                const long long d=stamps_.prefix(t)-stamps_.prefix(p+1U);
                ++hist_[std::min<std::size_t>(static_cast<std::size_t>(d),hist_.size()-1U)];
                stamps_.add(p,-1);
                it->second=t;
            }
            stamps_.add(t,1);
            ++touches_;
        }
    }
    [[nodiscard]] Count far(const std::size_t c) const {
        Count f=cold_;
        for (std::size_t d=c;d<hist_.size();++d) f+=hist_[d];
        return f;
    }
    [[nodiscard]] Count touches() const { return touches_; }
private:
    Stamps stamps_{};
    std::unordered_map<Count,std::size_t,Hash> last_{};
    std::vector<Count> hist_;
    Count cold_{};
    Count touches_{};
};

// LRU set-associative cache.
class Sets final {
public:
    Sets(const std::size_t sets,const std::size_t ways) : sets_(sets),ways_(ways),tags_(sets*ways,~Count{0}) {}
    void reset() { std::fill(tags_.begin(),tags_.end(),~Count{0}); }
    void touch(const Count block) {
        Count* row=&tags_[(block%sets_)*ways_];
        std::size_t k=0;
        while (k<ways_ && row[k]!=block) ++k;
        if (k==ways_) { ++misses_; k=ways_-1U; }
        for (;k>0;--k) row[k]=row[k-1U];
        row[0]=block;
        ++touches_;
    }
    [[nodiscard]] Count misses() const { return misses_; }
private:
    std::size_t sets_;
    std::size_t ways_;
    std::vector<Count> tags_;
    Count misses_{};
    Count touches_{};
};

using Windows=std::vector<std::vector<Count>>;

// Blocks of one granularity per window; consecutive repeats of a block are one touch.
[[nodiscard]] Windows blocks_of(const std::vector<Segment>& segs,const std::vector<Count>& start,const unsigned shift,
                                std::vector<std::vector<Id>>* owners=nullptr) {
    Windows w{};
    for (const Segment& s : segs) {
        if (s.id<0) { w.emplace_back(); if (owners) owners->emplace_back(); continue; }
        if (w.empty()) { w.emplace_back(); if (owners) owners->emplace_back(); }
        const Count a=start[static_cast<std::size_t>(s.id)]+static_cast<Count>(s.lo);
        const Count z=start[static_cast<std::size_t>(s.id)]+static_cast<Count>(s.hi)-1U;
        for (Count b=a>>shift;b<=(z>>shift);++b) {
            if (!w.back().empty() && w.back().back()==b) {
                if (owners && owners->back().back()!=s.id) { w.back().push_back(b); owners->back().push_back(s.id); }
                continue;
            }
            w.back().push_back(b);
            if (owners) owners->back().push_back(s.id);
        }
    }
    return w;
}

int count(const char* segpath,const char* layoutpath) {
    const std::vector<Segment> segs=read_segments(segpath);
    const std::vector<Count> start=read_layout(layoutpath);
    std::printf("{");
    const unsigned shifts[4]={6U,7U,12U,14U};
    for (int k=0;k<4;++k) {
        const Windows w=blocks_of(segs,start,shifts[k]);
        Distances d(1U<<16U);
        for (const std::vector<Count>& one : w) d.run(one);
        std::printf("%s\"%u\":{\"touches\":%llu,\"far\":{",k?",":"",1U<<shifts[k],static_cast<unsigned long long>(d.touches()));
        const std::size_t sizes[]={16,32,48,64,128,256,512,768,1024,1536,2048,4096,8192,16384,32768};
        bool first=true;
        for (const std::size_t c : sizes) {
            std::printf("%s\"%zu\":%llu",first?"":",",c,static_cast<unsigned long long>(d.far(c)));
            first=false;
        }
        std::printf("}");
        if (shifts[k]==6U) {
            Sets a72(256U,3U);
            for (const std::vector<Count>& one : w) { a72.reset(); for (const Count b : one) a72.touch(b); }
            std::printf(",\"a72_l1i_3way\":%llu",static_cast<unsigned long long>(a72.misses()));
        }
        std::printf("}");
    }
    std::printf("}\n");
    return 0;
}

struct Summary {
    std::vector<std::pair<Count,std::size_t>> first{};   // block, distinct blocks touched before it in the region
    std::vector<Count> exit{};                            // most recent first, at most the largest store
    std::vector<Count> inner{};                           // per size: re-touches inside that find the block gone
};

[[nodiscard]] Summary summarize(const Count* b,const std::size_t n,const std::vector<std::size_t>& sizes) {
    Summary s{};
    s.inner.assign(sizes.size(),0U);
    std::vector<Count> stack{};   // most recent first
    for (std::size_t i=0;i<n;++i) {
        const auto it=std::find(stack.begin(),stack.end(),b[i]);
        if (it==stack.end()) { s.first.emplace_back(b[i],stack.size()); }
        else {
            const std::size_t d=static_cast<std::size_t>(it-stack.begin());
            for (std::size_t k=0;k<sizes.size();++k) s.inner[k]+=d>=sizes[k];
            stack.erase(it);
        }
        stack.insert(stack.begin(),b[i]);
    }
    const std::size_t keep=std::min(stack.size(),sizes.back());
    s.exit.assign(stack.begin(),stack.begin()+static_cast<long>(keep));
    return s;
}

int compose(const char* segpath,const char* layoutpath,const unsigned line,std::vector<std::size_t> sizes) {
    std::sort(sizes.begin(),sizes.end());
    const std::vector<Segment> segs=read_segments(segpath);
    const std::vector<Count> start=read_layout(layoutpath);
    unsigned shift=0; while ((1U<<shift)<line) ++shift;
    std::vector<std::vector<Id>> owners{};
    const Windows w=blocks_of(segs,start,shift,&owners);
    std::vector<Count> composed(sizes.size(),0U),direct(sizes.size(),0U);
    Count regions=0,entries=0,touches=0;
    for (std::size_t wi=0;wi<w.size();++wi) {
        const std::vector<Count>& one=w[wi];
        const std::vector<Id>& own=owners[wi];
        Distances d(1U<<16U);
        d.run(one);
        for (std::size_t k=0;k<sizes.size();++k) direct[k]+=d.far(sizes[k]);
        touches+=one.size();
        // composition: global stack as stamps on a time axis
        Stamps present{},before{};
        present.reset(one.size()); before.reset(one.size());
        std::unordered_map<Count,std::size_t,Hash> stamp{};
        std::size_t clock=0;
        std::size_t i=0;
        while (i<one.size()) {
            std::size_t j=i+1U;
            while (j<one.size() && own[j]==own[i]) ++j;
            const Summary s=summarize(one.data()+i,j-i,sizes);
            ++regions; entries+=s.first.size()+s.exit.size()+s.inner.size();
            const long long total=present.prefix(clock);
            std::vector<std::size_t> marked{};
            for (const auto& [b,dk] : s.first) {
                const auto it=stamp.find(b);
                if (it==stamp.end()) { for (std::size_t k=0;k<sizes.size();++k) ++composed[k]; continue; }
                const std::size_t at=it->second;
                const long long above=total-present.prefix(at+1U);
                const long long mine=before.prefix(clock)-before.prefix(at+1U);
                const std::size_t dist=dk+static_cast<std::size_t>(above-mine);
                for (std::size_t k=0;k<sizes.size();++k) composed[k]+=dist>=sizes[k];
                before.add(at,1); marked.push_back(at);
            }
            for (const std::size_t at : marked) before.add(at,-1);
            for (std::size_t k=0;k<sizes.size();++k) composed[k]+=s.inner[k];
            for (const auto& [b,dk] : s.first) {
                const auto it=stamp.find(b);
                if (it!=stamp.end()) { present.add(it->second,-1); stamp.erase(it); }
            }
            for (auto it=s.exit.rbegin();it!=s.exit.rend();++it) {
                stamp[*it]=clock; present.add(clock,1); ++clock;
            }
            i=j;
        }
    }
    std::printf("{\"line\":%u,\"touches\":%llu,\"regions\":%llu,\"summary_entries\":%llu,\"sizes\":[",line,
        static_cast<unsigned long long>(touches),static_cast<unsigned long long>(regions),static_cast<unsigned long long>(entries));
    for (std::size_t k=0;k<sizes.size();++k) std::printf("%s{\"size\":%zu,\"direct\":%llu,\"composed\":%llu}",k?",":"",sizes[k],
        static_cast<unsigned long long>(direct[k]),static_cast<unsigned long long>(composed[k]));
    std::printf("]}\n");
    return 0;
}
} // namespace

int main(const int argc,char** argv) {
    if (argc>=5 && !std::strcmp(argv[1],"segments")) return segments(argv[2],argv[3],argv[4]);
    if (argc==4 && !std::strcmp(argv[1],"count")) return count(argv[2],argv[3]);
    if (argc>=6 && !std::strcmp(argv[1],"compose")) {
        std::vector<std::size_t> sizes{};
        for (int i=5;i<argc;++i) sizes.push_back(std::strtoull(argv[i],nullptr,10));
        return compose(argv[2],argv[3],static_cast<unsigned>(std::strtoul(argv[4],nullptr,10)),sizes);
    }
    std::fprintf(stderr,"usage: fetch segments FUNCS TRACE OUT | count SEGMENTS LAYOUT | compose SEGMENTS LAYOUT LINE SIZE...\n");
    return 1;
}
