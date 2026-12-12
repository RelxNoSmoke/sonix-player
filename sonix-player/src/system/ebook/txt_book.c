#include "src/system/ebook/epub_internal.h"
#include "src/system/core/gbk.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#define TXT_MAX_BYTES_8BIT (32u * 1024u)
#define TXT_MAX_BYTES_16BIT (64u * 1024u)
#define TXT_READ_CHUNK (64u * 1024u)

#define TXT_MAX_BLOCKS 20000u
#define TXT_MAX_SPANS 60000u
#define TXT_FIRST_BLOCKS 128u
#define TXT_FIRST_SPANS 256u

bool txt_path_is_txt(const char *path) {
	if (!path) {
		return false;
	}
	size_t len = strlen(path);
	return len >= 5 && strcasecmp(path + len - 4, ".txt") == 0;
}

static size_t put_utf8_cp(char *out, uint32_t cp) {
	if (cp < 0x80u) {
		out[0] = (char)cp;
		return 1;
	}
	if (cp < 0x800u) {
		out[0] = (char)(0xC0u | (cp >> 6));
		out[1] = (char)(0x80u | (cp & 0x3Fu));
		return 2;
	}
	if (cp < 0x10000u) {
		out[0] = (char)(0xE0u | (cp >> 12));
		out[1] = (char)(0x80u | ((cp >> 6) & 0x3Fu));
		out[2] = (char)(0x80u | (cp & 0x3Fu));
		return 3;
	}
	out[0] = (char)(0xF0u | (cp >> 18));
	out[1] = (char)(0x80u | ((cp >> 12) & 0x3Fu));
	out[2] = (char)(0x80u | ((cp >> 6) & 0x3Fu));
	out[3] = (char)(0x80u | (cp & 0x3Fu));
	return 4;
}

static size_t decode_utf16_to_utf8(const uint8_t *raw, size_t len, bool le, char *dst, size_t dst_cap) {
	if (!dst || dst_cap == 0) {
		return 0;
	}
	size_t out = 0;
	size_t max_out = dst_cap - 1u;
	for (size_t i = 0; i + 1 < len && out + 4 <= max_out; i += 2) {
		uint32_t unit = le ? (uint32_t)(raw[i] | ((uint32_t)raw[i + 1] << 8))
						   : (uint32_t)(((uint32_t)raw[i] << 8) | raw[i + 1]);
		if (unit >= 0xD800u && unit <= 0xDBFFu && i + 3 < len) {
			uint32_t low = le ? (uint32_t)(raw[i + 2] | ((uint32_t)raw[i + 3] << 8))
							  : (uint32_t)(((uint32_t)raw[i + 2] << 8) | raw[i + 3]);
			if (low >= 0xDC00u && low <= 0xDFFFu) {
				unit = 0x10000u + ((unit - 0xD800u) << 10) + (low - 0xDC00u);
				i += 2;
			}
		}
		if ((unit >= 0xD800u && unit <= 0xDFFFu) || unit == 0xFEFFu || unit == 0u) {
			continue;
		}
		out += put_utf8_cp(dst + out, unit);
	}
	dst[out] = '\0';
	return out;
}

static bool has_cjk_utf8(const uint8_t *buf, size_t len) {
	for (size_t i = 0; i + 2 < len; i++) {
		if (buf[i] >= 0xE3u && buf[i] <= 0xE9u && (buf[i + 1] & 0xC0u) == 0x80u && (buf[i + 2] & 0xC0u) == 0x80u) {
			return true;
		}
	}
	return false;
}

static bool has_cjk_utf16(const uint8_t *buf, size_t len, bool le) {
	for (size_t i = 0; i + 1 < len; i += 2) {
		uint16_t u = le ? (uint16_t)(buf[i] | ((uint16_t)buf[i + 1] << 8))
						: (uint16_t)(((uint16_t)buf[i] << 8) | buf[i + 1]);
		if ((u >= 0x3000u && u <= 0x9FFFu) || (u >= 0xF900u && u <= 0xFAFFu) || (u >= 0xFF00u && u <= 0xFFEFu)) {
			return true;
		}
	}
	return false;
}

