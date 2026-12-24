// MIR.Core module 11, `test`: the fixed-seed generator of test.hpp.
// xoshiro256** and splitmix64 are transcribed from Blackman and Vigna's
// reference files (xoshiro256starstar.c and splitmix64.c, prng.di.unimi.it).

#include "mir/core/test.hpp"

namespace mir::core {

namespace {

// k in 1..63.
[[nodiscard]] u64 rotate_left(u64 x, u32 k) {
    u64 rotated = (x << k) | (x >> (64 - k));
    return rotated;
}

// One output of splitmix64, advancing `state`.
[[nodiscard]] u64 splitmix64_next(u64& state) {
    state += 0x9e3779b97f4a7c15;
    u64 z = state;
    z = (z ^ (z >> 30)) * 0xbf58476d1ce4e5b9;
    z = (z ^ (z >> 27)) * 0x94d049bb133111eb;
    u64 result = z ^ (z >> 31);
    return result;
}

// The low `width` bits, width 1..64.
[[nodiscard]] u64 width_mask(u32 width) {
    if (width == 64) {
        return ~static_cast<u64>(0);
    }
    u64 mask = (static_cast<u64>(1) << width) - 1;
    return mask;
}

// The low `width` bits, width 1..128.
[[nodiscard]] u128 width_mask_128(u32 width) {
    if (width == 128) {
        return ~static_cast<u128>(0);
    }
    u128 mask = (static_cast<u128>(1) << width) - 1;
    return mask;
}

// The fixed members of a width's boundary set, before the powers of two:
// 0, 1, 2, the maximum and its lower neighbour, the minimum and its upper
// neighbour (the other neighbours, maximum + 1 and minimum - 1, wrap to the
// minimum and the maximum).
constexpr u64 fixed_boundaries = 7;
// 2^k - 1, 2^k and 2^k + 1 for each k < width.
constexpr u64 boundaries_per_power = 3;

// The special classes of float_bits, in the order of the piece's list.
enum class FloatClass : u8 {
    zero,
    smallest_subnormal,
    largest_subnormal,
    smallest_normal,
    largest_finite,
    one,
    infinity,
    quiet_nan,
    signaling_nan,
    near_power_of_two,
    random_subnormal,
};

constexpr u64 float_classes = 11;

// The fields of a pattern: the biased exponent, the explicit integer bit
// (used by an explicit-integer format only) and the stored fraction.
struct FloatFields {
    u64 exponent;
    u64 integer;
    u128 fraction;
};

} // namespace

Generator generator_from_seed(u64 seed) {
    u64 state = seed;
    Generator generator = {};
    for (usize index = 0; index != 4; ++index) {
        generator.state[index] = splitmix64_next(state);
    }
    return generator;
}

u64 Generator::next() {
    u64 result = rotate_left(state[1] * 5, 7) * 9;
    u64 t = state[1] << 17;
    state[2] ^= state[0];
    state[3] ^= state[1];
    state[1] ^= state[2];
    state[0] ^= state[3];
    state[2] ^= t;
    state[3] = rotate_left(state[3], 45);
    return result;
}

// Lemire, "Fast random integer generation in an interval" (2019): the high
// word of next() * bound, redrawn only while the low word falls below
// 2^64 mod bound, the region where some results would have one more
// preimage than others.
u64 Generator::below(u64 bound) {
    require(bound != 0, MIR_SITE);
    u128 product = static_cast<u128>(next()) * bound;
    u64 low = static_cast<u64>(product);
    if (low < bound) {
        u64 wrapped = 0 - bound;
        u64 threshold = wrapped % bound;
        while (low < threshold) {
            product = static_cast<u128>(next()) * bound;
            low = static_cast<u64>(product);
        }
    }
    u64 value = static_cast<u64>(product >> 64);
    return value;
}

void Generator::fill(MutableBytes bytes) {
    usize offset = 0;
    while (bytes.count - offset >= 8) {
        store_le64(bytes.data + offset, next());
        offset += 8;
    }
    usize rest = bytes.count - offset;
    if (rest != 0) {
        u8 last[8] = {};
        store_le64(last, next());
        __builtin_memcpy(bytes.data + offset, last, rest);
    }
}

// The boundary set is indexed without being built: indices
// [0, fixed_boundaries) are the fixed members, the next 3 * width are
// 2^k + d - 1 for k = (i - 7) / 3 and d = (i - 7) % 3, and for signed the
// same count again negated. Duplicates (for small widths) are drawn more
// often; every member is reachable.
u64 Generator::boundary(u32 width, Interpretation interpret) {
    require(width >= 1 && width <= 64, MIR_SITE);
    u64 mask = width_mask(width);
    u64 coin = next();
    if ((coin & 1) == 0) {
        u64 uniform = next() & mask;
        return uniform;
    }
    bool is_signed = interpret == Interpretation::as_signed;
    u64 maximum_value = mask;
    u64 minimum_value = 0;
    if (is_signed) {
        maximum_value = mask >> 1;
        minimum_value = maximum_value + 1;
    }
    u64 fixed[fixed_boundaries] = {0, 1, 2, maximum_value, maximum_value - 1, minimum_value, minimum_value + 1};
    u64 per_sign = fixed_boundaries + boundaries_per_power * width;
    u64 count = per_sign;
    if (is_signed) {
        count = 2 * per_sign;
    }
    u64 index = below(count);
    bool negated = index >= per_sign;
    if (negated) {
        index -= per_sign;
    }
    u64 value = 0;
    if (index < fixed_boundaries) {
        value = fixed[index];
    } else {
        u64 power = (index - fixed_boundaries) / boundaries_per_power;
        u64 offset = (index - fixed_boundaries) % boundaries_per_power;
        value = (static_cast<u64>(1) << power) + offset - 1;
    }
    if (negated) {
        value = 0 - value;
    }
    u64 result = value & mask;
    return result;
}

// Every class is built from the field widths: all-ones exponent
// 2^exponent_bits - 1, bias 2^(exponent_bits - 1) - 1, the quiet bit the
// fraction's top bit, and for an explicit-integer format the integer bit set
// exactly when the exponent is not zero.
u128 Generator::float_bits(u32 exponent_bits, u32 significand_bits, bool explicit_integer_bit) {
    u32 integer_bits = 0;
    if (explicit_integer_bit) {
        integer_bits = 1;
    }
    require(exponent_bits >= 2 && exponent_bits <= 30, MIR_SITE);
    require(significand_bits >= integer_bits + 2, MIR_SITE);
    u32 fraction_bits = significand_bits - integer_bits;
    u32 total_bits = 1 + exponent_bits + significand_bits;
    require(total_bits <= 128, MIR_SITE);

    u64 choice = below(4);
    if (choice == 0) {
        u128 high = static_cast<u128>(next()) << 64;
        u128 uniform = (high | next()) & width_mask_128(total_bits);
        return uniform;
    }

    u64 exponent_all_ones = width_mask(exponent_bits);
    u64 bias = width_mask(exponent_bits - 1);
    u128 fraction_all_ones = width_mask_128(fraction_bits);
    u128 quiet_bit = static_cast<u128>(1) << (fraction_bits - 1);
    u128 payload_mask = width_mask_128(fraction_bits - 1);
    u128 random_fraction = ((static_cast<u128>(next()) << 64) | next()) & fraction_all_ones;
    u64 sign = next() & 1;

    FloatFields fields = {0, 0, 0};
    FloatClass chosen = static_cast<FloatClass>(below(float_classes));
    switch (chosen) {
    case FloatClass::zero:
        fields = {0, 0, 0};
        break;
    case FloatClass::smallest_subnormal:
        fields = {0, 0, 1};
        break;
    case FloatClass::largest_subnormal:
        fields = {0, 0, fraction_all_ones};
        break;
    case FloatClass::smallest_normal:
        fields = {1, 1, 0};
        break;
    case FloatClass::largest_finite:
        fields = {exponent_all_ones - 1, 1, fraction_all_ones};
        break;
    case FloatClass::one:
        fields = {bias, 1, 0};
        break;
    case FloatClass::infinity:
        fields = {exponent_all_ones, 1, 0};
        break;
    case FloatClass::quiet_nan:
        fields = {exponent_all_ones, 1, quiet_bit | (random_fraction & payload_mask)};
        break;
    case FloatClass::signaling_nan: {
        u128 payload = random_fraction & payload_mask;
        if (payload == 0) {
            payload = 1;
        }
        fields = {exponent_all_ones, 1, payload};
        break;
    }
    case FloatClass::near_power_of_two: {
        // The power of two with biased exponent p in [1, all ones - 1]; one
        // unit above it has fraction 1, one unit below it is the largest
        // fraction of exponent p - 1 (the largest subnormal when p is 1).
        u64 power = 1 + below(exponent_all_ones - 1);
        bool above = (next() & 1) != 0;
        if (above) {
            fields = {power, 1, 1};
        } else {
            u64 below_exponent = power - 1;
            u64 below_integer = 0;
            if (below_exponent != 0) {
                below_integer = 1;
            }
            fields = {below_exponent, below_integer, fraction_all_ones};
        }
        break;
    }
    case FloatClass::random_subnormal: {
        u128 fraction = random_fraction;
        if (fraction == 0) {
            fraction = 1;
        }
        fields = {0, 0, fraction};
        break;
    }
    default:
        trap(Fault::unreachable, MIR_SITE);
    }

    u128 bits = static_cast<u128>(sign) << (total_bits - 1);
    bits = bits | (static_cast<u128>(fields.exponent) << significand_bits);
    if (explicit_integer_bit) {
        bits = bits | (static_cast<u128>(fields.integer) << fraction_bits);
    }
    bits = bits | fields.fraction;
    return bits;
}

} // namespace mir::core
