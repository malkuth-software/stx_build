// A conventional binary range-maximum tree used only by the paired
// benchmark. Both builds retain identical clocks, movement and inputs.
void Encoder::prepare_maxima() {
    const Count gaps=aggregate_.sites+1U;
    maxima_.resize(2U*gaps);
    std::copy(pressure_.begin(),pressure_.end(),maxima_.begin()+gaps);
    for (Count i=gaps;i>1U;--i) {
        const Count parent=i-1U;
        maxima_[parent]=maximum_of(maxima_[parent*2U],maxima_[parent*2U+1U]);
    }
    aggregate_.peak=maxima_[1];
}

Pressure Encoder::maximum(const Count first,const Count end) const noexcept {
    Count left=aggregate_.sites+1U+first;
    Count right=aggregate_.sites+1U+end;
    Pressure result{};
    while (left<right) {
        if ((left&1U)!=0U) {
            result=maximum_of(result,maxima_[left]);
            ++left;
        }
        if ((right&1U)!=0U) {
            --right;
            result=maximum_of(result,maxima_[right]);
        }
        left/=2U;
        right/=2U;
    }
    return result;
}
