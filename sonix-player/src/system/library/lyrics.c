#include "lyrics.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "src/system/input/romanize.h"
#include "src/system/library/metadata.h"

#define LYRICS_FILE_MAX (256 * 1024)
#define LYRICS_LINES_MAX 4000

// ---------------------------------------------------------------------------
// The text, as UTF-8
// ---------------------------------------------------------------------------

static bool valid_utf8(const unsigned char *p, size_t len) {
	size_t i = 0;
	while (i < len) {
		unsigned char c = p[i];
		size_t follow;
		if (c < 0x80) {
			follow = 0;
		} else if ((c & 0xE0) == 0xC0) {
			follow = 1;
		} else if ((c & 0xF0) == 0xE0) {
			follow = 2;
		} else if ((c & 0xF8) == 0xF0) {
			follow = 3;
		} else {
			return false;
		}
		if (i + follow >= len && follow) {
			return false;
		}
		for (size_t k = 1; k <= follow; k++) {
			if ((p[i + k] & 0xC0) != 0x80) {
				return false;
			}
		}
		i += follow + 1;
	}
	return true;
}

static size_t put_utf8(char *out, uint32_t cp) {
	if (cp < 0x80) {
		out[0] = (char)cp;
		return 1;
	}
	if (cp < 0x800) {
		out[0] = (char)(0xC0 | (cp >> 6));
		out[1] = (char)(0x80 | (cp & 0x3F));
		return 2;
	}
	if (cp < 0x10000) {
		out[0] = (char)(0xE0 | (cp >> 12));
		out[1] = (char)(0x80 | ((cp >> 6) & 0x3F));
		out[2] = (char)(0x80 | (cp & 0x3F));
		return 3;
	}
	out[0] = (char)(0xF0 | (cp >> 18));
	out[1] = (char)(0x80 | ((cp >> 12) & 0x3F));
	out[2] = (char)(0x80 | ((cp >> 6) & 0x3F));
	out[3] = (char)(0x80 | (cp & 0x3F));
	return 4;
}

// A malloc'd, NUL-terminated UTF-8 copy of what a file holds.
static char *to_utf8(const unsigned char *data, size_t len) {
	if (len >= 3 && data[0] == 0xEF && data[1] == 0xBB && data[2] == 0xBF) {
		data += 3;
		len -= 3;
	}

	if (len >= 2 && ((data[0] == 0xFF && data[1] == 0xFE) || (data[0] == 0xFE && data[1] == 0xFF))) {
		bool big = data[0] == 0xFE;
		char *out = malloc(len * 2 + 1);
		if (!out) {
			return NULL;
		}
		size_t o = 0;
		for (size_t i = 2; i + 1 < len; i += 2) {
			uint32_t u = big ? ((uint32_t)data[i] << 8 | data[i + 1]) : ((uint32_t)data[i + 1] << 8 | data[i]);
			if (u >= 0xD800 && u < 0xDC00 && i + 3 < len) {
				uint32_t lo = big ? ((uint32_t)data[i + 2] << 8 | data[i + 3]) : ((uint32_t)data[i + 3] << 8 | data[i + 2]);
				if (lo >= 0xDC00 && lo < 0xE000) {
					u = 0x10000 + ((u - 0xD800) << 10) + (lo - 0xDC00);
					i += 2;
				}
			}
			if (u == 0) {
				break;
			}
			o += put_utf8(out + o, u);
		}
		out[o] = '\0';
		return out;
	}

	if (valid_utf8(data, len)) {
		char *out = malloc(len + 1);
		if (out) {
			memcpy(out, data, len);
			out[len] = '\0';
		}
		return out;
	}

	// Neither: Latin-1, which is what a desktop that is not asked writes.
	char *out = malloc(len * 2 + 1);
	if (!out) {
		return NULL;
	}
	size_t o = 0;
	for (size_t i = 0; i < len; i++) {
		o += put_utf8(out + o, data[i]);
	}
	out[o] = '\0';
	return out;
}

