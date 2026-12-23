// Loads that overlap a store still waiting in the store buffer, at every
// offset around a page boundary. The later page is touched first, so the two
// have unrelated physical addresses. Prints one line and returns the number
// of wrong loads. No library, so it also runs before anything else does.
typedef unsigned char Byte;
typedef unsigned long Word;
enum { page=4096, around=24 };
static Byte memory[4*page] __attribute__((aligned(4096)));

static long call(const long number,const long a,const long b,const long c) {
    register long x8 asm("x8")=number;
    register long x0 asm("x0")=a;
    register long x1 asm("x1")=b;
    register long x2 asm("x2")=c;
    asm volatile("svc #0" : "+r"(x0) : "r"(x8),"r"(x1),"r"(x2) : "memory");
    return x0;
}

// Store and load back to back. The division keeps the store's data late, so
// it is still pending when the load looks for it.
#define PAIR(name,store,load,type) \
static type name(Byte* const to,const Byte* const from,Word value,const Word one) { \
    type got; \
    asm volatile("udiv %[v],%[v],%[o]\n" store "\n" load "\n" \
                 : [g] "=&r"(got),[v] "+r"(value) : [t] "r"(to),[f] "r"(from),[o] "r"(one) : "memory"); \
    return got; \
}
PAIR(s8l8,"str %x[v],[%[t]]","ldr %x[g],[%[f]]",Word)
PAIR(s8l4,"str %x[v],[%[t]]","ldr %w[g],[%[f]]",Word)
PAIR(s8l1,"str %x[v],[%[t]]","ldrb %w[g],[%[f]]",Word)
PAIR(s4l8,"str %w[v],[%[t]]","ldr %x[g],[%[f]]",Word)
PAIR(s2l8,"strh %w[v],[%[t]]","ldr %x[g],[%[f]]",Word)
PAIR(s1l8,"strb %w[v],[%[t]]","ldr %x[g],[%[f]]",Word)
PAIR(s16l8,"stp %x[v],%x[v],[%[t]]","ldr %x[g],[%[f]]",Word)

typedef Word (*Test)(Byte*,const Byte*,Word,Word);

static void text(const char* s) {
    long n=0;
    while (s[n]) ++n;
    call(64,1,(long)s,n);
}

static void number(Word value) {
    char digits[24];
    int at=23;
    digits[at]=0;
    do { digits[--at]=(char)('0'+value%10); value/=10; } while (value);
    text(digits+at);
}

void begin(void) {
    static const Test tests[]={s8l8,s8l4,s8l1,s4l8,s2l8,s1l8,s16l8};
    static const int stored[]={8,8,8,4,2,1,16};
    static const int loaded[]={8,4,1,8,8,8,8};
    Word wrong=0;
    Word cases=0;
    for (int p=3;p>=0;--p) memory[p*page]=1;
    Byte* const edge=memory+2*page;
    for (Word t=0;t<sizeof(tests)/sizeof(*tests);++t) {
        for (int s=-around;s<around;++s) {
            for (int l=-around;l<around;++l) {
                Word want=0;
                const Word value=0x0102030405060708UL*(1+cases%7)+t;
                for (int k=-2*around;k<2*around;++k) edge[k]=(Byte)(k*37+(int)cases);
                asm volatile("dsb sy" : : : "memory");
                for (int k=loaded[t]-1;k>=0;--k) {
                    const int at=l+k-s;
                    Byte byte=(Byte)((l+k)*37+(int)cases);
                    if (at>=0 && at<stored[t]) byte=(Byte)(value>>(8*(at&7)));
                    want=want<<8|byte;
                }
                wrong+=tests[t](edge+s,edge+l,value,1)!=want;
                ++cases;
            }
        }
    }
    number(cases);
    text(" overlaps, ");
    number(wrong);
    text(" wrong\n");
    call(94,wrong?1:0,0,0);
}
asm(".globl _start\n_start:\n mov x29,xzr\n b begin\n");