// Advances *pos over one UTF-8 character and returns its codepoint.
static uint32_t utf8_next(const char *s, size_t len, size_t *pos) {
	const unsigned char *p = (const unsigned char *)s + *pos;
	size_t left = len - *pos;
	if (!left) {
		return 0;
	}
	uint32_t cp = p[0];
	size_t n = 1;
	if (cp >= 0xF0u && left >= 4) {
		cp = ((cp & 0x07u) << 18) | ((p[1] & 0x3Fu) << 12) | ((p[2] & 0x3Fu) << 6) | (p[3] & 0x3Fu);
		n = 4;
	} else if (cp >= 0xE0u && left >= 3) {
		cp = ((cp & 0x0Fu) << 12) | ((p[1] & 0x3Fu) << 6) | (p[2] & 0x3Fu);
		n = 3;
	} else if (cp >= 0xC0u && left >= 2) {
		cp = ((cp & 0x1Fu) << 6) | (p[1] & 0x3Fu);
		n = 2;
	}
	*pos += n;
	return cp;
}

static bool is_ws_utf8_at(const char *s, size_t len, size_t *step) {
	if (len == 0) {
		return false;
	}
	unsigned char c = (unsigned char)s[0];
	if (c == ' ' || c == '\t' || c == '\r' || c == '\n') {
		*step = 1;
		return true;
	}
	// Ideographic space U+3000 (\xE3\x80\x80) or UTF-8 BOM U+FEFF (\xEF\xBB\xBF)
	if (len >= 3 && (unsigned char)s[0] == 0xE3u && (unsigned char)s[1] == 0x80u && (unsigned char)s[2] == 0x80u) {
		*step = 3;
		return true;
	}
	if (len >= 3 && (unsigned char)s[0] == 0xEFu && (unsigned char)s[1] == 0xBBu && (unsigned char)s[2] == 0xBFu) {
		*step = 3;
		return true;
	}
	return false;
}

static void trim_utf8_bounds(const char *s, size_t len, size_t *start_out, size_t *end_out) {
	size_t a = 0;
	while (a < len) {
		size_t step = 0;
		if (!is_ws_utf8_at(s + a, len - a, &step)) {
			break;
		}
		a += step;
	}
	size_t b = len;
	while (b > a) {
		unsigned char c = (unsigned char)s[b - 1];
		if (c == ' ' || c == '\t' || c == '\r' || c == '\n') {
			b--;
			continue;
		}
		if (b >= a + 3 && (unsigned char)s[b - 3] == 0xE3u && (unsigned char)s[b - 2] == 0x80u &&
			(unsigned char)s[b - 1] == 0x80u) {
			b -= 3;
			continue;
		}
		break;
	}
	*start_out = a;
	*end_out = b;
}

static bool is_chapter_numeral(uint32_t cp) {
	if ((cp >= '0' && cp <= '9') || (cp >= 0xFF10u && cp <= 0xFF19u)) {
		return true;
	}
	switch (cp) {
	case 0x3007u: // 〇
	case 0x96F6u: // 零
	case 0x4E00u: // 一
	case 0x4E8Cu: // 二
	case 0x4E09u: // 三
	case 0x56DBu: // 四
	case 0x4E94u: // 五
	case 0x516Du: // 六
	case 0x4E03u: // 七
	case 0x516Bu: // 八
	case 0x4E5Du: // 九
	case 0x5341u: // 十
	case 0x767Eu: // 百
	case 0x5343u: // 千
	case 0x4E07u: // 万
	case 0x842Cu: // 萬
	case 0x4E24u: // 两
	case 0x5169u: // 兩
	case 0x58F9u: // 壹
	case 0x8D30u: // 贰
	case 0x8CB3u: // 貳
	case 0x53C1u: // 叁
	case 0x53C3u: // 參
	case 0x8086u: // 肆
	case 0x4F0Du: // 伍
	case 0x9646u: // 陆
	case 0x9678u: // 陸
	case 0x67D2u: // 柒
	case 0x634Cu: // 捌
	case 0x7396u: // 玖
	case 0x62FEu: // 拾
	case 0x4F70u: // 佰
	case 0x4EDFu: // 仟
		return true;
	default:
		return false;
	}
}

static bool is_chapter_unit(uint32_t cp) {
	switch (cp) {
	case 0x7AE0u: // 章
	case 0x8282u: // 节
	case 0x7BC0u: // 節
	case 0x56DEu: // 回
	case 0x5377u: // 卷
	case 0x90E8u: // 部
	case 0x7BC7u: // 篇
	case 0x96C6u: // 集
	case 0x5E55u: // 幕
	case 0x8BDDu: // 话
	case 0x8A71u: // 話
		return true;
	default:
		return false;
	}
}