static char *read_text_file(const char *path) {
	FILE *f = fopen(path, "rb");
	if (!f) {
		return NULL;
	}
	unsigned char *buf = malloc(LYRICS_FILE_MAX);
	size_t len = buf ? fread(buf, 1, LYRICS_FILE_MAX, f) : 0;
	fclose(f);
	char *text = len > 0 ? to_utf8(buf, len) : NULL;
	free(buf);
	return text;
}

// ---------------------------------------------------------------------------
// Where the text comes from
// ---------------------------------------------------------------------------

// "<dir>/<name>.<ext>", with a name that cannot hold a slash.
static char *read_beside(const char *path, const char *name, size_t name_len, const char *ext) {
	if (name_len == 0 || memchr(name, '/', name_len)) {
		return NULL;
	}
	const char *slash = strrchr(path, '/');
	size_t dir_len = slash ? (size_t)(slash - path) : 0;
	char candidate[1024];
	int n = snprintf(candidate, sizeof(candidate), "%.*s%s%.*s.%s", (int)dir_len, path, slash ? "/" : "", (int)name_len,
					 name, ext);
	if (n <= 0 || (size_t)n >= sizeof(candidate)) {
		return NULL;
	}
	return read_text_file(candidate);
}

static char *read_by_names(const char *path, const char *title, const char *ext) {
	const char *slash = strrchr(path, '/');
	const char *base = slash ? slash + 1 : path;
	const char *dot = strrchr(base, '.');
	size_t base_len = dot && dot != base ? (size_t)(dot - base) : strlen(base);

	char *text = read_beside(path, base, base_len, ext);
	if (!text && title && title[0]) {
		text = read_beside(path, title, strlen(title), ext);
	}
	return text;
}

// ---------------------------------------------------------------------------
// LRC
// ---------------------------------------------------------------------------

// "mm:ss", "mm:ss.xx", "mm:ss.xxx" or "mm:ss:xx", in milliseconds.
static bool parse_time(const char *t, size_t n, int32_t *ms) {
	size_t i = 0;
	long minutes = 0;
	if (i >= n || !isdigit((unsigned char)t[i])) {
		return false;
	}
	while (i < n && isdigit((unsigned char)t[i])) {
		minutes = minutes * 10 + (t[i++] - '0');
	}
	if (i >= n || t[i++] != ':' || i >= n || !isdigit((unsigned char)t[i])) {
		return false;
	}
	long seconds = 0;
	while (i < n && isdigit((unsigned char)t[i])) {
		seconds = seconds * 10 + (t[i++] - '0');
	}
	long fraction = 0;
	if (i < n && (t[i] == '.' || t[i] == ':')) {
		i++;
		long scale = 100;
		while (i < n && isdigit((unsigned char)t[i])) {
			fraction += (t[i++] - '0') * scale;
			scale /= 10;
		}
	}
	if (i != n) {
		return false;
	}
	*ms = (int32_t)(minutes * 60000 + seconds * 1000 + fraction);
	return true;
}

static bool line_has_time(const char *line) {
	while (*line == ' ' || *line == '\t') {
		line++;
	}
	if (*line != '[') {
		return false;
	}
	const char *end = strchr(line, ']');
	int32_t ms;
	return end && parse_time(line + 1, (size_t)(end - line - 1), &ms);
}

// Word stamps from enhanced LRC ("<00:12.34>") taken out of the text, in place.
static void strip_word_stamps(char *text) {
	char *w = text;
	for (char *r = text; *r;) {
		if (*r == '<') {
			char *end = strchr(r, '>');
			int32_t ms;
			if (end && parse_time(r + 1, (size_t)(end - r - 1), &ms)) {
				r = end + 1;
				continue;
			}
		}
		*w++ = *r++;
	}
	*w = '\0';
}

static char *trim(char *s) {
	while (*s == ' ' || *s == '\t') {
		s++;
	}
	size_t n = strlen(s);
	while (n > 0 && (s[n - 1] == ' ' || s[n - 1] == '\t' || s[n - 1] == '\r')) {
		s[--n] = '\0';
	}
	return s;
}

typedef struct {
	lyrics_line_t line;
	int order;
} sortable_t;

