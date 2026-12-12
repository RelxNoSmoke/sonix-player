#include "ebookfonts.h"

#include <stdio.h>
#include <string.h>
#include <unistd.h>

#include "src/gui/fonts/fonts.h"
#include "src/system/core/respath.h"

// The firmware's own copy, then the card's.
#define EBOOK_FONT_DIR SONIX_RESOURCE_DIR "/fonts/ebook"
// The interface's CJK faces, used directly for Chinese/Japanese books and as
// a fallback chain for Bookerly when Latin books contain CJK characters.
#define UI_FONT_DIR SONIX_RESOURCE_DIR "/fonts"

#ifdef HOST_BUILD
#define HOST_FONT_DIR "assets/fonts"
#else
#define HOST_FONT_DIR UI_FONT_DIR
#endif

// The four files, in the order ebookfonts_face() falls back through.
typedef enum {
	FACE_REGULAR = 0,
	FACE_ITALIC,
	FACE_BOLD,
	FACE_BOLD_ITALIC,
	FACE_COUNT,
} face_t;

static const char *const FACE_FILES[FACE_COUNT] = {
	"Bookerly-Regular.ttf",
	"Bookerly-Italic.ttf",
	"Bookerly-Bold.ttf",
	"Bookerly-BoldItalic.ttf",
};

// Rodin has no italic: the slanted styles come back as missing and fall back
// to the upright ones.
static const char *const JAPANESE_FILES[FACE_COUNT] = {
	"japanese.otf",
	NULL,
	"japanese-bold.otf",
	NULL,
};

static const char *const *face_files = FACE_FILES;

static char font_dir[512];
static char saved_sd_root[256];
static lv_font_t *faces[FACE_COUNT];
static lv_font_t *fallbacks[FACE_COUNT];
// Which faces have already been looked for and not found, so a book full of
// italics does not try to open a missing file on every paragraph. It must be
// cleared whenever the faces are -- hence a file static rather than a static
// local inside ebookfonts_face(), which close_faces() could not reach.
static bool tried[FACE_COUNT];
static int current_size = 20;
static ebook_script_t current_script = EBOOK_SCRIPT_LATIN;
static bool have_regular;

static lv_font_t *try_create_font(const char *path, int size) {
	if (access(path, R_OK) != 0) {
		return NULL;
	}
	return lv_freetype_font_create(path, LV_FREETYPE_FONT_RENDER_MODE_BITMAP, (uint32_t)size,
								   LV_FREETYPE_FONT_STYLE_NORMAL);
}

static lv_font_t *open_ui_face(bool allow_bold, bool allow_regular, int size) {
	const char *dirs[3];
	int dir_count = 0;
	dirs[dir_count++] = UI_FONT_DIR;
	if (strcmp(HOST_FONT_DIR, UI_FONT_DIR) != 0) {
		dirs[dir_count++] = HOST_FONT_DIR;
	}
	char sd_fonts[320];
	if (saved_sd_root[0]) {
		snprintf(sd_fonts, sizeof(sd_fonts), "%s/.local/fonts", saved_sd_root);
		dirs[dir_count++] = sd_fonts;
	}

	const char *names[4];
	int name_count = 0;
	if (allow_bold) {
		names[name_count++] = "bold.otf";
		names[name_count++] = "bold.ttf";
	}
	if (allow_regular) {
		names[name_count++] = "default.otf";
		names[name_count++] = "default.ttf";
	}

	char path[640];
	for (int d = 0; d < dir_count; d++) {
		for (int n = 0; n < name_count; n++) {
			snprintf(path, sizeof(path), "%s/%s", dirs[d], names[n]);
			lv_font_t *font = try_create_font(path, size);
			if (font) {
				return font;
			}
		}
	}
	return NULL;
}

static lv_font_t *open_face(face_t which, int size) {
	if (current_script == EBOOK_SCRIPT_CHINESE) {
		if (which == FACE_REGULAR) {
			return open_ui_face(false, true, size);
		}
		if (which == FACE_BOLD) {
			return open_ui_face(true, false, size);
		}
		return NULL;
	}

	if (!face_files[which]) {
		return NULL;
	}
	char path[640];
	snprintf(path, sizeof(path), "%s/%s", font_dir, face_files[which]);
	// The style is NORMAL for every face on purpose: the slant and the weight
	// are in the file, which is the whole point of shipping four of them. Asking
	// FreeType to slant Bookerly Regular would produce a fifth thing that is
	// neither the publisher's italic nor the designer's.
	lv_font_t *font = try_create_font(path, size);
	if (!font) {
		return NULL;
	}

	// Rodin's line is two ems tall -- its hhea line gap is a whole em -- which
	// sets a book double-spaced. A line of one and a half ems, the em box (0.12
	// below the baseline to 0.88 above) in the middle of it, is how Japanese
	// prose is usually leaded; the spacing setting adds to it as it does to
	// Bookerly's.
	if (current_script == EBOOK_SCRIPT_JAPANESE) {
		font->line_height = size * 3 / 2;
		font->base_line = size * 37 / 100;
	}

	// Chain MiSans CJK behind Bookerly / Rodin at the same pixel size so mixed
	// Chinese prose in Latin books and missing kanji in Japanese books never
	// draw tofu boxes.
	bool want_bold = (which == FACE_BOLD || which == FACE_BOLD_ITALIC);
	fallbacks[which] = open_ui_face(want_bold, true, size);
	if (fallbacks[which]) {
		font->fallback = fallbacks[which];
	}
	return font;
}

