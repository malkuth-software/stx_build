#include <stx_priroda/flow.hpp>
#include <array>
#include <charconv>
#include <cstdio>
#include <cstring>
#include <memory>
#include <limits>
#include <stdexcept>
#include <utility>

namespace stx_priroda {
namespace {
constexpr std::array<const char*,14> labels{
    "compute","mul","div","load","store","select","branch","marker","call","fixed","opaque","cut",
    "ordered","external"
};
constexpr std::size_t maximum_line=2U*1024U*1024U;

[[nodiscard]] std::string_view word(std::string_view& line) {
    const std::size_t left=line.find_first_not_of(" \t\r");
    if (left==std::string_view::npos) {
        line={};
        return {};
    }
    line.remove_prefix(left);
    const std::size_t right=line.find_first_of(" \t\r");
    const std::string_view result=line.substr(0,right);
    line.remove_prefix(result.size());
    return result;
}
std::string_view word(std::string_view&&) = delete;

template<typename Number>
[[nodiscard]] Number number(const std::string_view token) {
    if (token.empty()) throw std::invalid_argument("missing number");
    const char* end=token.data()+token.size();
    Number result{};
    const std::from_chars_result read=std::from_chars(token.data(),end,result);
    if (read.ec!=std::errc{} || read.ptr!=end) throw std::invalid_argument("invalid unsigned integer");
    return result;
}

[[nodiscard]] Kind kind(const std::string_view token) {
    for (Count i=0;i<labels.size();++i) {
        if (token==labels[i]) return static_cast<Kind>(i);
    }
    throw std::invalid_argument("unknown kind");
}

[[nodiscard]] Bank bank(const char token) {
    switch (token) {
    case '-': return Bank::none;
    case 'i': return Bank::integer;
    case 'v': return Bank::vector;
    case 'u': return Bank::unknown;
    default: throw std::invalid_argument("unknown bank");
    }
}

[[nodiscard]] Bank read_bank(std::string_view& line) {
    const std::string_view field=word(line);
    if (field.size()!=1U) throw std::invalid_argument("expected a bank");
    const Bank result=bank(field.front());
    return result;
}

struct Close {
    void operator()(std::FILE* handle) const noexcept {
        std::fclose(handle);
    }
};
using File=std::unique_ptr<std::FILE,Close>;

// The standalone tool has no application runtime. All file ownership is
// confined here. Write mode must request exclusive creation.
[[nodiscard]] File acquire(const std::string& path, const char* mode) {
    File file(std::fopen(path.c_str(),mode)); // std-rules: allow(std-files) Standalone command boundary with no GUI or runtime dependency.
    if (!file) throw std::runtime_error("file unavailable or output already exists");
    return file;
}

struct Lines {
    std::array<char,16384> chunk{};
    std::size_t start{};
    std::size_t length{};
    Tick total{};

