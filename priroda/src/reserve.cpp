#include "reserve.hpp"
#include <algorithm>
#include <bit>

namespace stx_priroda::stalls::detail {
namespace {
// Below any storage count that additions could bring back.
constexpr std::int32_t retired=-(1<<29);
}

Reserve::Level Reserve::unit(const Bank bank,const std::int32_t amount) noexcept {
    const Level level{bank==Bank::integer?amount:0,bank==Bank::vector?amount:0};
    return level;
}

Reserve::Level Reserve::higher(const Level a,const Level b) noexcept {
    const Level level{std::max(a.integer,b.integer),std::max(a.vector,b.vector)};
    return level;
}

void Reserve::add(Level& sum,const Level amount) noexcept {
    sum.integer+=amount.integer;
    sum.vector+=amount.vector;
}

void Reserve::settle(const std::size_t node) noexcept {
    top_[node]=higher(top_[2U*node],top_[2U*node+1U]);
    add(top_[node],shift_[node]);
}

// Every change concerns a prefix of the base sequence, because work that
// is issued early leaves its old place and joins the front. One walk to
// the root updates a prefix and another reads its maximum.
void Reserve::raise(const Count end,const Level amount) noexcept {
    std::size_t node=leaves_+end;
    if (end==leaves_) {
        add(top_[1],amount);
        add(shift_[1],amount);
        return;
    }
    while (node>1U) {
        if (node&1U) {
            add(top_[node-1U],amount);
            add(shift_[node-1U],amount);
        }
        node/=2U;
        settle(node);
    }
}

Reserve::Level Reserve::most(const Count end) const noexcept {
    if (end==leaves_) return top_[1];
    Level result{retired,retired};
    std::size_t node=leaves_+end;
    while (node>1U) {
        if (node&1U) result=higher(result,top_[node-1U]);
        node/=2U;
        add(result,shift_[node]);
    }
    return result;
}

// Two passes over the base sequence. The first finds the storage live
// during each block, the second what each block needs from each position.
void Reserve::profile(const Window& window,const Blocks& blocks) {
    const Count m=blocks.size();
    const std::span<const Count> sequence=blocks.sequence();
    left_.resize(window.values());
    for (Count v=0U;v<left_.size();++v) left_[v]=window.holders(v);
    after_.resize(sequence.size());
    Level now=bound_;
    for (Count b=0U;b<m;++b) {
        Level here=now;
        Level own{};
        const Range span=blocks.sites(b);
        for (Count k=span.first;k<span.end;++k) {
            const Count site=sequence[k];
            for (const Read& read : window.reads(site)) {
                if (!read.holds) continue;
                --left_[read.value];
                if (left_[read.value] || window.kept(read.value)) continue;
                const Level freed=unit(window.bank(read.value),-1);
                add(now,freed);
                if (!values_[read.value].shared) add(own,freed);
            }
            if (window.holders(site) || window.kept(site)) {
                const Level made=unit(window.bank(site),1);
                add(now,made);
                add(own,made);
            }
            here=higher(here,now);
            after_[k]=own;
        }
        top_[leaves_+b]=here;
        // While a site waits the block holds what the previous one left.
        Level rest=own;
        ahead_[static_cast<std::size_t>(span.end)+b]=own;
        for (Count k=span.end;k>span.first;--k) {
            const Count at=k-1U;
            rest=higher(rest,after_[at]);
            const Level before=at==span.first?Level{}:after_[at-1U];
            ahead_[static_cast<std::size_t>(at)+b]=higher(before,rest);
        }
    }
    for (std::size_t node=leaves_-1U;node>0U;--node) settle(node);
}

void Reserve::reset(const Window& window,const Blocks& blocks) {
    window_=&window;
    blocks_=&blocks;
    const Count m=blocks.size();
    values_.assign(window.values(),Value{});
    change_.assign(m,Level{});
    opened_.assign(m,0U);
    front_=0U;
    running_=0U;
    for (Count b=0U;b<m;++b) {
        for (const Read& read : blocks.inputs(b)) {
            if (!read.holds) continue;
            Readers& readers=values_[read.value].unopened;
            ++readers.count;
            readers.parity^=b;
        }
        for (const Read& out : blocks.outputs(b)) {
            if (!out.holds) continue;
            add(change_[b],unit(window.bank(out.value),1));
            for (const Reader& reader : window.readers(out.value))
                values_[out.value].inner|=reader.holds && blocks.owner(reader.site)==b;
        }
    }
    settled_=change_;
    const Pressure through=window.through();
    bound_=Level{static_cast<std::int32_t>(through.integer),static_cast<std::int32_t>(through.vector)};
    Count total=0U;
    for (Count v=0U;v<values_.size();++v) {
        Value& value=values_[v];
        value.unclosed=value.unopened;
        if (value.inner) {
            ++value.unclosed.count;
            value.unclosed.parity^=blocks.owner(v);
        }
        value.first=total;
        value.latest=total;
        value.bank=window.bank(v);
        value.kept=window.kept(v);
        value.shared=value.unclosed.count>1U;
        total+=value.unopened.count;
        if (v>=window.size() && (value.unopened.count || value.kept)) add(bound_,unit(value.bank,1));
        if (value.kept) continue;
        if (value.unopened.count==1U) add(change_[value.unopened.parity],unit(value.bank,-1));
        if (value.unclosed.count==1U) add(settled_[value.unclosed.parity],unit(value.bank,-1));
    }
    readers_.resize(total);
    for (Count b=0U;b<m;++b) {
        for (const Read& read : blocks.inputs(b)) {
            if (!read.holds) continue;
            Value& value=values_[read.value];
            readers_[value.latest]=b;
            ++value.latest;
        }
    }
    leaves_=std::bit_ceil(static_cast<std::size_t>(m));
    top_.assign(2U*leaves_,Level{retired,retired});
    shift_.assign(2U*leaves_,Level{});
    ahead_.assign(static_cast<std::size_t>(window.size())+m,Level{});
    profile(window,blocks);
}

bool Reserve::fits(const Pressure cap) const noexcept {
    const bool result=top_[1].integer<=static_cast<std::int32_t>(cap.integer) &&
                      top_[1].vector<=static_cast<std::int32_t>(cap.vector);
    return result;
}

Pressure Reserve::crest() const noexcept {
    const Pressure result{static_cast<Count>(top_[1].integer),static_cast<Count>(top_[1].vector),0U};
    return result;
}

bool Reserve::grows(const Count block) const noexcept {
    const bool result=change_[block].integer>0 || change_[block].vector>0;
    return result;
}

bool Reserve::room(const Count block,const Pressure cap) const noexcept {
    // The base sequence itself goes on once nothing else holds storage.
    if (block==front_ && !running_) return true;
    const Level limit{static_cast<std::int32_t>(cap.integer),static_cast<std::int32_t>(cap.vector)};
    const Range span=(*blocks_).sites(block);
    // A single site knows at once which shared values it is last to read.
    Level swell=settled_[block];
    if (span.end-span.first>1U) swell=ahead_[static_cast<std::size_t>(span.first)+block];
    if (swell.integer>0 && bound_.integer+swell.integer>limit.integer) return false;
    if (swell.vector>0 && bound_.vector+swell.vector>limit.vector) return false;
    return true;
}

bool Reserve::safe(const Count block,const Pressure cap) const noexcept {
    if (block==front_) return true;
    const Level limit{static_cast<std::int32_t>(cap.integer),static_cast<std::int32_t>(cap.vector)};
    const Level change=change_[block];
    if (change.integer<=0 && change.vector<=0) return true;
    const Level later=most(block);
    if (change.integer>0 && later.integer+change.integer>limit.integer) return false;
    if (change.vector>0 && later.vector+change.vector>limit.vector) return false;
    return true;
}

void Reserve::open(const Count block) {
    opened_[block]=1U;
    ++running_;
    add(bound_,ahead_[static_cast<std::size_t>((*blocks_).sites(block).first)+block]);
    Level early{};
    for (const Read& read : (*blocks_).inputs(block)) {
        if (!read.holds) continue;
        Value& value=values_[read.value];
        --value.unopened.count;
        value.unopened.parity^=block;
        if (value.kept) continue;
        if (readers_[value.latest-1U]==block) {
            // This was the last reader on the fallback path. The value now
            // ends at the previous reader that has not opened, if any.
            add(early,unit(value.bank,-1));
            --value.latest;
            while (value.latest>value.first && opened_[readers_[value.latest-1U]]) --value.latest;
            if (value.latest>value.first) raise(readers_[value.latest-1U]+1U,unit(value.bank,1));
        }
        if (value.unopened.count==1U) add(change_[value.unopened.parity],unit(value.bank,-1));
    }
    for (const Read& out : (*blocks_).outputs(block))
        if (out.holds) add(early,unit((*window_).bank(out.value),1));
    // The block leaves the fallback path. The walk that updates everything
    // before it passes the same ancestors, so one walk does both.
    top_[leaves_+block]=Level{retired,retired};
    raise(block,early);
    while (front_<(*blocks_).size() && opened_[front_]) ++front_;
}

void Reserve::advance(const Count block,const Count position) noexcept {
    const std::size_t at=static_cast<std::size_t>(position)+block;
    bound_.integer+=ahead_[at+1U].integer-ahead_[at].integer;
    bound_.vector+=ahead_[at+1U].vector-ahead_[at].vector;
    if (position+1U!=(*blocks_).sites(block).end) return;
    --running_;
    for (const Read& read : (*blocks_).inputs(block))
        if (read.holds) finish(values_[read.value],block);
    for (const Read& out : (*blocks_).outputs(block))
        if (values_[out.value].inner) finish(values_[out.value],block);
}

void Reserve::finish(Value& value,const Count block) noexcept {
    --value.unclosed.count;
    value.unclosed.parity^=block;
    if (value.kept || !value.shared) return;
    if (!value.unclosed.count) add(bound_,unit(value.bank,-1));
    if (value.unclosed.count==1U) add(settled_[value.unclosed.parity],unit(value.bank,-1));
}
} // namespace stx_priroda::stalls::detail
