// LLVM 21 and 23 experiment. Decode the actual words once and run both
// pipeline constructors on the same immutable subtarget and sequence.
// Never infer physical hardware behavior from this counterfactual.
#include <llvm/ADT/SmallVector.h>
#include <llvm/Config/llvm-config.h>
#include <llvm/MC/MCAsmInfo.h>
#include <llvm/MC/MCContext.h>
#include <llvm/MC/MCDisassembler/MCDisassembler.h>
#include <llvm/MC/MCInst.h>
#include <llvm/MC/MCInstrAnalysis.h>
#include <llvm/MC/MCInstrInfo.h>
#include <llvm/MC/MCRegisterInfo.h>
#include <llvm/MC/MCSubtargetInfo.h>
#include <llvm/MC/MCTargetOptions.h>
#include <llvm/MC/TargetRegistry.h>
#include <llvm/MCA/Context.h>
#include <llvm/MCA/HWEventListener.h>
#include <llvm/MCA/InstrBuilder.h>
#include <llvm/Support/Error.h>
#include <llvm/Support/TargetSelect.h>
#include <llvm/Support/raw_ostream.h>
#include <llvm/TargetParser/Triple.h>

#include <array>
#include <charconv>
#include <cstdint>
#include <cstdio>
#include <memory>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace {
using namespace llvm;
using namespace llvm::mca;
constexpr unsigned cap=29U;
using Code=std::vector<std::unique_ptr<llvm::mca::Instruction>>;

void require(const bool ok,const char* message) {
    if (!ok) throw std::runtime_error(message);
}

struct Clock final : HWEventListener {
    std::array<unsigned,cap> times{};
    std::array<bool,cap> visited{};
    unsigned tick{};
    unsigned count{};
    bool invalid{};
    void onCycleEnd() override { ++tick; }
    void onEvent(const HWInstructionEvent& event) override {
        if (event.Type!=HWInstructionEvent::Issued) return;
        const unsigned site=event.IR.getSourceIndex();
        if (site>=cap || visited[site]) {
            invalid=true;
            return;
        }
        visited[site]=true;
        times[site]=tick;
        ++count;
    }
};

void run(const Target& target,const MCSubtargetInfo& cpu,const MCInstrInfo& opcodes,
         const MCRegisterInfo& registers,const Code& body,const bool ordered) {
    const PipelineOptions options(0U,0U,0U,0U,0U,0U,true);
    Context context(registers,cpu);
    CircularSourceMgr source(body,1U);
    std::unique_ptr<CustomBehaviour> behavior(target.createCustomBehaviour(cpu,source,opcodes));
    if (!behavior) behavior=std::make_unique<CustomBehaviour>(cpu,source,opcodes);
    Clock timer{};
    std::unique_ptr<Pipeline> pipeline{};
    if (ordered) pipeline=context.createInOrderPipeline(options,source,*behavior);
    else pipeline=context.createDefaultPipeline(options,source,*behavior);
    (*pipeline).addEventListener(&timer);
    Expected<unsigned> cycles=(*pipeline).run();
    if (!cycles) throw std::runtime_error(toString(cycles.takeError()));
    require(!timer.invalid && timer.count==body.size(),"missing or duplicate issue event");
    std::printf("{\"cycles\":%u,\"issue\":[",*cycles);
    for (unsigned k=0;k<timer.count;++k) {
        require(timer.visited[k],"unissued site");
        if (k!=0U) std::putchar(',');
        if (ordered && k!=0U) require(timer.times[k]>=timer.times[k-1U],"unordered issue");
        std::printf("%u",timer.times[k]);
    }
    std::fputs("]}",stdout);
}

[[nodiscard]] std::array<std::uint8_t,4> parse(const std::string_view field) {
    const char* end=field.data()+field.size();
    std::uint32_t raw{};
    const std::from_chars_result result=std::from_chars(field.data(),end,raw,16);
    require(field.size()==8U && result.ec==std::errc{} && result.ptr==end,"expected a 32-bit word");
    std::array<std::uint8_t,4> bytes{};
    for (unsigned i=0;i<4U;++i) bytes[i]=static_cast<std::uint8_t>(raw>>(8U*i));
    return bytes;
}