static int by_time(const void *a, const void *b) {
	const sortable_t *x = a, *y = b;
	if (x->line.ms != y->line.ms) {
		return x->line.ms < y->line.ms ? -1 : 1;
	}
	return x->order - y->order;
}

static bool add_line(sortable_t **lines, int *count, int *cap, int32_t ms, const char *text) {
	if (*count >= LYRICS_LINES_MAX) {
		return false;
	}
	if (*count == *cap) {
		int grown = *cap ? *cap * 2 : 64;
		sortable_t *bigger = realloc(*lines, (size_t)grown * sizeof(*bigger));
		if (!bigger) {
			return false;
		}
		*lines = bigger;
		*cap = grown;
	}
	(*lines)[*count].line.ms = ms;
	(*lines)[*count].line.text = text;
	(*lines)[*count].line.roma = NULL;
	(*lines)[*count].order = *count;
	(*count)++;
	return true;
}

// Splits `text` (kept as the arena) into lines.
static bool parse(char *text, lyrics_t *out) {
	bool synced = false;
	for (char *p = text; *p;) {
		char *nl = strchr(p, '\n');
		if (nl) {
			*nl = '\0';
		}
		if (!synced && line_has_time(p)) {
			synced = true;
		}
		if (nl) {
			*nl = '\n';
			p = nl + 1;
		} else {
			break;
		}
	}

	sortable_t *lines = NULL;
	int count = 0;
	int cap = 0;
	int32_t offset = 0;
	bool blank_pending = false;

	char *p = text;
	while (p && *p) {
		char *nl = strchr(p, '\n');
		if (nl) {
			*nl = '\0';
		}
		char *next = nl ? nl + 1 : NULL;
		char *line = trim(p);

		// The leading tags: times, the offset, and the header tags ([ar:] and
		// the like) that name the song rather than being part of it.
		int32_t times[16];
		int time_count = 0;
		bool header = false;
		while (*line == '[') {
			char *end = strchr(line, ']');
			if (!end) {
				break;
			}
			int32_t ms;
			if (parse_time(line + 1, (size_t)(end - line - 1), &ms)) {
				if (time_count < 16) {
					times[time_count++] = ms;
				}
			} else if (strncmp(line + 1, "offset:", 7) == 0) {
				offset = (int32_t)strtol(line + 8, NULL, 10);
				header = true;
			} else if (isalpha((unsigned char)line[1]) && memchr(line + 1, ':', (size_t)(end - line - 1))) {
				header = true;
			} else {
				break;
			}
			line = end + 1;
		}
		line = trim(line);
		strip_word_stamps(line);

		if (synced) {
			for (int i = 0; i < time_count; i++) {
				add_line(&lines, &count, &cap, times[i], line);
			}
		} else if (!header || line[0]) {
			// Untimed: kept as written, one empty line between verses at most,
			// none at the ends.
			if (!line[0]) {
				blank_pending = count > 0;
			} else {
				if (blank_pending) {
					add_line(&lines, &count, &cap, -1, "");
					blank_pending = false;
				}
				add_line(&lines, &count, &cap, -1, line);
			}
		}
		p = next;
	}

	if (count == 0) {
		free(lines);
		return false;
	}

	if (synced) {
		qsort(lines, (size_t)count, sizeof(*lines), by_time);
		for (int i = 0; i < count; i++) {
			lines[i].line.ms -= offset; // a positive offset shows the words sooner
			if (lines[i].line.ms < 0) {
				lines[i].line.ms = 0;
			}
		}
	}

	out->lines = malloc((size_t)count * sizeof(*out->lines));
	if (!out->lines) {
		free(lines);
		return false;
	}
	for (int i = 0; i < count; i++) {
		out->lines[i] = lines[i].line;
	}
	free(lines);
	out->count = count;
	out->synced = synced;
	out->offset = offset;
	return true;
}

// ---------------------------------------------------------------------------
// Japanese detection, bilingual splitting, and Romaji fallback
// ---------------------------------------------------------------------------

