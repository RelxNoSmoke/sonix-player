#include "romanize.h"

#include "pinyin_sort_data.h"

#include <stddef.h>

static const char *pinyin_of(uint32_t cp) {
	if (cp < PINYIN_BMP_FIRST || cp > PINYIN_BMP_LAST) {
		return NULL;
	}
	uint16_t id = PINYIN_BMP_TO_SYL[cp - PINYIN_BMP_FIRST];
	if (id == 0 || id > PINYIN_SYL_COUNT) {
		return NULL;
	}
	return PINYIN_SORT_SYLS + PINYIN_SORT_SYL_OFF[id];
}

// Hiragana U+3041..U+3096 (90 entries, offset = cp - 0x3041)
static const char *const HIRA_ROMAJI[0x3096 - 0x3041 + 1] = {
	"a",  "a",  "i",  "i",  "u",  "u",  "e",  "e",  "o",  "o",  // 3041-304A ぁあぃいぅうぇえぉお
	"ka", "ga", "ki", "gi", "ku", "gu", "ke", "ge", "ko", "go", // 304B-3054 かがきぎくぐけげこご
	"sa", "za", "shi","ji", "su", "zu", "se", "ze", "so", "zo", // 3055-305E さざしじすずせぜそぞ
	"ta", "da", "chi","ji", "tsu","tsu","zu", "te", "de", "to", "do", // 305F-3069 ただちぢっつづてでとど
	"na", "ni", "nu", "ne", "no",                               // 306A-306E なにぬねの
	"ha", "ba", "pa", "hi", "bi", "pi", "fu", "bu", "pu",       // 306F-3077 はばぱひびぴふぶぷ
	"he", "be", "pe", "ho", "bo", "po",                         // 3078-307D へべぺほぼぽ
	"ma", "mi", "mu", "me", "mo",                               // 307E-3082 まみむめも
	"ya", "ya", "yu", "yu", "yo", "yo",                         // 3083-3088 ゃやゅゆょよ
	"ra", "ri", "ru", "re", "ro",                               // 3089-308D らりるれろ
	"wa", "wa", "wi", "we", "wo", "n",                          // 308E-3093 ゎわゐゑをん
	"vu", "ka", "ke",                                           // 3094-3096 ゔゕゖ
};

// Apply combining dakuten (U+3099) or handakuten (U+309A) to a hiragana code point.
static uint32_t apply_combining_kana_mark(uint32_t h, uint32_t mark) {
	if (mark == 0x3099) {
		if ((h >= 0x304B && h <= 0x3061 && (h & 1) == 1) ||
			(h >= 0x3064 && h <= 0x3068 && (h & 1) == 0) ||
			(h >= 0x306F && h <= 0x307B && ((h - 0x306F) % 3) == 0)) {
			return h + 1;
		}
		if (h == 0x3046) {
			return 0x3094; // う + ゙ -> ゔ
		}
	} else if (mark == 0x309A) {
		if (h >= 0x306F && h <= 0x307B && ((h - 0x306F) % 3) == 0) {
			return h + 2;
		}
	}
	return 0;
}

// Halfwidth katakana U+FF66..U+FF9D -> hiragana code point
static uint32_t halfwidth_kana_to_hira(uint32_t cp) {
	static const uint16_t MAP[0xFF9D - 0xFF66 + 1] = {
		0x3092, 0x3041, 0x3043, 0x3045, 0x3047, 0x3049, 0x3083, 0x3085, // ｦｧｨｩｪｫｬｭ
		0x3087, 0x3063, 0,      0x3042, 0x3044, 0x3046, 0x3048, 0x304A, // ｮｯｰｱｲｳｴｵ
		0x304B, 0x304D, 0x304F, 0x3051, 0x3053, 0x3055, 0x3057, 0x3059, // ｶｷｸｹｺｻｼｽ
		0x305B, 0x305D, 0x305F, 0x3061, 0x3064, 0x3066, 0x3068, 0x306A, // ｾｿﾀﾁﾂﾃﾄﾅ
		0x306B, 0x306C, 0x306D, 0x306E, 0x306F, 0x3072, 0x3075, 0x3078, // ﾆﾇﾈﾉﾊﾋﾌﾍ
		0x307B, 0x307E, 0x307F, 0x3080, 0x3081, 0x3082, 0x3084, 0x3086, // ﾎﾏﾐﾑﾒﾓﾔﾕ
		0x3088, 0x3089, 0x308A, 0x308B, 0x308C, 0x308D, 0x308F, 0x3093, // ﾖﾗﾘﾙﾚﾛﾜﾝ
	};
	if (cp < 0xFF66 || cp > 0xFF9D) {
		return 0;
	}
	return MAP[cp - 0xFF66];
}

