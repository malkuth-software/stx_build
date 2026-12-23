// Call recorder for a Clang built with -finstrument-functions-after-inlining.
// Compiled without that flag and linked into every executable of the
// instrumented tree. It records nothing unless LAYOUT_OUT names a prefix.
//
// For the main thread of the main executable it keeps:
//   edges: (callee, call site) -> count, offsets from the image header
//   first: callees in the order of their first entry
//   trace: windows of the enter/exit sequence, if LAYOUT_PERIOD is set;
//          event k is kept when k mod period < window
// and writes PREFIX.<pid>.{edges,first,trace} at exit.
#include <mach-o/dyld.h>
#include <pthread.h>
#include <unistd.h>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace {
using Word=std::uint32_t;
using Count=std::uint64_t;

struct Edge {
    Word callee;
    Word site;
    Count count;
};

constexpr Count edge_slots=Count{1}<<23U;
constexpr Count first_slots=Count{1}<<21U;
constexpr Word exit_bit=Word{1}<<31U;

struct State {
    bool ready;
    bool active;
    std::uintptr_t base;
    Edge* edges;
    Word* seen;
    Word* first;
    Count firsts;
    Word* trace;
    Count traced;
    Count capacity;
    Count events;
    Count period;
    Count window;
    Count overflow;
    char prefix[900];
};

State state{};

__attribute__((no_instrument_function)) Count mix(const Word a,const Word b) {
    Count key=(Count{a}<<32U)|Count{b};
    key^=key>>33U;
    key*=0xff51afd7ed558ccdULL;
    key^=key>>33U;
    return key;
}

__attribute__((no_instrument_function)) void dump() {
    if (!state.active) return;
    state.active=false;
    char name[1000];
    const int pid=getpid();
    std::snprintf(name,sizeof name,"%s.%d.edges",state.prefix,pid);
    if (FILE* f=std::fopen(name,"wb")) {
        for (Count i=0;i<edge_slots;++i)
            if (state.edges[i].count) std::fwrite(&state.edges[i],sizeof(Edge),1,f);
        std::fclose(f);
    }
    std::snprintf(name,sizeof name,"%s.%d.first",state.prefix,pid);
    if (FILE* f=std::fopen(name,"wb")) {
        std::fwrite(state.first,sizeof(Word),state.firsts,f);
        std::fclose(f);
    }
    if (state.trace) {
        std::snprintf(name,sizeof name,"%s.%d.trace",state.prefix,pid);
        if (FILE* f=std::fopen(name,"wb")) {
            const Count head[4]={state.events,state.period,state.window,state.overflow};
            std::fwrite(head,sizeof head,1,f);
            std::fwrite(state.trace,sizeof(Word),state.traced,f);
            std::fclose(f);
        }
    }
}

__attribute__((no_instrument_function)) void start() {
    state.ready=true;
    const char* prefix=std::getenv("LAYOUT_OUT");
    if (!prefix || std::strlen(prefix)>=sizeof state.prefix) return;
    std::strcpy(state.prefix,prefix);
    state.base=reinterpret_cast<std::uintptr_t>(_dyld_get_image_header(0));
    state.edges=static_cast<Edge*>(std::calloc(edge_slots,sizeof(Edge)));
    state.seen=static_cast<Word*>(std::calloc(first_slots,sizeof(Word)));
    state.first=static_cast<Word*>(std::calloc(first_slots,sizeof(Word)));
    if (!state.edges || !state.seen || !state.first) return;
    if (const char* p=std::getenv("LAYOUT_PERIOD")) {
        state.period=std::strtoull(p,nullptr,10);
        const char* w=std::getenv("LAYOUT_WINDOW");
        state.window=w?std::strtoull(w,nullptr,10):0U;
        const char* c=std::getenv("LAYOUT_CAPACITY");
        state.capacity=c?std::strtoull(c,nullptr,10):0U;
        if (state.period && state.window && state.capacity)
            state.trace=static_cast<Word*>(std::malloc(state.capacity*sizeof(Word)));
    }
    std::atexit(dump);
    state.active=true;
}

__attribute__((no_instrument_function)) Word offset(const void* address) {
    return static_cast<Word>(reinterpret_cast<std::uintptr_t>(address)-state.base);
}

__attribute__((no_instrument_function)) void record_edge(const Word callee,const Word site) {
    Count place=mix(callee,site)&(edge_slots-1U);
    for (Count probe=0;probe<edge_slots;++probe) {
        Edge& e=state.edges[place];
        if (e.count && e.callee==callee && e.site==site) { ++e.count; return; }
        if (!e.count) { e.callee=callee; e.site=site; e.count=1U; break; }
        place=(place+1U)&(edge_slots-1U);
    }
    Count spot=mix(callee,0U)&(first_slots-1U);
    for (Count probe=0;probe<first_slots;++probe) {
        Word& s=state.seen[spot];
        if (s==callee+1U) return;
        if (!s) {
            s=callee+1U;
            state.first[state.firsts++]=callee;
            return;
        }
        spot=(spot+1U)&(first_slots-1U);
    }
}

__attribute__((no_instrument_function)) void record_event(const Word a,const Word b,const bool two) {
    const Count k=state.events++;
    if (!state.trace || k%state.period>=state.window) return;
    if (state.traced+2U>state.capacity) { ++state.overflow; return; }
    state.trace[state.traced++]=a;
    if (two) state.trace[state.traced++]=b;
}
} // namespace

extern "C" {
__attribute__((no_instrument_function)) void __cyg_profile_func_enter(void* fn,void* site) {
    if (!state.ready) start();
    if (!state.active || !pthread_main_np()) return;
    const Word callee=offset(fn);
    const Word from=offset(site);
    record_edge(callee,from);
    record_event(callee,from,true);
}

__attribute__((no_instrument_function)) void __cyg_profile_func_exit(void* fn,void*) {
    if (!state.active || !pthread_main_np()) return;
    record_event(offset(fn)|exit_bit,0U,false);
}
}