static uint32_t lyr_utf8_next(const char *s, int *pos) {
	const unsigned char *p = (const unsigned char *)s + *pos;
	if (!p[0]) {
		return 0;
	}
	if (p[0] < 0x80) {
		(*pos)++;
		return p[0];
	}
	int extra = 0;
	uint32_t cp = 0;
	if ((p[0] & 0xE0) == 0xC0) {
		extra = 1;
		cp = p[0] & 0x1F;
	} else if ((p[0] & 0xF0) == 0xE0) {
		extra = 2;
		cp = p[0] & 0x0F;
	} else if ((p[0] & 0xF8) == 0xF0) {
		extra = 3;
		cp = p[0] & 0x07;
	} else {
		(*pos)++;
		return p[0];
	}
	for (int i = 1; i <= extra; i++) {
		if ((p[i] & 0xC0) != 0x80) {
			(*pos)++;
			return p[0];
		}
		cp = (cp << 6) | (p[i] & 0x3F);
	}
	*pos += extra + 1;
	return cp;
}

static bool lyr_is_kana(uint32_t cp) {
	return (cp >= 0x3040 && cp <= 0x309F) || (cp >= 0x30A0 && cp <= 0x30FF) ||
		   (cp >= 0x31F0 && cp <= 0x31FF) || (cp >= 0xFF66 && cp <= 0xFF9D);
}

static bool lyr_is_hanzi(uint32_t cp) {
	return (cp >= 0x3400 && cp <= 0x4DBF) || (cp >= 0x4E00 && cp <= 0x9FFF) || (cp >= 0xF900 && cp <= 0xFAFF);
}

static bool lyr_range_has(const char *s, size_t start, size_t end, bool (*pred)(uint32_t)) {
	int pos = (int)start;
	while ((size_t)pos < end && s[pos]) {
		uint32_t cp = lyr_utf8_next(s, &pos);
		if (pred(cp)) {
			return true;
		}
	}
	return false;
}

static bool lyr_range_has_ascii_alpha(const char *s, size_t start, size_t end) {
	for (size_t i = start; i < end; i++) {
		if ((s[i] >= 'A' && s[i] <= 'Z') || (s[i] >= 'a' && s[i] <= 'z')) {
			return true;
		}
	}
	return false;
}

static bool lyr_is_space_at(const char *s, size_t pos, size_t *step) {
	unsigned char c = (unsigned char)s[pos];
	if (c == ' ' || c == '\t') {
		*step = 1;
		return true;
	}
	if (c == 0xE3 && (unsigned char)s[pos + 1] == 0x80 && (unsigned char)s[pos + 2] == 0x80) {
		*step = 3; // full-width ideographic space U+3000
		return true;
	}
	return false;
}

static void lyr_copy_trimmed(const char *s, size_t start, size_t end, char *out, size_t cap) {
	if (!out || cap == 0) {
		return;
	}
	while (start < end) {
		size_t step = 0;
		if (!lyr_is_space_at(s, start, &step)) {
			break;
		}
		start += step;
	}
	while (end > start) {
		if (s[end - 1] == ' ' || s[end - 1] == '\t' || s[end - 1] == '\r') {
			end--;
		} else if (end >= 3 && (unsigned char)s[end - 3] == 0xE3 && (unsigned char)s[end - 2] == 0x80 &&
				   (unsigned char)s[end - 1] == 0x80) {
			end -= 3;
		} else {
			break;
		}
	}
	size_t n = end - start;
	if (n >= cap) {
		n = cap - 1;
	}
	if (n > 0) {
		memcpy(out, s + start, n);
	}
	out[n] = '\0';
}

