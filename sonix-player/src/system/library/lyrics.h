#ifndef LYRICS_H
#define LYRICS_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

// The words of a track, for the player's lyrics view.
//
// Looked for in this order, the first found wins:
//
//   1. "<file name>.lrc" beside the track, then "<title>.lrc";
//   2. the lyrics the file carries (metadata_read_lyrics());
//   3. "<file name>.txt", then "<title>.txt".
//
// The text may be LRC, with [mm:ss.xx] stamps and an [offset:] tag, in which
// case the lines are timed and sorted by time; otherwise every line is kept as
// it is, untimed. A file on the card may be UTF-8 (with or without a BOM),
// UTF-16 with a BOM, or Latin-1.

typedef struct {
	int32_t ms;		  // when the line is sung, -1 when the lyrics are not timed
	const char *text; // may be empty: a pause between verses
	const char *roma; // optional Romaji reading from "<name>.roma.lrc", or NULL
} lyrics_line_t;

typedef struct {
	lyrics_line_t *lines;
	int count;
	bool synced;
	bool is_japanese;
	bool has_roma;
	int32_t offset;	  // [offset:] from the main LRC, kept to align .roma.lrc
	char *arena;	  // the text every line points into
	char *roma_arena; // optional text arena for .roma.lrc lines
} lyrics_t;

// Reads the lyrics of `path`. `title` is the track's title, for the files
// named after it; NULL or empty to look only by file name. False, with `out`
// empty, when there are none. Reads the card: not on the interface thread.
bool lyrics_load(const char *path, const char *title, lyrics_t *out);

void lyrics_free(lyrics_t *lyrics);

// The line being sung at `ms` into the track: the last one whose time has
// come. -1 before the first line, and for untimed lyrics.
int lyrics_line_at(const lyrics_t *lyrics, int32_t ms);

// Splits a bilingual Japanese line like "目に映ったその一本線には 映入眼帘的那一条线"
// into its source part (`src_out`) and Chinese translation (`zh_out`).
// If no clean boundary is found, `src_out` gets the full line and `zh_out` is "".
void lyrics_split_bilingual(const char *line, char *src_out, size_t src_cap, char *zh_out, size_t zh_cap);

// Lightweight built-in fallback: converts Japanese hiragana/katakana (including
// digraphs, small tsu gemination, long-vowel mark, and combining dakuten) to
// Hepburn romaji. Returns true if at least one kana was converted.
bool lyrics_fallback_romaji(const char *jp_text, char *out, size_t cap);

// Ruby-aligned token pair parsed from ".roma.lrc" lines encoded as
// "surface\x1fromaji\tsurface\x1fromaji...".
#define LYRICS_RUBY_MAX 40
typedef struct {
	char text[48];
	char roma[48];
} lyrics_ruby_t;

// Parses a ruby-aligned line into `out[]`. Returns token count, or 0 if the
// line is legacy plain romaji without '\x1f'.
int lyrics_parse_ruby(const char *roma_line, lyrics_ruby_t *out, int max_out);

// Converts a ruby-aligned line into space-separated plain Romaji text.
// Copies plain `roma_line` unchanged if it has no '\x1f'.
void lyrics_ruby_to_plain(const char *roma_line, char *out, size_t cap);

#endif /* LYRICS_H */