int compare(const int argc,char** argv) {
    require(argc>=3 && argc<=static_cast<int>(cap)+2,"usage: pipeline CPU HEX_WORD ...");
    const StringRef name(argv[1]);
    require(name=="apple-m4" || name=="cortex-a53" || name=="cortex-a55","unsupported test CPU");
    InitializeAllTargetInfos();
    InitializeAllTargetMCs();
    InitializeAllDisassemblers();
    InitializeAllTargetMCAs();
    const Triple triple("aarch64-unknown-linux-gnu");
    std::string error{};
    const Target* target=TargetRegistry::lookupTarget(triple,error);
    if (!target) throw std::runtime_error(error);
#if LLVM_VERSION_MAJOR >= 23
    const Triple& target_name=triple;
#else
    const std::string target_name=triple.str();
#endif
    const std::unique_ptr<MCRegisterInfo> registers((*target).createMCRegInfo(target_name));
    const std::unique_ptr<MCInstrInfo> opcodes((*target).createMCInstrInfo());
    const std::unique_ptr<MCSubtargetInfo> machine((*target).createMCSubtargetInfo(target_name,name,""));
    require(registers && opcodes && machine,"incomplete target");
    const MCSubtargetInfo& cpu=*machine;
    const MCSchedModel& model=cpu.getSchedModel();
    require(model.hasInstrSchedModel() && model.isOutOfOrder()==(name=="apple-m4"),"unexpected issue model");
    const MCTargetOptions options{};
    const std::unique_ptr<MCAsmInfo> assembler((*target).createMCAsmInfo(*registers,target_name,options));
    require(assembler!=nullptr,"missing assembler");
#if LLVM_VERSION_MAJOR >= 23
    MCContext context(triple,*assembler,*registers,cpu);
#else
    MCContext context(triple,assembler.get(),registers.get(),machine.get());
#endif
    const std::unique_ptr<MCDisassembler> decoder((*target).createMCDisassembler(cpu,context));
    require(decoder!=nullptr,"missing disassembler");
    const std::unique_ptr<MCInstrAnalysis> analysis((*target).createMCInstrAnalysis(opcodes.get()));
    std::unique_ptr<InstrumentManager> instruments((*target).createInstrumentManager(cpu,*opcodes));
    if (!instruments) instruments=std::make_unique<InstrumentManager>(cpu,*opcodes);
    const std::unique_ptr<InstrPostProcess> post((*target).createInstrPostProcess(cpu,*opcodes));
    InstrBuilder builder(cpu,*opcodes,*registers,analysis.get(),*instruments,100U);
    const SmallVector<Instrument*> annotations{};
    const unsigned count=static_cast<unsigned>(argc-2);
    std::array<MCInst,cap> original{};
    Code sequence{};
    sequence.reserve(count);
    for (unsigned i=0;i<count;++i) {
        const std::array<std::uint8_t,4> bytes=parse(argv[i+2U]);
        MCInst& operation=original[i];
        std::uint64_t size=0U;
        const MCDisassembler::DecodeStatus result=(*decoder).getInstruction(
            operation,size,bytes,4U*i,nulls());
        require(result==MCDisassembler::Success && size==4U,"failed to decode");
        Expected<std::unique_ptr<llvm::mca::Instruction>> entry=builder.createInstruction(operation,annotations);
        if (!entry) throw std::runtime_error(toString(entry.takeError()));
#if LLVM_VERSION_MAJOR >= 23
        if (post) (*post).postProcessInstruction(**entry,operation);
#else
        if (post) (*post).postProcessInstruction(*entry,operation);
#endif
        sequence.push_back(std::move(*entry));
    }
    std::printf("{\"issue_width\":%u,\"window\":%u,\"default\":",model.IssueWidth,model.MicroOpBufferSize);
    run(*target,cpu,*opcodes,*registers,sequence,false);
    std::fputs(",\"inorder\":",stdout);
    run(*target,cpu,*opcodes,*registers,sequence,true);
    std::puts("}");
    if (std::fflush(stdout)!=0 || std::ferror(stdout)) return 1;
    return 0;
}
}

int main(const int argc,char** argv) {
    try {
        const int code=compare(argc,argv);
        return code;
    } catch (const std::exception& e) {
        std::fprintf(stderr,"%s\n",e.what());
        return 1;
    }
}
