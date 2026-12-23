// Input for the simulated compiler. No headers, so that parsing it is the
// compiler's own work and not the file system's.
using Size=unsigned long;
using Word=unsigned int;

template<typename T,Size N>
struct Array {
    T items[N];
    constexpr T& operator[](const Size k) { return items[k]; }
    constexpr const T& operator[](const Size k) const { return items[k]; }
    constexpr Size size() const { return N; }
};

template<typename T>
constexpr T larger(const T a,const T b) { return a<b?b:a; }

struct Shape {
    virtual ~Shape();
    virtual double area() const =0;
    virtual int kind() const { return 0; }
};
struct Box final : Shape {
    double width;
    double height;
    Box(const double w,const double h) : width(w),height(h) {}
    double area() const override { return width*height; }
    int kind() const override { return 1; }
};
Shape::~Shape() {}

double total(const Shape* const* shapes,const Size count) {
    double sum=0.0;
    for (Size k=0;k<count;++k) {
        if (shapes[k]->kind()==1) sum+=shapes[k]->area();
        else sum-=1.0;
    }
    return sum;
}

template<typename T,Size N>
void sort(Array<T,N>& values) {
    for (Size gap=N/2;gap;gap/=2) {
        for (Size i=gap;i<N;++i) {
            const T held=values[i];
            Size j=i;
            for (;j>=gap && held<values[j-gap];j-=gap) values[j]=values[j-gap];
            values[j]=held;
        }
    }
}

Word crc(const unsigned char* bytes,const Size count) {
    Word state=0xffffffffU;
    for (Size k=0;k<count;++k) {
        state^=bytes[k];
        for (int bit=0;bit<8;++bit) state=(state>>1)^(0xedb88320U&(0U-(state&1U)));
    }
    return ~state;
}

int parse(const char* text,int& at) {
    int sign=1;
    if (text[at]=='-') {
        sign=-1;
        ++at;
    }
    int value=0;
    while (text[at]>='0' && text[at]<='9') value=value*10+(text[at++]-'0');
    switch (text[at]) {
    case 'k': value*=1000; ++at; break;
    case 'm': value*=1000000; ++at; break;
    case '%': value/=100; ++at; break;
    case ' ': ++at; break;
    default: break;
    }
    return sign*value;
}

Word mix(const Word* input,const int rows,const int columns) {
    Array<Word,64> sums{};
    for (int r=0;r<rows;++r) {
        for (int c=0;c<columns;++c) sums[static_cast<Size>(c&63)]+=input[r*columns+c]*static_cast<Word>(r+1);
    }
    sort(sums);
    Word best=0;
    for (Size k=0;k<sums.size();++k) best=larger(best,sums[k]^static_cast<Word>(k));
    return best;
}