static void close_faces(void) {
	for (int i = 0; i < FACE_COUNT; i++) {
		if (faces[i]) {
			faces[i]->fallback = NULL;
			lv_freetype_font_delete(faces[i]);
			faces[i] = NULL;
		}
		if (fallbacks[i]) {
			lv_freetype_font_delete(fallbacks[i]);
			fallbacks[i] = NULL;
		}
		tried[i] = false;
	}
	have_regular = false;
}

bool ebookfonts_open(const char *sd_root, int size, ebook_script_t script) {
	ebookfonts_close();

	current_size = size > 0 ? size : 20;
	current_script = script;
	snprintf(saved_sd_root, sizeof(saved_sd_root), "%s", sd_root ? sd_root : "");
	face_files = (script == EBOOK_SCRIPT_JAPANESE) ? JAPANESE_FILES : FACE_FILES;

	if (script == EBOOK_SCRIPT_CHINESE) {
		snprintf(font_dir, sizeof(font_dir), "%s", UI_FONT_DIR);
		faces[FACE_REGULAR] = open_face(FACE_REGULAR, current_size);
	} else {
		snprintf(font_dir, sizeof(font_dir), "%s", script == EBOOK_SCRIPT_JAPANESE ? UI_FONT_DIR : EBOOK_FONT_DIR);
		faces[FACE_REGULAR] = open_face(FACE_REGULAR, current_size);
		if (!faces[FACE_REGULAR] && saved_sd_root[0]) {
			snprintf(font_dir, sizeof(font_dir), "%s/.local/fonts", saved_sd_root);
			faces[FACE_REGULAR] = open_face(FACE_REGULAR, current_size);
		}
	}

	have_regular = faces[FACE_REGULAR] != NULL;
	if (!have_regular) {
		fprintf(stderr, "ebook: no %s in %s; reading with the interface font\n",
				script == EBOOK_SCRIPT_CHINESE ? "default.otf" : face_files[FACE_REGULAR], font_dir);
	}
	return have_regular;
}

void ebookfonts_close(void) {
	close_faces();
	font_dir[0] = '\0';
}

bool ebookfonts_set_size(int size) {
	if (size <= 0 || size == current_size) {
		return have_regular;
	}

	// Which faces were in use, so the same ones come back at the new size and
	// no more: a book with no bold does not acquire the bold face because the
	// reader changed size.
	bool wanted[FACE_COUNT];
	for (int i = 0; i < FACE_COUNT; i++) {
		wanted[i] = faces[i] != NULL;
	}

	close_faces();
	current_size = size;
	for (int i = 0; i < FACE_COUNT; i++) {
		if (wanted[i]) {
			faces[i] = open_face((face_t)i, current_size);
		}
	}
	have_regular = faces[FACE_REGULAR] != NULL;
	return have_regular;
}

int ebookfonts_size(void) { return current_size; }
bool ebookfonts_present(void) { return have_regular; }

// Loads a face the first time the book asks for it. `tried` is what stops a
// missing file being opened again on every paragraph; close_faces() clears it.
static lv_font_t *face_or_load(face_t which) {
	if (faces[which]) {
		return faces[which];
	}
	if (tried[which]) {
		return NULL;
	}
	tried[which] = true;
	faces[which] = open_face(which, current_size);
	return faces[which];
}

const lv_font_t *ebookfonts_face(bool bold, bool italic) {
	if (!have_regular) {
		// No primary font at all: the interface font, which already carries
		// CJK glyphs.
		return &font_ui_20;
	}

	if (bold && italic) {
		lv_font_t *f = face_or_load(FACE_BOLD_ITALIC);
		if (f) {
			return f;
		}
		// The order the markdown asks for: italic before bold, because losing
		// the slant of a title is more noticeable than losing its weight.
		f = face_or_load(FACE_ITALIC);
		if (f) {
			return f;
		}
		f = face_or_load(FACE_BOLD);
		if (f) {
			return f;
		}
		return faces[FACE_REGULAR];
	}
	if (italic) {
		lv_font_t *f = face_or_load(FACE_ITALIC);
		return f ? f : faces[FACE_REGULAR];
	}
	if (bold) {
		lv_font_t *f = face_or_load(FACE_BOLD);
		return f ? f : faces[FACE_REGULAR];
	}
	return faces[FACE_REGULAR];
}
