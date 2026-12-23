#include <stx_priroda/blocks.hpp>
#include <algorithm>
#include <limits>
#include <stdexcept>

namespace stx_priroda::stalls {
namespace {
constexpr Count none=std::numeric_limits<Count>::max();

void require(const bool valid,const char* message) {
    if (!valid) throw std::invalid_argument(message);
}
} // namespace

void Window::describe(const Graph& graph) {
    require(!graph.rows.empty() && graph.rows.size()<=maximum_sites,"window size");
    require(graph.live_in.size()<=maximum_operands && graph.edges.size()<=maximum_operands &&
            graph.live_out.size()<=maximum_operands && graph.exits<=graph.live_out.size(),"window shape");
    const Count n=static_cast<Count>(graph.rows.size());
    const Count total=n+static_cast<Count>(graph.live_in.size());
    architecture_=graph.architecture;
    open_=graph.open;
    through_=graph.through;
    exit_count_=graph.exits;
    plain_=true;
    certain_=true;
    bounded_=true;
    longest_=1U;
    for (const Row& row : graph.rows) {
        const Tick highest=Tick{row.minimum}+(row.endless?0U:row.padding);
        longest_=std::max(longest_,highest);
    }
    Tick unknown=graph.long_delay;
    if (!unknown) unknown=longest_*budget(architecture_).integer_values;
    unknown=std::min(unknown,horizon);
    services_.resize(n);
    flows_.resize(n);
    endless_.resize(n);
    banks_.resize(total);
    Tick known=0U;
    for (Count i=0U;i<n;++i) {
        const Row& row=graph.rows[i];
        require(row.minimum && row.lane<=dispatch::Lane::product && row.flow<=Flow::drain &&
                row.bank<=Bank::unknown,"window row");
        const Tick above=row.endless?unknown:row.padding;
        certain_&=above==0U;
        bounded_&=!row.endless;
        plain_&=row.flow==Flow::plain;
        // At most four million rows of two 32-bit costs cannot wrap.
        known+=Tick{row.minimum}+above;
        services_[i]=dispatch::Service{row.lane,row.minimum,static_cast<Count>(above),0U};
        flows_[i]=row.flow;
        endless_[i]=static_cast<unsigned char>(row.endless);
        banks_[i]=row.bank;
    }
    if (known>=horizon/2U) throw std::length_error("window work exceeds the clock");
    arrivals_.resize(graph.live_in.size());
    for (Count k=0U;k<graph.live_in.size();++k) {
        const LiveIn& value=graph.live_in[k];
        require(value.bank<=Bank::unknown,"live-in bank");
        if (value.arrival.minimum>=horizon/2U || value.arrival.padded>=horizon/2U)
            throw std::length_error("live-in arrives beyond the clock");
        banks_[n+k]=value.bank;
        arrivals_[k]=value.arrival;
    }
    kept_.assign(total,0U);
    exits_.clear();
    for (const LiveOut& out : graph.live_out) {
        require(out.value<total && (out.exit==no_exit || out.exit<graph.exits),"live-out");
        kept_[out.value]|=static_cast<unsigned char>(out.holds && banks_[out.value]!=Bank::none);
        if (out.value>=n) continue;
        Count& demand=services_[out.value].demand;
        demand=std::max(demand,out.demand);
        if (out.exit!=no_exit) exits_.push_back(out);
    }
    connect(graph);
}

// Group the edges by reader in the order given, once per value. An edge
// that holds covers one that only waits.
void Window::connect(const Graph& graph) {
    const Count n=size();
    const Count total=values();
    reads_at_.assign(n+1U,0U);
    bool sorted=true;
    Count previous=0U;
    for (const Edge& edge : graph.edges) {
        const Count to=edge.reader.index;
        require(to<n && edge.value<total && (edge.value>=n || edge.value<to),"window edge");
        ++reads_at_[to+1U];
        sorted&=to>=previous;
        previous=to;
    }
    for (Count i=0U;i<n;++i) reads_at_[i+1U]+=reads_at_[i];
    reads_.resize(graph.edges.size());
    if (sorted) {
        for (std::size_t k=0U;k<graph.edges.size();++k)
            reads_[k]=Read{graph.edges[k].value,graph.edges[k].holds};
    } else {
        cursor_.assign(reads_at_.begin(),reads_at_.end()-1);
        for (const Edge& edge : graph.edges) {
            Count& at=cursor_[edge.reader.index];
            reads_[at]=Read{edge.value,edge.holds};
            ++at;
        }
    }
    // Compact in place. The write position never passes the read position.
    holders_.assign(total,0U);
    seen_.assign(total,none);
    Count to=0U;
    Count from=0U;
    for (Count i=0U;i<n;++i) {
        const Count end=reads_at_[i+1U];
        const Count first=to;
        for (;from<end;++from) {
            Read read=reads_[from];
            read.holds=read.holds && banks_[read.value]!=Bank::none;
            const Count known=seen_[read.value];
            if (known!=none && known>=first) {
                Read& earlier=reads_[known];
                holders_[read.value]+=static_cast<Count>(read.holds && !earlier.holds);
                earlier.holds|=read.holds;
                continue;
            }
            seen_[read.value]=to;
            holders_[read.value]+=static_cast<Count>(read.holds);
            reads_[to]=read;
            ++to;
        }
        reads_at_[i+1U]=to;
    }
    reads_.resize(to);
}

void Window::index() {
    const Count total=values();
    readers_at_.assign(total+1U,0U);
    for (const Read& read : reads_) ++readers_at_[read.value+1U];
    for (Count v=0U;v<total;++v) readers_at_[v+1U]+=readers_at_[v];
    cursor_.assign(readers_at_.begin(),readers_at_.end()-1);
    readers_.resize(reads_.size());
    for (Count i=0U;i<size();++i) {
        for (const Read& read : reads(i)) {
            Count& at=cursor_[read.value];
            readers_[at]=Reader{i,read.holds};
            ++at;
        }
    }
}
} // namespace stx_priroda::stalls
