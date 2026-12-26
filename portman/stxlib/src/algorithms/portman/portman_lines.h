// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
#pragma once

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#define PORTMAN_LINES_NOEXCEPT noexcept
#else
#define PORTMAN_LINES_NOEXCEPT
#endif

typedef struct PortmanLineBatch {
    uint32_t consumed;
    uint32_t written;
} PortmanLineBatch;

// Scan input[start, length). Emit absolute byte offsets immediately after LF or
// lone CR. A CR immediately followed by LF contributes only the LF event.
// Input and output are disjoint, borrowed only for the call. Both extents must
// exist. Stop at the last slot filled or the end of input. Resume at start plus
// consumed. Empty suffix, invalid start, null storage or no room gives {0, 0}
// without a write. A nonempty valid call always consumes at least one byte.
#if defined(__clang__) && !defined(_WIN32)
__attribute__((visibility("hidden")))
#endif
PortmanLineBatch portman_line_batch(const char* input, uint32_t length, uint32_t start,
                                    uint32_t* output, uint32_t capacity) PORTMAN_LINES_NOEXCEPT;

#undef PORTMAN_LINES_NOEXCEPT
#ifdef __cplusplus
}
#endif