static bool is_special_boundary(uint32_t cp) {
	return cp == 0 || cp == ' ' || cp == '\t' || cp == 0x3000u || cp == ':' || cp == 0xFF1Au || cp == 0x3001u ||
		   cp == '-' || cp == '.' || cp == 0x3002u || cp == '(' || cp == 0xFF08u || cp == '[' || cp == 0x3010u;
}

static bool is_chapter_heading(const char *s, size_t len) {
	if (!s || len == 0 || len > 96u) {
		return false;
	}

	size_t pos = 0;
	uint32_t first = utf8_next(s, len, &pos);
	// Pattern 1: 第 + [1..12 numerals] + 章/节/回/卷/部/篇/集/幕/话
	if (first == 0x7B2Cu) { // 第
		int nums = 0;
		size_t save = pos;
		uint32_t cp = utf8_next(s, len, &save);
		while (cp && is_chapter_numeral(cp) && nums < 12) {
			nums++;
			pos = save;
			cp = utf8_next(s, len, &save);
		}
		if (nums > 0 && is_chapter_unit(cp)) {
			return len <= 84u;
		}
		return false;
	}

	// Pattern 2: common Chinese prologue/epilogue headings
	static const char *const CN_PREFIXES[] = {
		"\xE5\xBA\x8F\xE7\xAB\xA0",             // 序章
		"\xE5\xBA\x8F\xE8\xA8\x80",             // 序言
		"\xE6\xA5\x94\xE5\xAD\x90",             // 楔子
		"\xE5\xBC\x95\xE5\xAD\x90",             // 引子
		"\xE5\x89\x8D\xE8\xA8\x80",             // 前言
		"\xE5\xB0\xBE\xE5\xA3\xB0",             // 尾声
		"\xE5\xB0\xBE\xE8\x81\xB2",             // 尾聲
		"\xE5\x90\x8E\xE8\xAE\xB0",             // 后记
		"\xE5\xBE\x8C\xE8\xA8\x98",             // 後記
		"\xE7\x95\xAA\xE5\xA4\x96",             // 番外
		"\xE7\xBB\x88\xE7\xAB\xA0",             // 终章
		"\xE7\xB5\x82\xE7\xAB\xA0",             // 終章
		"\xE5\xA4\xA7\xE7\xBB\x93\xE5\xB1\x80", // 大结局
		"\xE5\xA4\xA7\xE7\xB5\x90\xE5\xB1\x80", // 大結局
	};
	for (size_t i = 0; i < sizeof(CN_PREFIXES) / sizeof(CN_PREFIXES[0]); i++) {
		size_t plen = strlen(CN_PREFIXES[i]);
		if (len >= plen && memcmp(s, CN_PREFIXES[i], plen) == 0) {
			if (len == plen) {
				return true;
			}
			size_t next_pos = plen;
			uint32_t next_cp = utf8_next(s, len, &next_pos);
			return is_special_boundary(next_cp);
		}
	}

	// Pattern 3: English Chapter / Prologue / Epilogue
	if (len >= 8 && strncasecmp(s, "Chapter ", 8) == 0) {
		return true;
	}
	if (len >= 8 && strncasecmp(s, "Prologue", 8) == 0 && (len == 8 || s[8] == ' ' || s[8] == ':')) {
		return true;
	}
	if (len >= 8 && strncasecmp(s, "Epilogue", 8) == 0 && (len == 8 || s[8] == ' ' || s[8] == ':')) {
		return true;
	}
	return false;
}

