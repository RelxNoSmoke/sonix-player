#ifndef PINYINDICT_H
#define PINYINDICT_H

#include <stdint.h>

#define PYDICT_CAND_MAX 32
#define PYDICT_MAX_RESULTS 48

typedef struct {
	char text[PYDICT_CAND_MAX];
	uint8_t consumed; // bytes of the input pinyin buffer consumed by this candidate
} pydict_cand_t;

// Looks up Chinese word & single-character candidates for lowercase ASCII
// `pinyin` (e.g. "qingtian", "zhoujielun", "zho"). Fills up to `max_out` entries
// in priority order:
//   1. Exact full-length phrase matches
//   2. Exact single-syllable character matches (when entire input is one syllable)
//   3. Longest prefix phrase matches (so multi-syllable unindexed phrases compose smoothly)
//   4. Longest prefix single-syllable character matches
//   5. Prefix-completion matches when nothing matched exactly yet (e.g. "zho" -> 中/周/...)
// Returns number of candidates written.
int pydict_lookup(const char *pinyin, pydict_cand_t *out, int max_out);

#endif /* PINYINDICT_H */