// Hangul syllable -> initial romanized string (Revised Romanization)
static const char *hangul_romaji(uint32_t cp, char buf[8]) {
	static const char *const CHO[19] = {
		"g", "kk", "n", "d", "tt", "r", "m", "b", "pp", "s",
		"ss", "", "j", "jj", "ch", "k", "t", "p", "h",
	};
	static const char *const JUNG[21] = {
		"a", "ae", "ya", "yae", "eo", "e", "yeo", "ye", "o", "wa",
		"wae", "oe", "yo", "u", "wo", "we", "wi", "yu", "eu", "ui", "i",
	};
	if (cp >= 0xAC00 && cp <= 0xD7A3) {
		uint32_t s = cp - 0xAC00;
		uint32_t l = s / 588;
		uint32_t v = (s % 588) / 28;
		const char *c = CHO[l];
		const char *w = JUNG[v];
		int i = 0;
		while (*c && i < 6) {
			buf[i++] = *c++;
		}
		while (*w && i < 7) {
			buf[i++] = *w++;
		}
		buf[i] = '\0';
		return buf;
	}
	if (cp >= 0x1100 && cp <= 0x1112) {
		const char *c = CHO[cp - 0x1100];
		return c[0] ? c : "o";
	}
	return NULL;
}

// Cyrillic U+0410..U+044F (case-folded to lowercase index 0..31)
static const char *cyrillic_romaji(uint32_t cp) {
	if (cp == 0x0401 || cp == 0x0451) return "e"; // Ё/ё
	if (cp == 0x0404 || cp == 0x0454) return "ye"; // Є/є
	if (cp == 0x0406 || cp == 0x0456) return "i"; // І/і
	if (cp == 0x0407 || cp == 0x0457) return "yi"; // Ї/ї
	if (cp == 0x0490 || cp == 0x0491) return "g"; // Ґ/ґ
	if (cp >= 0x0410 && cp <= 0x042F) {
		cp += 32;
	}
	if (cp >= 0x0430 && cp <= 0x044F) {
		static const char *const MAP[32] = {
			"a", "b", "v", "g", "d", "e", "zh", "z",   // а-з
			"i", "i", "k", "l", "m", "n", "o", "p",    // и-п
			"r", "s", "t", "u", "f", "h", "ts", "ch",  // р-ч
			"sh", "sh", "", "y", "", "e", "yu", "ya",  // ш-я
		};
		const char *r = MAP[cp - 0x0430];
		return r[0] ? r : NULL;
	}
	return NULL;
}

// Greek U+0391..U+03C9
static const char *greek_romaji(uint32_t cp) {
	// Basic Greek tonos vowels
	switch (cp) {
	case 0x0386: case 0x03AC: return "a";
	case 0x0388: case 0x03AD: return "e";
	case 0x0389: case 0x03AE: return "e";
	case 0x038A: case 0x03AF: case 0x0390: case 0x03AA: case 0x03CA: return "i";
	case 0x038C: case 0x03CC: return "o";
	case 0x038E: case 0x03CD: case 0x03B0: case 0x03AB: case 0x03CB: return "u";
	case 0x038F: case 0x03CE: return "o";
	default: break;
	}
	if (cp == 0x03C2) return "s"; // final sigma ς
	if (cp >= 0x0391 && cp <= 0x03A9) {
		cp += 32;
	}
	if (cp >= 0x03B1 && cp <= 0x03C9) {
		static const char *const MAP[25] = {
			"a", "b", "g", "d", "e", "z", "e", "th", // α-θ
			"i", "k", "l", "m", "n", "x", "o", "p",  // ι-π
			"r", "s", "s", "t", "u", "f", "ch", "ps", "o", // ρ-ω
		};
		return MAP[cp - 0x03B1];
	}
	return NULL;
}