static bool detect_encoding(FILE *f, uint64_t file_size, uint8_t *enc_out, uint64_t *start_off_out, bool *is_zh_out) {
	uint8_t sample[16384];
	if (fseeko(f, 0, SEEK_SET) != 0) {
		return false;
	}
	size_t n = fread(sample, 1, sizeof(sample), f);
	if (n == 0) {
		return false;
	}

	*is_zh_out = false;
	if (n >= 2 && sample[0] == 0xFFu && sample[1] == 0xFEu) {
		*enc_out = TXT_ENC_UTF16LE;
		*start_off_out = 2;
		*is_zh_out = has_cjk_utf16(sample + 2, n - 2, true);
		return true;
	}
	if (n >= 2 && sample[0] == 0xFEu && sample[1] == 0xFFu) {
		*enc_out = TXT_ENC_UTF16BE;
		*start_off_out = 2;
		*is_zh_out = has_cjk_utf16(sample + 2, n - 2, false);
		return true;
	}
	if (n >= 3 && sample[0] == 0xEFu && sample[1] == 0xBBu && sample[2] == 0xBFu) {
		*enc_out = TXT_ENC_UTF8;
		*start_off_out = 3;
		*is_zh_out = has_cjk_utf8(sample + 3, n - 3);
		return true;
	}

	*start_off_out = 0;
	const uint8_t *probe = sample;
	size_t probe_len = n;
	bool has_high = false;
	for (size_t i = 0; i < n; i++) {
		if (sample[i] >= 0x80u) {
			has_high = true;
			break;
		}
	}

	// If the opening 16 KB is purely ASCII, scan ahead for the first non-ASCII
	// region so a file with an English preface does not misdetect GBK vs UTF-8.
	uint8_t extra[8192];
	if (!has_high && (uint64_t)n < file_size) {
		uint8_t scan_buf[8192];
		size_t got = 0;
		while ((got = fread(scan_buf, 1, sizeof(scan_buf), f)) > 0) {
			size_t high_at = 0;
			while (high_at < got && scan_buf[high_at] < 0x80u) {
				high_at++;
			}
			if (high_at < got) {
				size_t copy = got - high_at;
				if (copy > sizeof(extra)) {
					copy = sizeof(extra);
				}
				memcpy(extra, scan_buf + high_at, copy);
				if (copy < sizeof(extra)) {
					copy += fread(extra + copy, 1, sizeof(extra) - copy, f);
				}
				probe = extra;
				probe_len = copy;
				has_high = true;
				break;
			}
		}
	}

	if (!has_high) {
		*enc_out = TXT_ENC_UTF8;
		*is_zh_out = false;
		return true;
	}

	if (gbk_is_valid_utf8(probe, probe_len, true)) {
		*enc_out = TXT_ENC_UTF8;
		*is_zh_out = has_cjk_utf8(probe, probe_len);
	} else if (gbk_looks_like_gbk(probe, probe_len)) {
		*enc_out = TXT_ENC_GBK;
		*is_zh_out = true;
	} else {
		*enc_out = TXT_ENC_UTF8;
		*is_zh_out = has_cjk_utf8(probe, probe_len);
	}
	return true;
}

typedef struct {
	ebook_t *book;
	uint64_t sec_start;
	uint64_t last_break;
	bool sec_has_text;
	uint32_t max_sec;
	bool pending_toc;
	char pending_label[160];
} index_state_t;

static void flush_section(index_state_t *st, uint64_t end_off) {
	if (end_off <= st->sec_start) {
		return;
	}
	ebook_t *book = st->book;
	while (st->sec_start < end_off) {
		if (book->spine_count >= EPUB_MAX_SPINE) {
			break;
		}
		uint64_t span = end_off - st->sec_start;
		uint32_t limit = (book->spine_count + 1u == EPUB_MAX_SPINE) ? EPUB_MAX_CHAPTER : st->max_sec;
		uint32_t len = span > limit ? limit : (uint32_t)span;
		uint32_t spine_idx = book->spine_count;
		book->spine[spine_idx].txt_offset = st->sec_start;
		book->spine[spine_idx].txt_len = len;
		if (book->weights) {
			book->weights[spine_idx] = len;
			book->weights_total += len;
		}
		book->spine_count++;

		if (st->pending_toc && st->pending_label[0] && book->toc_count < EPUB_MAX_TOC) {
			char *lbl = arena_strdup(&book->book_arena, st->pending_label);
			if (lbl) {
				ebook_toc_entry_t *e = &book->toc[book->toc_count++];
				e->label = lbl;
				e->spine = spine_idx;
				e->depth = 0;
			}
			st->pending_toc = false;
			st->pending_label[0] = '\0';
		}

		st->sec_start += len;
	}
	st->last_break = st->sec_start;
	st->sec_has_text = false;
	st->pending_toc = false;
	st->pending_label[0] = '\0';
}