    [[nodiscard]] bool next(std::FILE& stream, std::string& out) {
        out.clear();
        for (;;) {
            if (start==length) {
                length=std::fread(chunk.data(),1,chunk.size(),&stream);
                start=0;
                if (std::ferror(&stream)!=0) throw std::runtime_error("read failure");
                if (length==0U) {
                    const bool tail=!out.empty();
                    return tail;
                }
                total+=length;
                if (total>Image::byte_limit) throw std::length_error("flow size");
            }
            const std::string_view remaining(chunk.data()+start,length-start);
            const std::size_t end=remaining.find('\n');
            const std::string_view part=remaining.substr(0,end);
            if (part.size()>maximum_line-out.size() || part.find('\0')!=std::string_view::npos)
                throw std::invalid_argument("invalid flow line");
            out.append(part);
            start+=part.size();
            if (end!=std::string_view::npos) {
                ++start;
                return true;
            }
        }
    }
};

struct Builder {
    Tape tape{};
    std::string name{};
    Contract contract{};
    std::vector<Binding> bindings{};
    std::vector<Value> arguments{};
    void begin(std::string_view& line) {
        if (!name.empty()) throw std::invalid_argument("unterminated function");
        const std::string_view id=word(line);
        if (id.empty() || id.size()>4096U || id.find_first_not_of(
            "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_.$-")!=std::string_view::npos)
            throw std::invalid_argument("bad function name");
        name=id;
        contract.identity=number<Tick>(word(line));
        const std::string_view effect=word(line);
        if (effect=="independent") contract.effects=Effects::independent;
        else if (effect=="ordered") contract.effects=Effects::ordered;
        else throw std::invalid_argument("bad effect contract");
        contract.result=read_bank(line);
        const std::string_view banks=word(line);
        if (banks.empty() || banks.size()>maximum_sites || !word(line).empty()) throw std::invalid_argument("input banks");
        if (banks!="-") {
            tape.parameters.reserve(banks.size());
            for (const char code : banks) tape.parameters.push_back(bank(code));
        }
    }
    void append(const std::string_view token, std::string_view& line) {
        if (name.empty()) throw std::invalid_argument("expected body");
        const Kind op=kind(token);
        const Bank result=read_bank(line);
        const Tick duration=number<Tick>(word(line));
        std::string_view value=word(line);
        if (!value.empty() && value.front()=='@') {
            value.remove_prefix(1U);
            const Count callee=number<Count>(value);
            const Site site{static_cast<Count>(tape.code.size())};
            bindings.push_back(Binding{site,Function{callee}});
            value=word(line);
        }
        arguments.clear();
        while (!value.empty()) {
            if (arguments.size()>=maximum_operands) throw std::length_error("too many operands");
            const Value argument=value=="_" ? constant : Value{number<Count>(value)};
            if (argument.id==constant.id && value!="_") throw std::invalid_argument("reserved identity");
            arguments.push_back(argument);
            value=word(line);
        }
        const Value output=tape.append(op,result,duration,arguments);
        static_cast<void>(output);
    }
    void commit(Document& document, std::string_view& line) {
        if (name.empty()) throw std::invalid_argument("unexpected end");
        const std::string_view field=word(line);
        if (!field.empty()) tape.exports.push_back(Value{number<Count>(field)});
        if (!word(line).empty()) throw std::invalid_argument("extra output");
        const Function id=document.program.add(contract,std::move(tape),bindings);
        if (id.index!=document.labels.size()) throw std::logic_error("unmatched label");
        document.labels.push_back(std::move(name));
        name.clear();
        bindings.clear();
        tape=Tape{};
    }
};
}

Architecture architecture(const std::string_view name) {
    if (name=="arm64") return Architecture::arm64;
    if (name=="x86_64") return Architecture::x86_64;
    throw std::invalid_argument("expected arm64 or x86_64");
}
const char* label(const Kind value) noexcept {
    const unsigned id=static_cast<unsigned>(value);
    if (id>=labels.size()) return "unknown";
    return labels[id];
}

Document load_flow(std::FILE& input, const Architecture arch) {
    Document result(arch);
    Builder current{};
    Lines lines{};
    std::string text{};
    bool header=false;
    while (lines.next(input,text)) {
        std::string_view line(text);
        const std::string_view token=word(line);
        if (token.empty() || token.front()=='#') continue;
        if (!header) {
            if (token!="stx.flow.1" || !word(line).empty()) throw std::invalid_argument("missing stx.flow.1");
            header=true;
        } else if (token=="body") {
            current.begin(line);
        } else if (token=="end") {
            current.commit(result,line);
        } else {
            current.append(token,line);
        }
    }
    if (!current.name.empty() || !header)
        throw std::invalid_argument("empty, truncated or oversize flow");
    return result;
}

Document read_flow(const std::string& path, const Architecture arch) {
    if (path=="-") return load_flow(*stdin,arch);
    const File input=acquire(path,"rb");
    return load_flow(*input,arch);
}

Document read_image(const std::string& path) {
    const File input=acquire(path,"rb");
    std::vector<std::uint8_t> storage{};
    std::array<std::uint8_t,32768> chunk{};
    for (;;) {
        const std::size_t n=std::fread(chunk.data(),1,chunk.size(),input.get());
        if (std::ferror(input.get())!=0) throw std::runtime_error("image read failure");
        if (n==0U) break;
        if (n>Image::byte_limit-storage.size()) throw std::length_error("oversize image");
        storage.insert(storage.end(),chunk.data(),chunk.data()+n);
    }
    return Image::open(storage);
}

std::size_t write_image(const Document& input, const std::string& path) {
    std::vector<std::uint8_t> bytes{};
    Image::pack(input,bytes);
    // Exclusive creation never truncates an existing source or cache.
    // A failed write leaves a partial, checksum-invalid scratch artifact.
    File output=acquire(path,"wbx");
    const std::size_t written=std::fwrite(bytes.data(),1,bytes.size(),output.get());
    const int status=std::fclose(output.release());
    if (status!=0 || written!=bytes.size()) throw std::runtime_error("write failed, discard partial output");
    const std::size_t size=bytes.size();
    return size;
}
}