void lyrics_split_bilingual(const char *line, char *src_out, size_t src_cap, char *zh_out, size_t zh_cap) {
	if (src_out && src_cap) {
		src_out[0] = '\0';
	}
	if (zh_out && zh_cap) {
		zh_out[0] = '\0';
	}
	if (!line || !line[0]) {
		return;
	}
	size_t len = strlen(line);
	// Pass 1: JP (contains kana) | ZH (contains hanzi, zero kana)
	for (size_t i = 0; i < len;) {
		size_t step = 0;
		if (!lyr_is_space_at(line, i, &step)) {
			i++;
			continue;
		}
		size_t sp_start = i;
		size_t sp_end = i;
		while (sp_end < len && lyr_is_space_at(line, sp_end, &step)) {
			sp_end += step;
		}
		if (sp_start > 0 && sp_end < len &&
			lyr_range_has(line, 0, sp_start, lyr_is_kana) &&
			!lyr_range_has(line, sp_end, len, lyr_is_kana) &&
			lyr_range_has(line, sp_end, len, lyr_is_hanzi)) {
			lyr_copy_trimmed(line, 0, sp_start, src_out, src_cap);
			lyr_copy_trimmed(line, sp_end, len, zh_out, zh_cap);
			return;
		}
		i = sp_end;
	}
	// Pass 2: English (no hanzi) | ZH (contains hanzi, zero kana)
	for (size_t i = 0; i < len;) {
		size_t step = 0;
		if (!lyr_is_space_at(line, i, &step)) {
			i++;
			continue;
		}
		size_t sp_start = i;
		size_t sp_end = i;
		while (sp_end < len && lyr_is_space_at(line, sp_end, &step)) {
			sp_end += step;
		}
		if (sp_start > 0 && sp_end < len &&
			lyr_range_has_ascii_alpha(line, 0, sp_start) &&
			!lyr_range_has(line, 0, sp_start, lyr_is_hanzi) &&
			!lyr_range_has(line, sp_end, len, lyr_is_kana) &&
			lyr_range_has(line, sp_end, len, lyr_is_hanzi)) {
			lyr_copy_trimmed(line, 0, sp_start, src_out, src_cap);
			lyr_copy_trimmed(line, sp_end, len, zh_out, zh_cap);
			return;
		}
		i = sp_end;
	}
	lyr_copy_trimmed(line, 0, len, src_out, src_cap);
}

static uint32_t to_hiragana_simple(uint32_t cp) {
	if (cp >= 0x30A1 && cp <= 0x30F6) {
		return cp - 0x60;
	}
	return cp;
}

static const char *digraph_romaji(uint32_t h1, uint32_t h2) {
	const char *y = NULL;
	switch (h2) {
	case 0x3083: y = "ya"; break; // ゃ
	case 0x3085: y = "yu"; break; // ゅ
	case 0x3087: y = "yo"; break; // ょ
	default: return NULL;
	}
	static char buf[8];
	const char *c = NULL;
	switch (h1) {
	case 0x304D: c = "ky"; break; // き
	case 0x304E: c = "gy"; break; // ぎ
	case 0x3057: c = "sh"; break; // し
	case 0x3058: c = "j";  break; // じ
	case 0x3061: c = "ch"; break; // ち
	case 0x3062: c = "j";  break; // ぢ
	case 0x306B: c = "ny"; break; // に
	case 0x3072: c = "hy"; break; // ひ
	case 0x3073: c = "by"; break; // び
	case 0x3074: c = "py"; break; // ぴ
	case 0x307F: c = "my"; break; // み
	case 0x308A: c = "ry"; break; // り
	default: return NULL;
	}
	if (h1 == 0x3057 || h1 == 0x3058 || h1 == 0x3061 || h1 == 0x3062) {
		// sha/shu/sho, ja/ju/jo, cha/chu/cho
		snprintf(buf, sizeof(buf), "%s%c", c, y[1]);
	} else {
		snprintf(buf, sizeof(buf), "%s%s", c, y);
	}
	return buf;
}

static bool is_vowel_ch(char c) {
	return c == 'a' || c == 'i' || c == 'u' || c == 'e' || c == 'o';
}

