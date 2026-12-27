#ifndef ROMANIZE_H
#define ROMANIZE_H

#include <stdbool.h>
#include <stdint.h>

// Maps a Unicode code point to a lowercase ASCII Latin transliteration for
// alphabetical sorting and A-Z bucket indexing:
//   - Chinese / Japanese Kanji (U+4E00..U+9FFF): Hanyu Pinyin syllable
//   - Japanese Hiragana / Katakana (incl. halfwidth + combining dakuten): Hepburn romaji
//   - Korean Hangul (syllables U+AC00..U+D7A3 & leading Jamo): Revised Romanization
//   - Cyrillic (U+0400..U+04FF): Latin transliteration
//   - Greek (U+0370..U+03FF): Latin transliteration
//   - Full-width ASCII letters (U+FF21..U+FF3A, U+FF41..U+FF5A): ASCII lowercase
//
// `next_code` is peeked only for combining voiced/semi-voiced kana marks
// (U+3099 / U+309A); when consumed, `*consumed_next` is set true.
// Returns NULL if the code point has no Latin transliteration.
const char *romanize_codepoint(uint32_t code, uint32_t next_code, bool *consumed_next, char buf[8]);

// True for CJK / full-width punctuation and brackets (e.g. 「」『』《》【】、。)
// so they sort into '#' (SORT_GROUP_SYMBOL) instead of '…' (SORT_GROUP_OTHER).
bool romanize_is_cjk_punct(uint32_t code);

// Maps full-width ASCII digits (U+FF10..U+FF19) to '0'..'9', or 0 otherwise.
uint32_t romanize_fullwidth_digit(uint32_t code);

// Maps full-width ASCII punctuation/space to ASCII, or returns `code` unchanged.
uint32_t romanize_normalize_punct(uint32_t code);

#endif /* ROMANIZE_H */