static size_t line_to_utf8(uint8_t enc, const uint8_t *raw, size_t len, char *out, size_t out_cap) {
	if (enc == TXT_ENC_UTF16LE) {
		return decode_utf16_to_utf8(raw, len, true, out, out_cap);
	}
	if (enc == TXT_ENC_UTF16BE) {
		return decode_utf16_to_utf8(raw, len, false, out, out_cap);
	}
	if (enc == TXT_ENC_GBK) {
		return gbk_to_utf8(raw, len, out, out_cap);
	}
	size_t n = len < out_cap - 1u ? len : out_cap - 1u;
	memcpy(out, raw, n);
	out[n] = '\0';
	return n;
}

static void handle_line(index_state_t *st, uint64_t line_start, uint64_t line_end, uint64_t line_next,
						const uint8_t *raw, size_t raw_len, bool truncated) {
	char utf8[768];
	size_t ulen = 0;
	bool heading = false;
	size_t trimmed_start = 0, trimmed_end = 0;

	if (!truncated && raw_len <= 256u) {
		ulen = line_to_utf8(st->book->txt_encoding, raw, raw_len, utf8, sizeof(utf8));
		trim_utf8_bounds(utf8, ulen, &trimmed_start, &trimmed_end);
		if (trimmed_end > trimmed_start) {
			heading = is_chapter_heading(utf8 + trimmed_start, trimmed_end - trimmed_start);
		}
	} else {
		// Long lines are prose; treat non-ASCII/non-space content as text.
		for (size_t i = 0; i < raw_len; i++) {
			if (raw[i] != ' ' && raw[i] != '\t' && raw[i] != '\r' && raw[i] != '\n' && raw[i] != 0) {
				trimmed_end = 1;
				break;
			}
		}
	}

	bool has_text = trimmed_end > trimmed_start;
	if (heading) {
		if (st->sec_has_text && line_start > st->sec_start) {
			flush_section(st, line_start);
		} else if (!st->sec_has_text) {
			// Drop leading blank-only lines before an explicit chapter heading.
			st->sec_start = line_start;
		}
		size_t tlen = trimmed_end - trimmed_start;
		if (tlen >= sizeof(st->pending_label)) {
			tlen = sizeof(st->pending_label) - 1u;
			while (tlen > 0 && ((unsigned char)utf8[trimmed_start + tlen] & 0xC0u) == 0x80u) {
				tlen--;
			}
		}
		memcpy(st->pending_label, utf8 + trimmed_start, tlen);
		st->pending_label[tlen] = '\0';
		st->pending_toc = true;
	}

	if (has_text) {
		st->sec_has_text = true;
	}

	if (line_end - st->sec_start > st->max_sec && st->last_break > st->sec_start) {
		flush_section(st, st->last_break);
	}
	if (line_next - st->sec_start > st->max_sec) {
		// Split oversized single line cleanly on an encoding boundary when needed.
		uint64_t target = st->sec_start + st->max_sec;
		if (st->book->txt_encoding == TXT_ENC_UTF16LE || st->book->txt_encoding == TXT_ENC_UTF16BE) {
			target &= ~1ull;
		}
		if (target > st->sec_start && target <= line_next) {
			flush_section(st, target);
		} else {
			flush_section(st, line_next);
		}
	}
	st->last_break = line_next;
}

