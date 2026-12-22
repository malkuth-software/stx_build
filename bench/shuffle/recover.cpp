// Replay a paired population up to requested zero-based case numbers.
// Used only for diagnostics. The schedule itself sees no seed or metadata.
#include "cases.hpp"
#include <stx_priroda/flow.hpp>
#include <algorithm>
#include <array>
#include <charconv>
#include <cstdio>
#include <stdexcept>
#include <string_view>

namespace {
using namespace shuffle_study;
[[nodiscard]] std::uint64_t parse(const std::string_view token) {
    std::uint64_t value=0;
    const char* end=token.data()+token.size();
    const std::from_chars_result read=std::from_chars(token.data(),end,value);
    if (read.ec!=std::errc{} || read.ptr!=end) throw std::invalid_argument("expected an unsigned integer");
    return value;
}

void exclude(Identities& history,const Population group,const Count count) {
    Identities pilot(count);
    Generator factory(group,count,11799U,pilot);
    Case item{};
    for (Count i=0;i<count;++i) {
        factory.next(i,item);
        const bool inserted=history.insert(item.geometry);
        static_cast<void>(inserted);
    }
}

void dump(const Count index,const Case& item) {
    const Tape& input=item.scrambled;
    const Count args=static_cast<Count>(input.parameters.size());
    std::printf("body case%u %u ordered i ",index,index+1U);
    for (Count n=0;n<args;++n) std::putchar('i');
    std::putchar('\n');
    Count start=0;
    for (const Operation& op : input.code) {
        std::printf("%s i %u",label(op.kind),static_cast<Count>(op.charge));
        for (Count n=start;n<op.inputs_end;++n) std::printf(" %u",input.operands[n].id);
        std::putchar('\n');
        start=op.inputs_end;
    }
    std::printf("end %u\n",input.exports.front().id);
    std::fprintf(stderr,"case %u",index);
    for (const Check& test : item.evidence)
        std::fprintf(stderr,"  bound %u witness %u peak %u",test.bound,test.witness.finish,test.witness.peak);
    std::fputc('\n',stderr);
}

void extract(const int argc,char** argv) {
    const std::uint64_t size=parse(argv[1]);
    const std::uint64_t seed=parse(argv[2]);
    const std::string_view which=argv[3];
    if (!size || size>2000000U || size%200U || (which!="certified" && which!="open"))
        throw std::invalid_argument("invalid population");
    const Count count=static_cast<Count>(size);
    const Count wanted=static_cast<Count>(argc-4);
    std::array<Count,64> ids{};
    for (Count i=0;i<wanted;++i) {
        const std::uint64_t value=parse(argv[4+i]);
        if (value>=count || (i && value<=ids[i-1U])) throw std::invalid_argument("unsorted or missing index");
        ids[i]=static_cast<Count>(value);
    }
    Identities history(2U*count+80000U);
    exclude(history,Population::certified,20000U);
    exclude(history,Population::open,60000U);
    Case item{};
    const bool open=which=="open";
    if (open) {
        Generator previous(Population::certified,count,seed,history);
        for (Count i=0;i<count;++i) previous.next(i,item);
    }
    const Population group=open?Population::open:Population::certified;
    Generator factory(group,count,seed+static_cast<unsigned>(open),history);
    Count position=0;
    std::puts("stx.flow.1");
    for (Count i=0;position<wanted;++i) {
        factory.next(i,item);
        if (i==ids[position]) {
            dump(i,item);
            ++position;
        }
    }
}
}

int main(const int argc,char** argv) {
    if (argc<5 || argc>68) {
        std::fputs("usage: priroda-recover COUNT PAIRED_SEED certified|open INDEX [INDEX...]\n",stderr);
        return 2;
    }
    try {
        extract(argc,argv);
        if (std::fflush(stdout)!=0 || std::ferror(stdout)) return 1;
        return 0;
    } catch (const std::exception& e) {
        std::fprintf(stderr,"%s\n",e.what());
        return 1;
    }
}
