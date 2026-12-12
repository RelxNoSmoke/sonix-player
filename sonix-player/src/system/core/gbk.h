#ifndef GBK_H
#define GBK_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

// Strict UTF-8 validation. When `allow_truncated_tail` is true, an incomplete
// valid multi-byte sequence right at the end of `buf` is accepted (useful when
// probing a fixed-size prefix of a file).
bool gbk_is_valid_utf8(const uint8_t *buf, size_t len, bool allow_truncated_tail);

// Heuristic check for non-UTF-8 GBK text: counts mapped 2-byte GBK pairs vs
// invalid high bytes (ignoring a single truncated lead byte at the very end).
bool gbk_looks_like_gbk(const uint8_t *buf, size_t len);

// Converts GBK/ASCII bytes to NUL-terminated UTF-8 inside `dst` (`dst_cap`
// bytes total). Never overflows `dst_cap`; returns bytes written excluding NUL.
size_t gbk_to_utf8(const uint8_t *src, size_t src_len, char *dst, size_t dst_cap);

#endif /* GBK_H */