static bool build_txt_index(ebook_t *book, FILE *f, uint64_t start_off, uint64_t file_size) {
	uint8_t *buf = malloc(TXT_READ_CHUNK);
	if (!buf) {
		return false;
	}
	if (fseeko(f, (off_t)start_off, SEEK_SET) != 0) {
		free(buf);
		return false;
	}

	bool is_utf16 = (book->txt_encoding == TXT_ENC_UTF16LE || book->txt_encoding == TXT_ENC_UTF16BE);
	index_state_t st;
	memset(&st, 0, sizeof(st));
	st.book = book;
	st.sec_start = start_off;
	st.last_break = start_off;
	st.max_sec = is_utf16 ? TXT_MAX_BYTES_16BIT : TXT_MAX_BYTES_8BIT;

	uint8_t line_raw[512];
	size_t line_raw_len = 0;
	bool line_trunc = false;
	uint64_t line_start = start_off;
	uint64_t cur_off = start_off;
	bool skip_next_lf = false;

	size_t carry = 0;
	for (;;) {
		size_t got = fread(buf + carry, 1, TXT_READ_CHUNK - carry, f);
		size_t total = carry + got;
		if (total == 0) {
			break;
		}
		size_t step_limit = total;
		if (is_utf16 && (total & 1u) != 0 && got > 0) {
			step_limit = total - 1u;
		}

		size_t i = 0;
		if (!is_utf16) {
			while (i < step_limit) {
				uint8_t b = buf[i];
				if (skip_next_lf) {
					skip_next_lf = false;
					if (b == '\n') {
						line_start++;
						cur_off++;
						i++;
						continue;
					}
				}
				if (b == '\n' || b == '\r') {
					uint64_t lend = cur_off;
					uint64_t lnext = cur_off + 1u;
					if (b == '\r') {
						if (i + 1 < step_limit) {
							if (buf[i + 1] == '\n') {
								lnext++;
								cur_off++;
								i++;
							}
						} else {
							skip_next_lf = true;
						}
					}
					cur_off++;
					i++;
					handle_line(&st, line_start, lend, lnext, line_raw, line_raw_len, line_trunc);
					line_start = lnext;
					line_raw_len = 0;
					line_trunc = false;
				} else {
					if (line_raw_len < sizeof(line_raw)) {
						line_raw[line_raw_len++] = b;
					} else {
						line_trunc = true;
					}
					cur_off++;
					i++;
				}
			}
			carry = 0;
		} else {
			bool le = (book->txt_encoding == TXT_ENC_UTF16LE);
			while (i + 1 < step_limit) {
				uint16_t u = le ? (uint16_t)(buf[i] | ((uint16_t)buf[i + 1] << 8))
								: (uint16_t)(((uint16_t)buf[i] << 8) | buf[i + 1]);
				if (skip_next_lf) {
					skip_next_lf = false;
					if (u == 0x000Au) {
						line_start += 2u;
						cur_off += 2u;
						i += 2u;
						continue;
					}
				}
				if (u == 0x000Au || u == 0x000Du) {
					uint64_t lend = cur_off;
					uint64_t lnext = cur_off + 2u;
					if (u == 0x000Du) {
						if (i + 3 < step_limit) {
							uint16_t nxt = le ? (uint16_t)(buf[i + 2] | ((uint16_t)buf[i + 3] << 8))
											  : (uint16_t)(((uint16_t)buf[i + 2] << 8) | buf[i + 3]);
							if (nxt == 0x000Au) {
								lnext += 2u;
								cur_off += 2u;
								i += 2u;
							}
						} else {
							skip_next_lf = true;
						}
					}
					cur_off += 2u;
					i += 2u;
					handle_line(&st, line_start, lend, lnext, line_raw, line_raw_len, line_trunc);
					line_start = lnext;
					line_raw_len = 0;
					line_trunc = false;
				} else {
					if (line_raw_len + 2u <= sizeof(line_raw)) {
						line_raw[line_raw_len++] = buf[i];
						line_raw[line_raw_len++] = buf[i + 1];
					} else {
						line_trunc = true;
					}
					cur_off += 2u;
					i += 2u;
				}
			}
			carry = total - step_limit;
			if (carry > 0) {
				buf[0] = buf[step_limit];
			}
		}

		if (got == 0 || book->spine_count >= EPUB_MAX_SPINE) {
			break;
		}
	}

	free(buf);

	if (line_raw_len > 0 && cur_off > line_start) {
		handle_line(&st, line_start, cur_off, cur_off, line_raw, line_raw_len, line_trunc);
	}
	if (st.sec_start < file_size && (st.sec_has_text || book->spine_count == 0) &&
		book->spine_count < EPUB_MAX_SPINE) {
		flush_section(&st, file_size);
	}

	return book->spine_count > 0;
}

bool txt_book_open(ebook_t *book, const char *path) {
	FILE *f = fopen(path, "rb");
	if (!f) {
		return false;
	}
	if (fseeko(f, 0, SEEK_END) != 0) {
		fclose(f);
		return false;
	}
	off_t fsz = ftello(f);
	if (fsz <= 0) {
		fclose(f);
		return false;
	}
	uint64_t file_size = (uint64_t)fsz;

	uint8_t enc = TXT_ENC_UTF8;
	uint64_t start_off = 0;
	bool is_zh = false;
	if (!detect_encoding(f, file_size, &enc, &start_off, &is_zh) || start_off >= file_size) {
		fclose(f);
		return false;
	}

	book->is_txt = true;
	book->txt_file = f;
	book->txt_encoding = enc;

	const char *slash = strrchr(path, '/');
	const char *base = slash ? slash + 1 : path;
	size_t blen = strlen(base);
	if (blen > 4) {
		blen -= 4;
	}
	book->title = arena_strndup(&book->book_arena, base, blen);
	if (is_zh) {
		book->language = arena_strdup(&book->book_arena, "zh");
	}

	book->spine = arena_calloc(&book->book_arena, EPUB_MAX_SPINE, sizeof(epub_spine_entry_t));
	book->weights = arena_calloc(&book->book_arena, EPUB_MAX_SPINE, sizeof(*book->weights));
	book->toc = arena_calloc(&book->book_arena, EPUB_MAX_TOC, sizeof(ebook_toc_entry_t));
	if (!book->spine || !book->weights || !book->toc) {
		return false;
	}

	return build_txt_index(book, f, start_off, file_size);
}

