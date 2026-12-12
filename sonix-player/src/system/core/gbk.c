#include "src/system/core/gbk.h"

#include "src/system/core/gbk_table.h"

static uint16_t lookup_gbk(uint8_t hi, uint8_t lo) {
	if (hi < 0x81 || hi > 0xFE || lo < 0x40 || lo > 0xFE || lo == 0x7F) {
		return 0;
	}
	return GBK_TO_UNICODE[(size_t)(hi - 0x81) * 191u + (size_t)(lo - 0x40)];
}

static size_t put_utf8_cp(char *dst, size_t room, uint32_t cp) {
	if (cp < 0x80u) {
		if (room < 1) {
			return 0;
		}
		dst[0] = (char)cp;
		return 1;
	}
	if (cp < 0x800u) {
		if (room < 2) {
			return 0;
		}
		dst[0] = (char)(0xC0u | (cp >> 6));
		dst[1] = (char)(0x80u | (cp & 0x3Fu));
		return 2;
	}
	if (cp < 0x10000u) {
		if (room < 3) {
			return 0;
		}
		dst[0] = (char)(0xE0u | (cp >> 12));
		dst[1] = (char)(0x80u | ((cp >> 6) & 0x3Fu));
		dst[2] = (char)(0x80u | (cp & 0x3Fu));
		return 3;
	}
	if (room < 4) {
		return 0;
	}
	dst[0] = (char)(0xF0u | (cp >> 18));
	dst[1] = (char)(0x80u | ((cp >> 12) & 0x3Fu));
	dst[2] = (char)(0x80u | ((cp >> 6) & 0x3Fu));
	dst[3] = (char)(0x80u | (cp & 0x3Fu));
	return 4;
}

bool gbk_is_valid_utf8(const uint8_t *buf, size_t len, bool allow_truncated_tail) {
	if (!buf && len > 0) {
		return false;
	}
	size_t i = 0;
	while (i < len) {
		uint8_t b0 = buf[i];
		if (b0 < 0x80u) {
			i++;
			continue;
		}

		size_t need = 0;
		uint32_t cp = 0;
		uint32_t min_cp = 0;
		if (b0 >= 0xC2u && b0 <= 0xDFu) {
			need = 2;
			cp = b0 & 0x1Fu;
			min_cp = 0x80u;
		} else if (b0 >= 0xE0u && b0 <= 0xEFu) {
			need = 3;
			cp = b0 & 0x0Fu;
			min_cp = 0x800u;
		} else if (b0 >= 0xF0u && b0 <= 0xF4u) {
			need = 4;
			cp = b0 & 0x07u;
			min_cp = 0x10000u;
		} else {
			return false; // stray continuation 0x80..0xBF, overlong 0xC0..0xC1, or >= 0xF5
		}

		size_t left = len - i;
		size_t avail = left < need ? left : need;
		for (size_t k = 1; k < avail; k++) {
			if ((buf[i + k] & 0xC0u) != 0x80u) {
				return false;
			}
			cp = (cp << 6) | (buf[i + k] & 0x3Fu);
		}
		if (left < need) {
			// Check obvious illegal prefix conditions even on truncated 3/4-byte tails.
			if (!allow_truncated_tail) {
				return false;
			}
			if (need == 3 && avail >= 2) {
				if (b0 == 0xE0u && buf[i + 1] < 0xA0u) {
					return false;
				}
				if (b0 == 0xEDu && buf[i + 1] >= 0xA0u) {
					return false; // surrogate range
				}
			} else if (need == 4 && avail >= 2) {
				if (b0 == 0xF0u && buf[i + 1] < 0x90u) {
					return false;
				}
				if (b0 == 0xF4u && buf[i + 1] > 0x8Fu) {
					return false;
				}
			}
			return true;
		}

		if (cp < min_cp || cp > 0x10FFFFu || (cp >= 0xD800u && cp <= 0xDFFFu)) {
			return false;
		}
		i += need;
	}
	return true;
}

bool gbk_looks_like_gbk(const uint8_t *buf, size_t len) {
	if (!buf || len == 0) {
		return false;
	}
	size_t valid_pairs = 0;
	size_t invalid_high = 0;
	for (size_t i = 0; i < len;) {
		uint8_t b = buf[i];
		if (b < 0x80u) {
			i++;
			continue;
		}
		if (b == 0x80u) { // Euro sign in CP936/GBK
			valid_pairs++;
			i++;
			continue;
		}
		if (i + 1 >= len) {
			// Ignore a single truncated GBK lead byte right at the end of a sample buffer.
			if (b < 0x81u || b > 0xFEu) {
				invalid_high++;
			}
			break;
		}
		if (lookup_gbk(b, buf[i + 1]) != 0) {
			valid_pairs++;
			i += 2;
		} else {
			invalid_high++;
			i++;
		}
	}
	return valid_pairs > 0 && valid_pairs * 2 >= invalid_high * 4;
}

size_t gbk_to_utf8(const uint8_t *src, size_t src_len, char *dst, size_t dst_cap) {
	if (!dst || dst_cap == 0) {
		return 0;
	}
	if (!src || src_len == 0) {
		dst[0] = '\0';
		return 0;
	}

	size_t out = 0;
	size_t max_out = dst_cap - 1u;
	for (size_t i = 0; i < src_len && out < max_out;) {
		uint8_t b = src[i];
		if (b < 0x80u) {
			dst[out++] = (char)b;
			i++;
			continue;
		}
		if (b == 0x80u) {
			size_t n = put_utf8_cp(dst + out, max_out - out, 0x20ACu);
			if (!n) {
				break;
			}
			out += n;
			i++;
			continue;
		}
		if (i + 1 < src_len) {
			uint16_t cp = lookup_gbk(b, src[i + 1]);
			if (cp != 0) {
				size_t n = put_utf8_cp(dst + out, max_out - out, cp);
				if (!n) {
					break;
				}
				out += n;
				i += 2;
				continue;
			}
		}
		size_t n = put_utf8_cp(dst + out, max_out - out, 0xFFFDu);
		if (!n) {
			break;
		}
		out += n;
		i++;
	}
	dst[out] = '\0';
	return out;
}
