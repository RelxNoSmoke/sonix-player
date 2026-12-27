#include "pinyindict.h"

#include "pinyindict_data.h"

#include <stdbool.h>
#include <stddef.h>
#include <string.h>

static int find_word_exact(const char *key) {
	int lo = 0, hi = PYDICT_WORD_COUNT - 1;
	while (lo <= hi) {
		int mid = lo + (hi - lo) / 2;
		int cmp = strcmp(PYDICT_WORD_KEYS + PYDICT_WORDS[mid].key, key);
		if (cmp == 0) {
			return mid;
		}
		if (cmp < 0) {
			lo = mid + 1;
		} else {
			hi = mid - 1;
		}
	}
	return -1;
}

static int find_word_prefix_first(const char *prefix, size_t plen) {
	int lo = 0, hi = PYDICT_WORD_COUNT;
	while (lo < hi) {
		int mid = lo + (hi - lo) / 2;
		int cmp = strncmp(PYDICT_WORD_KEYS + PYDICT_WORDS[mid].key, prefix, plen);
		if (cmp < 0) {
			lo = mid + 1;
		} else {
			hi = mid;
		}
	}
	if (lo < PYDICT_WORD_COUNT && strncmp(PYDICT_WORD_KEYS + PYDICT_WORDS[lo].key, prefix, plen) == 0) {
		return lo;
	}
	return -1;
}

static int find_syl_exact(const char *key) {
	int lo = 0, hi = PYDICT_SYL_COUNT - 1;
	while (lo <= hi) {
		int mid = lo + (hi - lo) / 2;
		int cmp = strcmp(PYDICT_SYL_KEYS + PYDICT_SYLS[mid].key, key);
		if (cmp == 0) {
			return mid;
		}
		if (cmp < 0) {
			lo = mid + 1;
		} else {
			hi = mid - 1;
		}
	}
	return -1;
}

static int find_syl_prefix_first(const char *prefix, size_t plen) {
	int lo = 0, hi = PYDICT_SYL_COUNT;
	while (lo < hi) {
		int mid = lo + (hi - lo) / 2;
		int cmp = strncmp(PYDICT_SYL_KEYS + PYDICT_SYLS[mid].key, prefix, plen);
		if (cmp < 0) {
			lo = mid + 1;
		} else {
			hi = mid;
		}
	}
	if (lo < PYDICT_SYL_COUNT && strncmp(PYDICT_SYL_KEYS + PYDICT_SYLS[lo].key, prefix, plen) == 0) {
		return lo;
	}
	return -1;
}

static bool has_dup(const pydict_cand_t *out, int count, const char *text) {
	for (int i = 0; i < count; i++) {
		if (strcmp(out[i].text, text) == 0) {
			return true;
		}
	}
	return false;
}

static int add_word_list(const char *vals, uint8_t consumed, pydict_cand_t *out, int count, int max_out) {
	const char *p = vals;
	while (*p && count < max_out) {
		const char *end = strchr(p, '/');
		size_t len = end ? (size_t)(end - p) : strlen(p);
		if (len > 0 && len < PYDICT_CAND_MAX) {
			char tmp[PYDICT_CAND_MAX];
			memcpy(tmp, p, len);
			tmp[len] = '\0';
			if (!has_dup(out, count, tmp)) {
				memcpy(out[count].text, tmp, len + 1);
				out[count].consumed = consumed;
				count++;
			}
		}
		if (!end) {
			break;
		}
		p = end + 1;
	}
	return count;
}

static int utf8_char_len(const char *s) {
	unsigned char c = (unsigned char)*s;
	if (c < 0x80) return 1;
	if ((c & 0xE0) == 0xC0) return 2;
	if ((c & 0xF0) == 0xE0) return 3;
	return 4;
}

