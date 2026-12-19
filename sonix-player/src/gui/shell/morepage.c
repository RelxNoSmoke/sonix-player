#include "morepage.h"

#include "lvgl/lvgl.h"

#include "src/gui/audio/dacpage.h"
#include "src/gui/audio/metronomepage.h"
#include "src/gui/ebook/ebookpage.h"
#include "src/gui/flappybird/flappybird.h"
#include "src/gui/library/filespage.h"
#include "src/gui/gearboy/gearboypage.h"
#include "src/gui/settings/applock.h"
#include "src/gui/shell/gridpage.h"
#include "src/gui/shell/icons.h"
#include "src/gui/shell/settingsrow.h"
#include "src/gui/tools/calculator.h"
#include "src/gui/tools/dictpage.h"
#include "src/gui/tools/gallerypage.h"
#include "src/gui/tools/tool_icons.h"

lv_obj_t *morepage_screen;
static lv_obj_t *more_grid;

static void open_dictionary(void) { applock_open_screen(APPLOCK_DICTIONARY, "dictionary", dictpage_screen); }
static void open_calculator(void) { applock_open_screen(APPLOCK_CALCULATOR, "calculator", calculator_screen); }
static void open_gallery(void) { applock_open_screen(APPLOCK_GALLERY, "gallery", gallerypage_screen); }
#if GB_CORE
static void open_gearboy(void) { applock_open_screen(APPLOCK_GAMES, "gearboy", gearboypage_screen); }
#endif
static void open_books(void) { applock_open_action(APPLOCK_BOOKS, "books", ebookpage_open); }
static void open_files(void) { applock_open_action(APPLOCK_FILES, "file_explorer", filespage_open); }
static void open_flappybird(void) { applock_open_action(APPLOCK_GAMES, "flappy_bird", flappybird_open); }
static void open_metronome(void) { applock_open_screen(APPLOCK_METRONOME, "metronome", metronomepage_screen); }

static void screen_loaded_cb(lv_event_t *e) {
	(void)e;
	gridpage_hint_scroll(more_grid);
}

void morepage_init(gui_config_t *cfg) {
	const grid_entry_t entries[] = {
		{"dictionary", &icon_menu_dictionary, NULL, open_dictionary},
		{"calculator", &icon_menu_calculator, NULL, open_calculator},
		{"gallery", &icon_menu_gallery, NULL, open_gallery},
		{"dac", &icon_menu_dac, &dacpage_screen, NULL},
#if GB_CORE
		// The Game Boy emulator. Present only when the binary was built with
		// GB=1 (see the Makefile).
		{"gearboy", &icon_menu_gearboy, NULL, open_gearboy},
#endif
		// An action rather than a screen: the shelf reads the Ebook folder again
		// every time it is opened, so a book copied onto the card turns up
		// without a restart.
		{"books", &icon_menu_books, NULL, open_books},
		// An action for the same reason the shelf is one: the listing is read
		// when the page is entered, so a card that changed under the player
		// shows what is on it now.
		{"file_explorer", &icon_menu_file_explorer, NULL, open_files},
		// An action: the artwork is read from the resource tree on the way in.
		{"flappy_bird", &icon_menu_flappy_bird, NULL, open_flappybird},
		{"metronome", &icon_menu_metronome, NULL, open_metronome},
	};

	// Two columns by three rows, like the Music and Wireless pages, so a tile
	// here is exactly the size of a tile there. Past the third row, the page
	// scrolls down to the remaining tiles.
	more_grid = gridpage_build(morepage_screen, cfg, entries, (int)(sizeof(entries) / sizeof(entries[0])), 2, 3, true);
	gridpage_set_scrolling(more_grid);
	lv_obj_add_event_cb(morepage_screen, screen_loaded_cb, LV_EVENT_SCREEN_LOADED, NULL);

	settingsrow_title(morepage_screen, cfg, "more");
}