const char *romanize_codepoint(uint32_t code, uint32_t next_code, bool *consumed_next, char buf[8]) {
	if (consumed_next) {
		*consumed_next = false;
	}

	// Full-width ASCII letters
	if (code >= 0xFF21 && code <= 0xFF3A) {
		buf[0] = (char)('a' + (code - 0xFF21));
		buf[1] = '\0';
		return buf;
	}
	if (code >= 0xFF41 && code <= 0xFF5A) {
		buf[0] = (char)('a' + (code - 0xFF41));
		buf[1] = '\0';
		return buf;
	}

	// CJK Unified Ideographs (Chinese Hanzi & Japanese Kanji) -> Hanyu Pinyin
	if (code >= PINYIN_BMP_FIRST && code <= PINYIN_BMP_LAST) {
		return pinyin_of(code);
	}

	// Japanese Hiragana / Katakana
	uint32_t hira = 0;
	if (code >= 0x3041 && code <= 0x3096) {
		hira = code;
	} else if (code >= 0x30A1 && code <= 0x30F6) {
		hira = code - 0x60;
	} else if (code >= 0xFF66 && code <= 0xFF9D) {
		hira = halfwidth_kana_to_hira(code);
	} else if (code == 0x30F7) {
		return "va";
	} else if (code == 0x30F8) {
		return "vi";
	} else if (code == 0x30F9) {
		return "ve";
	} else if (code == 0x30FA) {
		return "vo";
	}
	if (hira >= 0x3041 && hira <= 0x3096) {
		if (next_code == 0x3099 || next_code == 0x309A) {
			uint32_t voiced = apply_combining_kana_mark(hira, next_code);
			if (voiced) {
				hira = voiced;
				if (consumed_next) {
					*consumed_next = true;
				}
			}
		} else if (next_code == 0xFF9E || next_code == 0xFF9F) {
			uint32_t voiced = apply_combining_kana_mark(hira, next_code == 0xFF9E ? 0x3099 : 0x309A);
			if (voiced) {
				hira = voiced;
				if (consumed_next) {
					*consumed_next = true;
				}
			}
		}
		return HIRA_ROMAJI[hira - 0x3041];
	}

	// Korean Hangul
	if ((code >= 0xAC00 && code <= 0xD7A3) || (code >= 0x1100 && code <= 0x1112)) {
		return hangul_romaji(code, buf);
	}

	// Cyrillic
	if (code >= 0x0400 && code <= 0x04FF) {
		return cyrillic_romaji(code);
	}

	// Greek
	if (code >= 0x0370 && code <= 0x03FF) {
		return greek_romaji(code);
	}

	return NULL;
}

bool romanize_is_cjk_punct(uint32_t code) {
	if (code >= 0x3000 && code <= 0x303F) {
		return true; // CJK Symbols and Punctuation (「」『』《》【】、。)
	}
	if (code == 0x30FB || code == 0x30FC) {
		return true; // ・ ー
	}
	if (code >= 0xFF01 && code <= 0xFF0F) return true;
	if (code >= 0xFF1A && code <= 0xFF20) return true;
	if (code >= 0xFF3B && code <= 0xFF40) return true;
	if (code >= 0xFF5B && code <= 0xFF65) return true;
	if (code == 0xFE30 || (code >= 0xFE50 && code <= 0xFE6F)) return true;
	return false;
}

uint32_t romanize_fullwidth_digit(uint32_t code) {
	if (code >= 0xFF10 && code <= 0xFF19) {
		return '0' + (code - 0xFF10);
	}
	return 0;
}

uint32_t romanize_normalize_punct(uint32_t code) {
	if (code >= 0xFF01 && code <= 0xFF5E) {
		return code - 0xFEE0;
	}
	if (code == 0x3000) {
		return ' ';
	}
	return code;
}