static int add_syl_chars(const char *chars, uint8_t consumed, pydict_cand_t *out, int count, int max_out, int limit) {
	const char *p = chars;
	int added = 0;
	while (*p && count < max_out && added < limit) {
		int len = utf8_char_len(p);
		for (int i = 1; i < len; i++) {
			if (!p[i]) {
				return count;
			}
		}
		if (len > 0 && len < PYDICT_CAND_MAX) {
			char tmp[PYDICT_CAND_MAX];
			memcpy(tmp, p, (size_t)len);
			tmp[len] = '\0';
			if (!has_dup(out, count, tmp)) {
				memcpy(out[count].text, tmp, (size_t)len + 1);
				out[count].consumed = consumed;
				count++;
				added++;
			}
		}
		p += len;
	}
	return count;
}

int pydict_lookup(const char *pinyin, pydict_cand_t *out, int max_out) {
	if (!pinyin || !pinyin[0] || !out || max_out <= 0) {
		return 0;
	}
	size_t full_len = strlen(pinyin);
	if (full_len > 24) {
		full_len = 24;
	}

	char buf[25];
	memcpy(buf, pinyin, full_len);
	buf[full_len] = '\0';

	int count = 0;

	// 1. Exact full-string word match
	int wi = find_word_exact(buf);
	if (wi >= 0) {
		count = add_word_list(PYDICT_WORD_VALS + PYDICT_WORDS[wi].val, (uint8_t)full_len, out, count, max_out);
	}

	// 2. Exact full-string single-syllable character match
	int si = find_syl_exact(buf);
	if (si >= 0) {
		count = add_syl_chars(PYDICT_SYL_VALS + PYDICT_SYLS[si].val, (uint8_t)full_len, out, count, max_out, 36);
	}

	// 3. Longest prefix word matches (for multi-syllable input not in dict as one word)
	for (size_t len = full_len; len >= 2 && count < max_out; len--) {
		if (len == full_len) {
			continue;
		}
		char saved = buf[len];
		buf[len] = '\0';
		int pwi = find_word_exact(buf);
		if (pwi >= 0) {
			// Only add top few words from shorter prefixes once we already have results
			count = add_word_list(PYDICT_WORD_VALS + PYDICT_WORDS[pwi].val, (uint8_t)len, out, count, max_out);
		}
		buf[len] = saved;
		if (pwi >= 0 && count >= 12) {
			break;
		}
	}

	// 4. Longest prefix single-syllable character match (e.g. "qingtian" -> "qing" chars)
	if (full_len > 1 && count < max_out) {
		size_t max_syl = full_len - 1;
		if (max_syl > 6) {
			max_syl = 6;
		}
		for (size_t len = max_syl; len >= 1 && count < max_out; len--) {
			char saved = buf[len];
			buf[len] = '\0';
			int psi = find_syl_exact(buf);
			buf[len] = saved;
			if (psi >= 0) {
				count = add_syl_chars(PYDICT_SYL_VALS + PYDICT_SYLS[psi].val, (uint8_t)len, out, count, max_out,
									  count == 0 ? 32 : 16);
				break;
			}
		}
	}

	// 5. Prefix-completion fallback while user is mid-syllable (e.g. "zho" -> 中/周/...)
	if (count < 6) {
		int pfirst = find_word_prefix_first(buf, full_len);
		if (pfirst >= 0) {
			for (int i = pfirst; i < PYDICT_WORD_COUNT && count < max_out && i < pfirst + 6; i++) {
				if (strncmp(PYDICT_WORD_KEYS + PYDICT_WORDS[i].key, buf, full_len) != 0) {
					break;
				}
				count = add_word_list(PYDICT_WORD_VALS + PYDICT_WORDS[i].val, (uint8_t)full_len, out, count,
									  max_out);
			}
		}
		int sfirst = find_syl_prefix_first(buf, full_len);
		if (sfirst >= 0) {
			for (int i = sfirst; i < PYDICT_SYL_COUNT && count < max_out && i < sfirst + 4; i++) {
				if (strncmp(PYDICT_SYL_KEYS + PYDICT_SYLS[i].key, buf, full_len) != 0) {
					break;
				}
				count = add_syl_chars(PYDICT_SYL_VALS + PYDICT_SYLS[i].val, (uint8_t)full_len, out, count,
									  max_out, 8);
			}
		}
	}

	return count;
}