bool lyrics_fallback_romaji(const char *jp_text, char *out, size_t cap) {
	if (!out || cap == 0) {
		return false;
	}
	out[0] = '\0';
	if (!jp_text || !jp_text[0]) {
		return false;
	}
	int pos = 0;
	size_t at = 0;
	bool saw_kana = false;
	bool sokuon = false;
	char last_vowel = 0;

	while (jp_text[pos] && at + 1 < cap) {
		int cur_start = pos;
		uint32_t cp = lyr_utf8_next(jp_text, &pos);
		if (cp == 0) {
			break;
		}
		int npos = pos;
		uint32_t next_cp = lyr_utf8_next(jp_text, &npos);
		uint32_t h1 = to_hiragana_simple(cp);
		uint32_t h2 = to_hiragana_simple(next_cp);

		if (h1 == 0x3063) { // small tsu っ/ッ
			sokuon = true;
			saw_kana = true;
			continue;
		}
		if (cp == 0x30FC) { // long vowel mark ー
			if (last_vowel && at + 1 < cap) {
				out[at++] = last_vowel;
			}
			saw_kana = true;
			sokuon = false;
			continue;
		}
		const char *dg = digraph_romaji(h1, h2);
		if (dg) {
			pos = npos;
			if (sokuon && dg[0] && !is_vowel_ch(dg[0]) && at + 1 < cap) {
				out[at++] = dg[0] == 'c' ? 't' : dg[0];
			}
			sokuon = false;
			for (const char *r = dg; *r && at + 1 < cap; r++) {
				out[at++] = *r;
				if (is_vowel_ch(*r)) {
					last_vowel = *r;
				}
			}
			saw_kana = true;
			continue;
		}
		if (lyr_is_kana(cp)) {
			bool consumed_next = false;
			char rbuf[8];
			const char *rom = romanize_codepoint(cp, next_cp, &consumed_next, rbuf);
			if (rom && rom[0]) {
				if (consumed_next) {
					pos = npos;
				}
				// Particle check omitted in fallback; keep clean Hepburn syllable.
				if (sokuon && !is_vowel_ch(rom[0]) && at + 1 < cap) {
					out[at++] = rom[0] == 'c' ? 't' : rom[0];
				}
				sokuon = false;
				for (const char *r = rom; *r && at + 1 < cap; r++) {
					out[at++] = *r;
					if (is_vowel_ch(*r)) {
						last_vowel = *r;
					}
				}
				saw_kana = true;
				continue;
			}
		}
		sokuon = false;
		size_t clen = (size_t)(pos - cur_start);
		if (at + clen >= cap) {
			break;
		}
		memcpy(out + at, jp_text + cur_start, clen);
		at += clen;
		if (cp == ' ' || cp == '\t') {
			last_vowel = 0;
		}
	}
	out[at] = '\0';
	return saw_kana;
}

int lyrics_parse_ruby(const char *roma_line, lyrics_ruby_t *out, int max_out) {
	if (!roma_line || !out || max_out <= 0 || !strchr(roma_line, '\x1f')) {
		return 0;
	}
	int count = 0;
	const char *p = roma_line;
	while (*p && count < max_out) {
		const char *tab = strchr(p, '\t');
		size_t tlen = tab ? (size_t)(tab - p) : strlen(p);
		const char *sep = memchr(p, '\x1f', tlen);
		if (sep) {
			size_t slen = (size_t)(sep - p);
			size_t rlen = tlen - slen - 1;
			if (slen > 0) {
				if (slen >= sizeof(out[count].text)) {
					slen = sizeof(out[count].text) - 1;
				}
				if (rlen >= sizeof(out[count].roma)) {
					rlen = sizeof(out[count].roma) - 1;
				}
				memcpy(out[count].text, p, slen);
				out[count].text[slen] = '\0';
				if (rlen > 0) {
					memcpy(out[count].roma, sep + 1, rlen);
				}
				out[count].roma[rlen] = '\0';
				count++;
			}
		}
		if (!tab) {
			break;
		}
		p = tab + 1;
	}
	return count;
}