static size_t sanitize_utf8(const char *src, size_t len, char *dst, size_t dst_cap) {
	if (!dst || dst_cap == 0) {
		return 0;
	}
	size_t out = 0;
	size_t max_out = dst_cap - 1u;
	uint8_t prev = 0;
	for (size_t i = 0; i < len && out < max_out;) {
		unsigned char b = (unsigned char)src[i];
		if (b == '\r') {
			dst[out++] = '\n';
			prev = '\r';
			i++;
			continue;
		}
		if (b == '\n') {
			if (prev != '\r') {
				dst[out++] = '\n';
			}
			prev = '\n';
			i++;
			continue;
		}
		if (b == '\t') {
			size_t sp = max_out - out < 4 ? max_out - out : 4;
			memcpy(dst + out, "    ", sp);
			out += sp;
			prev = ' ';
			i++;
			continue;
		}
		if (b < 0x20u || b == 0x7Fu) {
			i++;
			continue;
		}
		if (b < 0x80u) {
			dst[out++] = (char)b;
			prev = b;
			i++;
			continue;
		}
		// Skip UTF-8 BOM U+FEFF if present.
		if (i + 2 < len && b == 0xEFu && (unsigned char)src[i + 1] == 0xBBu && (unsigned char)src[i + 2] == 0xBFu) {
			i += 3;
			continue;
		}
		size_t need = (b & 0xE0u) == 0xC0u ? 2 : (b & 0xF0u) == 0xE0u ? 3 : (b & 0xF8u) == 0xF0u ? 4 : 0;
		if (need >= 2 && i + need <= len && gbk_is_valid_utf8((const uint8_t *)src + i, need, false)) {
			if (out + need > max_out) {
				break;
			}
			memcpy(dst + out, src + i, need);
			out += need;
			prev = 0x80u;
			i += need;
		} else {
			if (out + 3 <= max_out) {
				out += put_utf8_cp(dst + out, 0xFFFDu);
			}
			i++;
		}
	}
	dst[out] = '\0';
	return out;
}

