// expect: flagged
// arch: aarch64
// flags: -march=armv8-a+crc
// A CRC32 instruction.

unsigned crc_byte(unsigned crc, unsigned char byte) {
    return __builtin_arm_crc32b(crc, byte);
}