void lyrics_ruby_to_plain(const char *roma_line, char *out, size_t cap) {
	if (!out || cap == 0) {
		return;
	}
	out[0] = '\0';
	if (!roma_line || !roma_line[0]) {
		return;
	}
	if (!strchr(roma_line, '\x1f')) {
		snprintf(out, cap, "%s", roma_line);
		return;
	}
	size_t at = 0;
	const char *p = roma_line;
	while (*p && at + 1 < cap) {
		const char *tab = strchr(p, '\t');
		size_t tlen = tab ? (size_t)(tab - p) : strlen(p);
		const char *sep = memchr(p, '\x1f', tlen);
		if (sep) {
			const char *rom = sep + 1;
			size_t rlen = tlen - (size_t)(sep - p) - 1;
			if (rlen > 0) {
				if (at > 0 && at + 1 < cap) {
					out[at++] = ' ';
				}
				if (at + rlen >= cap) {
					rlen = cap - at - 1;
				}
				memcpy(out + at, rom, rlen);
				at += rlen;
			}
		}
		if (!tab) {
			break;
		}
		p = tab + 1;
	}
	out[at] = '\0';
}

static int count_kana_in_lyrics(const lyrics_t *lyrics) {
	int count = 0;
	for (int i = 0; i < lyrics->count && count < 12; i++) {
		const char *s = lyrics->lines[i].text;
		if (!s) {
			continue;
		}
		int pos = 0;
		while (s[pos] && count < 12) {
			if (lyr_is_kana(lyr_utf8_next(s, &pos))) {
				count++;
			}
		}
	}
	return count;
}

static void attach_roma_sidecar(const char *path, const char *title, lyrics_t *out) {
	if (!out->synced) {
		return;
	}
	char *rtext = read_by_names(path, title, "roma.lrc");
	if (!rtext) {
		return;
	}
	lyrics_t rdoc;
	memset(&rdoc, 0, sizeof(rdoc));
	rdoc.arena = rtext;
	if (!parse(rtext, &rdoc)) {
		free(rtext);
		return;
	}

	int r = 0;
	bool attached_any = false;
	for (int i = 0; i < out->count && r < rdoc.count; i++) {
		int32_t raw_ms = out->lines[i].ms + out->offset;
		while (r < rdoc.count && rdoc.lines[r].ms < raw_ms - 60) {
			r++;
		}
		if (r < rdoc.count && abs(rdoc.lines[r].ms - raw_ms) <= 60) {
			if (rdoc.lines[r].text && rdoc.lines[r].text[0]) {
				out->lines[i].roma = rdoc.lines[r].text;
				attached_any = true;
			}
			r++;
		}
	}
	if (attached_any) {
		out->roma_arena = rdoc.arena;
		out->has_roma = true;
		out->is_japanese = true;
	} else {
		free(rdoc.arena);
	}
	free(rdoc.lines);
}

// ---------------------------------------------------------------------------

bool lyrics_load(const char *path, const char *title, lyrics_t *out) {
	memset(out, 0, sizeof(*out));
	if (!path || !path[0]) {
		return false;
	}

	char *text = read_by_names(path, title, "lrc");
	if (!text) {
		text = metadata_read_lyrics(path);
		if (text) {
			// Tags are already UTF-8; only a stray BOM is taken off.
			if ((unsigned char)text[0] == 0xEF && (unsigned char)text[1] == 0xBB && (unsigned char)text[2] == 0xBF) {
				memmove(text, text + 3, strlen(text + 3) + 1);
			}
		}
	}
	if (!text) {
		text = read_by_names(path, title, "txt");
	}
	if (!text) {
		return false;
	}

	out->arena = text;
	if (!parse(text, out)) {
		lyrics_free(out);
		return false;
	}
	out->is_japanese = count_kana_in_lyrics(out) >= 6;
	attach_roma_sidecar(path, title, out);
	return true;
}

void lyrics_free(lyrics_t *lyrics) {
	if (!lyrics) {
		return;
	}
	free(lyrics->lines);
	free(lyrics->arena);
	free(lyrics->roma_arena);
	memset(lyrics, 0, sizeof(*lyrics));
}

int lyrics_line_at(const lyrics_t *lyrics, int32_t ms) {
	if (!lyrics || !lyrics->synced || lyrics->count == 0 || ms < lyrics->lines[0].ms) {
		return -1;
	}
	int lo = 0;
	int hi = lyrics->count - 1;
	while (lo < hi) {
		int mid = (lo + hi + 1) / 2;
		if (lyrics->lines[mid].ms <= ms) {
			lo = mid;
		} else {
			hi = mid - 1;
		}
	}
	return lo;
}
