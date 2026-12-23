// One kind of wait, repeated, between two marks: waits KIND simulated|plain.
// Each kernel is a short loop whose waits can be worked out from the core's
// settings, so a stall trace of it shows whether cycles go to the right kind.
// Before the first mark the kernel runs once to fill the caches. No library.
typedef unsigned long Word;
enum { line=64, rounds=4096 };
static Word ring[(16<<20)/sizeof(Word)] __attribute__((aligned(4096)));
static int simulated;

static long call(const long number,const long a,const long b,const long c) {
    register long x8 asm("x8")=number;
    register long x0 asm("x0")=a;
    register long x1 asm("x1")=b;
    register long x2 asm("x2")=c;
    asm volatile("svc #0" : "+r"(x0) : "r"(x8),"r"(x1),"r"(x2) : "memory");
    return x0;
}

static void mark(void) {
    if (simulated) asm volatile("mov x0, #0\n .inst 0xff210110" : : : "x0","x1","memory");
}

static int same(const char* a,const char* b) {
    while (*a && *a==*b) { ++a; ++b; }
    return *a==*b;
}

// A cycle through every line of the first `bytes` of the ring, in an order
// no prefetcher follows.
static void link(const Word bytes) {
    const Word lines=bytes/line;
    const Word step=line/sizeof(Word);
    Word state=0x9e3779b97f4a7c15UL;
    // Sattolo's shuffle gives one cycle; ring[k*step] holds the next line.
    for (Word k=0;k<lines;++k) ring[k*step]=k;
    for (Word k=lines-1;k>0;--k) {
        state^=state<<13; state^=state>>7; state^=state<<17;
        const Word j=state%k;
        const Word t=ring[k*step]; ring[k*step]=ring[j*step]; ring[j*step]=t;
    }
    for (Word k=0;k<lines;++k) ring[k*step]=(Word)&ring[ring[k*step]*step];
}

static Word chase(Word count) {
    Word p=(Word)&ring[0];
    asm volatile("1: ldr %0,[%0]\n subs %1,%1,#1\n b.ne 1b" : "+r"(p),"+r"(count) : : "memory");
    return p;
}

static Word divide(Word count) {
    Word x=12345, one=1;
    asm volatile("1: udiv %0,%0,%2\n subs %1,%1,#1\n b.ne 1b" : "+r"(x),"+r"(count) : "r"(one));
    return x;
}

static Word multiply(Word count) {
    Word x=3;
    asm volatile("1: mul %0,%0,%0\n subs %1,%1,#1\n b.ne 1b" : "+r"(x),"+r"(count));
    return x;
}

// Taken or not by a bit of xorshift: half the branches go the unexpected way.
static Word branch(Word count) {
    Word s=0x2545f4914f6cdd1dUL, taken=0;
    asm volatile("1: eor %0,%0,%0,lsl #13\n eor %0,%0,%0,lsr #7\n eor %0,%0,%0,lsl #17\n"
                 " tbz %0,#40,2f\n add %1,%1,#1\n2: subs %2,%2,#1\n b.ne 1b"
                 : "+r"(s),"+r"(taken),"+r"(count));
    return taken;
}

// Each load reads what the store before it wrote.
static Word forward(Word count) {
    Word* const p=&ring[0];
    *p=0;
    asm volatile("1: ldr x9,[%1]\n add x9,x9,#1\n str x9,[%1]\n subs %0,%0,#1\n b.ne 1b"
                 : "+r"(count) : "r"(p) : "x9","memory");
    return *p;
}

// 16384 instructions, 64 KiB: twice the instruction cache.
static Word fetch(Word count) {
    Word a=0,b=0,c=0,d=0;
    asm volatile("1:\n .rept 4096\n add %0,%0,#1\n add %1,%1,#1\n add %2,%2,#1\n add %3,%3,#1\n .endr\n"
                 " subs %4,%4,#1\n b.ne 1b"
                 : "+r"(a),"+r"(b),"+r"(c),"+r"(d),"+r"(count));
    return a+b+c+d;
}

// One store to every line of 16 MiB: the stores wait for memory in a queue.
static Word queue(Word count) {
    Word* p=&ring[0];
    asm volatile("1: str %1,[%0],#64\n subs %1,%1,#1\n b.ne 1b" : "+r"(p),"+r"(count) : : "memory");
    return (Word)p;
}

static void number(Word value) {
    char digits[24];
    int at=23;
    digits[at]=0;
    do { digits[--at]=(char)('0'+value%10); value/=10; } while (value);
    long n=0;
    while (digits[at+n]) ++n;
    digits[at+n]='\n';
    call(64,1,(long)(digits+at),n+1);
}

void begin(const long argc,char** const argv) {
    if (argc!=3) call(93,2,0,0);
    simulated=same(argv[2],"simulated");
    const char* const kind=argv[1];
    Word result=0;
    if (same(kind,"l1") || same(kind,"l2") || same(kind,"memory")) {
        const Word bytes=same(kind,"l1")?(16<<10):same(kind,"l2")?(256<<10):(16<<20);
        link(bytes);
        chase(bytes/line);
        mark();
        result=chase(rounds);
        mark();
        result-=(Word)ring;
    } else if (same(kind,"divide")) {
        divide(16); mark(); result=divide(rounds); mark();
    } else if (same(kind,"multiply")) {
        multiply(16); mark(); result=multiply(rounds); mark();
    } else if (same(kind,"branch")) {
        branch(16); mark(); result=branch(rounds); mark();
    } else if (same(kind,"forward")) {
        forward(16); mark(); result=forward(rounds); mark();
    } else if (same(kind,"fetch")) {
        fetch(2); mark(); result=fetch(8); mark();
    } else if (same(kind,"queue")) {
        mark(); result=queue(rounds); mark();
        result-=(Word)ring;
    } else {
        call(93,3,0,0);
    }
    number(result);
    call(93,0,0,0);
}
asm(".globl _start\n_start:\n mov x29,xzr\n ldr x0,[sp]\n add x1,sp,#8\n b begin\n");