bool txt_book_open_chapter(ebook_t *book, uint32_t spine_index) {
	if (!book || !book->is_txt || !book->txt_file || spine_index >= book->spine_count) {
		return false;
	}

	uint64_t off = book->spine[spine_index].txt_offset;
	uint32_t raw_len = book->spine[spine_index].txt_len;
	if (raw_len == 0 || raw_len > EPUB_MAX_CHAPTER) {
		return false;
	}

	uint8_t *raw = malloc(raw_len);
	if (!raw) {
		return false;
	}
	if (fseeko(book->txt_file, (off_t)off, SEEK_SET) != 0 || fread(raw, 1, raw_len, book->txt_file) != raw_len) {
		free(raw);
		return false;
	}

	size_t utf8_cap = (size_t)raw_len * 4u + 1u;
	char *utf8 = malloc(utf8_cap);
	if (!utf8) {
		free(raw);
		return false;
	}

	size_t utf8_len = 0;
	if (book->txt_encoding == TXT_ENC_UTF16LE || book->txt_encoding == TXT_ENC_UTF16BE) {
		size_t tmp_cap = (size_t)raw_len * 2u + 1u;
		char *tmp = malloc(tmp_cap);
		if (!tmp) {
			free(utf8);
			free(raw);
			return false;
		}
		size_t tlen = decode_utf16_to_utf8(raw, raw_len, book->txt_encoding == TXT_ENC_UTF16LE, tmp, tmp_cap);
		utf8_len = sanitize_utf8(tmp, tlen, utf8, utf8_cap);
		free(tmp);
	} else if (book->txt_encoding == TXT_ENC_GBK) {
		size_t tmp_cap = (size_t)raw_len * 3u + 1u;
		char *tmp = malloc(tmp_cap);
		if (!tmp) {
			free(utf8);
			free(raw);
			return false;
		}
		size_t tlen = gbk_to_utf8(raw, raw_len, tmp, tmp_cap);
		utf8_len = sanitize_utf8(tmp, tlen, utf8, utf8_cap);
		free(tmp);
	} else {
		utf8_len = sanitize_utf8((const char *)raw, raw_len, utf8, utf8_cap);
	}
	free(raw);

	char *pool = arena_alloc(&book->chapter_arena, utf8_len + 2u);
	if (!pool) {
		free(utf8);
		return false;
	}
	uint32_t pool_len = 0;

	uint32_t block_cap = TXT_FIRST_BLOCKS;
	ebook_block_t *blocks = arena_calloc(&book->chapter_arena, block_cap, sizeof(*blocks));
	uint32_t span_cap = TXT_FIRST_SPANS;
	ebook_span_t *spans = arena_calloc(&book->chapter_arena, span_cap, sizeof(*spans));
	if (!blocks || !spans) {
		free(utf8);
		ebook_close_chapter(book);
		return false;
	}
	uint32_t block_count = 0;
	uint32_t span_count = 0;

	size_t pos = 0;
	while (pos < utf8_len) {
		size_t eol = pos;
		while (eol < utf8_len && utf8[eol] != '\n') {
			eol++;
		}
		size_t line_len = eol - pos;

		// Skip empty/whitespace-only lines; keep leading indentation for prose.
		size_t ts = 0, te = 0;
		trim_utf8_bounds(utf8 + pos, line_len, &ts, &te);
		if (te > ts) {
			bool heading = (block_count == 0) && is_chapter_heading(utf8 + pos + ts, te - ts);
			size_t copy_start = heading ? pos + ts : pos;
			size_t copy_len = pos + te - copy_start;

			if (block_count == block_cap && block_cap < TXT_MAX_BLOCKS) {
				uint32_t want = block_cap * 2u;
				if (want > TXT_MAX_BLOCKS) {
					want = TXT_MAX_BLOCKS;
				}
				ebook_block_t *nb = arena_calloc(&book->chapter_arena, want, sizeof(*nb));
				if (!nb) {
					break;
				}
				memcpy(nb, blocks, (size_t)block_count * sizeof(*nb));
				blocks = nb;
				block_cap = want;
			}
			if (span_count == span_cap && span_cap < TXT_MAX_SPANS) {
				uint32_t want = span_cap * 2u;
				if (want > TXT_MAX_SPANS) {
					want = TXT_MAX_SPANS;
				}
				ebook_span_t *ns = arena_calloc(&book->chapter_arena, want, sizeof(*ns));
				if (!ns) {
					break;
				}
				memcpy(ns, spans, (size_t)span_count * sizeof(*ns));
				spans = ns;
				span_cap = want;
			}
			if (block_count >= block_cap || span_count >= span_cap) {
				break;
			}

			memcpy(pool + pool_len, utf8 + copy_start, copy_len);
			pool[pool_len + copy_len] = '\0';

			ebook_span_t *sp = &spans[span_count];
			sp->offset = pool_len;
			sp->length = (uint32_t)copy_len;
			sp->style = heading ? EBOOK_STYLE_BOLD : 0;

			ebook_block_t *bk = &blocks[block_count];
			bk->first_span = span_count;
			bk->span_count = 1;
			bk->type = heading ? EBOOK_BLOCK_HEADING : EBOOK_BLOCK_PARAGRAPH;
			bk->level = heading ? 1 : 0;
			bk->indent = 0;
			bk->align = heading ? EBOOK_ALIGN_CENTRE : EBOOK_ALIGN_DEFAULT;

			pool_len += (uint32_t)copy_len + 1u;
			span_count++;
			block_count++;
		}

		pos = eol + 1u;
	}

	free(utf8);
	pool[pool_len] = '\0';

	book->blocks = blocks;
	book->block_count = block_count;
	book->spans = spans;
	book->span_count = span_count;
	book->text = pool;
	book->text_len = pool_len;
	book->chapter_loaded = true;
	book->chapter_index = spine_index;
	return true;
}
