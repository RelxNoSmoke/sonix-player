#include "gallerypage.h"

#include <dirent.h>
#include <malloc.h>
#include <pthread.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>

#include "src/gui/fonts/fonts.h"
#include "src/gui/nowplaying/cover.h"
#include "src/gui/nowplaying/player.h"
#include "src/gui/shell/gui.h"
#include "src/gui/shell/icons.h"
#include "src/gui/shell/settingsrow.h"
#include "src/gui/shell/spinner.h"
#include "src/gui/shell/switcher.h"
#include "src/gui/shell/theme.h"
#include "src/system/core/lang.h"
#include "src/system/core/utils.h"
#include "src/system/device/system.h"

lv_obj_t *gallerypage_screen;

#define GALLERY_MAX_ITEMS 240
#define GALLERY_MAX_FOLDERS 16
#define THUMB_POOL_SIZE 24
#define THUMB_DECODE_SZ 96
#define VIEWER_DECODE_W 320
#define VIEWER_DECODE_H 480
#define GRID_COLS 3
#define GRID_GAP 8

typedef struct {
	char path[1024];
	char name[256];
	int folder_idx;
} gallery_item_t;

typedef struct {
	char rel_name[256];
} gallery_folder_t;

typedef struct {
	bool in_use;
	int item_idx;
	bool loaded;
	cover_image_t img;
	uint32_t stamp;
} thumb_slot_t;

static gui_config_t *g_cfg;
static int tile_sz = 140;

static gallery_item_t items[GALLERY_MAX_ITEMS];
static int item_count = 0;

static gallery_folder_t folders[GALLERY_MAX_FOLDERS];
static int folder_count = 0;
static int active_folder = -1; // -1 = all images

static int filtered_indices[GALLERY_MAX_ITEMS];
static int filtered_count = 0;

// Grid UI
static lv_obj_t *folder_btn, *folder_lbl;
static lv_obj_t *grid_scroll, *grid_wrap;
static lv_obj_t *tile_btns[GALLERY_MAX_ITEMS];
static lv_obj_t *tile_imgs[GALLERY_MAX_ITEMS];
static int tile_obj_count = 0;
static lv_obj_t *empty_box, *empty_lbl;

static thumb_slot_t thumb_pool[THUMB_POOL_SIZE];
static uint32_t thumb_clock = 0;

// Lightbox Viewer UI
static lv_obj_t *viewer_box;
static lv_obj_t *viewer_img;
static lv_obj_t *viewer_busy;
static lv_obj_t *viewer_err;
static lv_obj_t *viewer_top_bar, *viewer_title_lbl;
static lv_obj_t *viewer_dock, *viewer_zoom_lbl;

static bool in_viewer = false;
static bool hud_visible = true;
static int viewer_pos = 0; // index into filtered_indices[]
static cover_image_t viewer_cover;
static bool viewer_has_img = false;
static int viewer_base_scale = 256;
static int zoom_scale = 256; // 256 = 1x, 384 = 1.5x, 512 = 2x, 768 = 3x
static int rot_deg = 0;		 // 0, 90, 180, 270
static int pan_x = 0, pan_y = 0;

static bool v_dragging = false;
static bool v_moved = false;
static lv_point_t v_start_pt, v_prev_pt;

// Background worker thread (single thread: prioritizes viewer decode over thumbnails)
typedef struct {
	bool pending;
	uint32_t gen;
	int item_idx;
	char path[1024];
	int w, h;
} worker_job_t;

typedef struct {
	uint32_t gen;
	int item_idx;
	bool is_viewer;
	bool ok;
	cover_image_t img;
} worker_result_t;

static pthread_mutex_t w_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t w_cond = PTHREAD_COND_INITIALIZER;
static bool worker_started = false;
static uint32_t session_gen = 1;
static worker_job_t viewer_job;
static worker_job_t thumb_job;

static bool tap_blocked(void) { return player_sheet_drag_active() || switcher_back_drag_active(); }

// ---------------------------------------------------------------------------
// Scanning & filtering
// ---------------------------------------------------------------------------

static bool is_image_file(const char *name) {
	return has_extension(name, ".jpg") || has_extension(name, ".jpeg") || has_extension(name, ".png") ||
		   has_extension(name, ".gif") || has_extension(name, ".bmp");
}

static bool is_skipped_dir(const char *name) {
	if (!name || name[0] == '.')
		return true;
	return strcasecmp(name, "System Volume Information") == 0 || strcasecmp(name, "LOST.DIR") == 0 ||
		   strcasecmp(name, "music") == 0 || strcasecmp(name, "audiobooks") == 0 ||
		   strcasecmp(name, "Podcasts") == 0 || strcasecmp(name, "Games") == 0;
}

static int ensure_folder(const char *rel) {
	for (int i = 0; i < folder_count; i++) {
		if (strcmp(folders[i].rel_name, rel) == 0)
			return i;
	}
	if (folder_count >= GALLERY_MAX_FOLDERS)
		return -1;
	snprintf(folders[folder_count].rel_name, sizeof(folders[0].rel_name), "%s", rel);
	return folder_count++;
}

static void scan_dir(const char *dir_path, const char *rel_label, int depth) {
	if (item_count >= GALLERY_MAX_ITEMS || depth > 2)
		return;
	DIR *d = opendir(dir_path);
	if (!d)
		return;

	char subdirs[16][1024];
	char subrels[16][256];
	int nsub = 0;

	struct dirent *ent;
	while ((ent = readdir(d)) != NULL && item_count < GALLERY_MAX_ITEMS) {
		if (strcmp(ent->d_name, ".") == 0 || strcmp(ent->d_name, "..") == 0)
			continue;
		if (ent->d_name[0] == '.')
			continue;

		char full[1024];
		int fn = snprintf(full, sizeof(full), "%s/%s", dir_path, ent->d_name);
		if (fn < 0 || (size_t)fn >= sizeof(full))
			continue;
		struct stat st;
		if (stat(full, &st) != 0)
			continue;

		if (S_ISDIR(st.st_mode)) {
			if (!is_skipped_dir(ent->d_name) && depth < 2 && nsub < 16) {
				memcpy(subdirs[nsub], full, sizeof(subdirs[0]));
				snprintf(subrels[nsub], sizeof(subrels[0]), "%s", ent->d_name);
				nsub++;
			}
		} else if (S_ISREG(st.st_mode) && is_image_file(ent->d_name)) {
			int fi = ensure_folder(rel_label);
			if (fi < 0)
				continue;
			gallery_item_t *it = &items[item_count++];
			memcpy(it->path, full, sizeof(it->path));
			snprintf(it->name, sizeof(it->name), "%s", ent->d_name);
			it->folder_idx = fi;
		}
	}
	closedir(d);

	for (int i = 0; i < nsub && item_count < GALLERY_MAX_ITEMS; i++) {
		scan_dir(subdirs[i], subrels[i], depth + 1);
	}
}

static int cmp_item(const void *a, const void *b) {
	const gallery_item_t *ia = (const gallery_item_t *)a;
	const gallery_item_t *ib = (const gallery_item_t *)b;
	return strcasecmp(ia->name, ib->name);
}

static void scan_all_photos(void) {
	item_count = 0;
	folder_count = 0;
	if (!gui_card_available())
		return;
	const char *root = storage_sd_root();
	if (!root || !root[0])
		return;

	static const char *const PRIO[] = {"Pictures", "Photos", "Images", "DCIM", "Wallpaper"};
	for (size_t i = 0; i < sizeof(PRIO) / sizeof(PRIO[0]) && item_count < GALLERY_MAX_ITEMS; i++) {
		char sub[1024];
		int sn = snprintf(sub, sizeof(sub), "%s/%s", root, PRIO[i]);
		if (sn < 0 || (size_t)sn >= sizeof(sub))
			continue;
		struct stat st;
		if (stat(sub, &st) == 0 && S_ISDIR(st.st_mode)) {
			scan_dir(sub, PRIO[i], 1);
		}
	}

	// Also scan root & remaining non-music directories (avoiding re-scanning PRIO)
	DIR *d = opendir(root);
	if (d) {
		struct dirent *ent;
		while ((ent = readdir(d)) != NULL && item_count < GALLERY_MAX_ITEMS) {
			if (strcmp(ent->d_name, ".") == 0 || strcmp(ent->d_name, "..") == 0 || ent->d_name[0] == '.')
				continue;
			char full[1024];
			int fn = snprintf(full, sizeof(full), "%s/%s", root, ent->d_name);
			if (fn < 0 || (size_t)fn >= sizeof(full))
				continue;
			struct stat st;
			if (stat(full, &st) != 0)
				continue;
			if (S_ISREG(st.st_mode) && is_image_file(ent->d_name)) {
				int fi = ensure_folder("/");
				if (fi >= 0) {
					gallery_item_t *it = &items[item_count++];
					memcpy(it->path, full, sizeof(it->path));
					snprintf(it->name, sizeof(it->name), "%s", ent->d_name);
					it->folder_idx = fi;
				}
			} else if (S_ISDIR(st.st_mode) && !is_skipped_dir(ent->d_name)) {
				bool already = false;
				for (size_t i = 0; i < sizeof(PRIO) / sizeof(PRIO[0]); i++) {
					if (strcasecmp(ent->d_name, PRIO[i]) == 0) {
						already = true;
						break;
					}
				}
				if (!already) {
					scan_dir(full, ent->d_name, 1);
				}
			}
		}
		closedir(d);
	}

	if (item_count > 1) {
		qsort(items, (size_t)item_count, sizeof(items[0]), cmp_item);
	}
	if (active_folder >= folder_count) {
		active_folder = -1;
	}
}

// ---------------------------------------------------------------------------
// Thumbnail pool & async worker
// ---------------------------------------------------------------------------

static void thumb_release_slot(int s) {
	if (thumb_pool[s].in_use) {
		int idx = thumb_pool[s].item_idx;
		for (int f = 0; f < filtered_count && f < tile_obj_count; f++) {
			if (filtered_indices[f] == idx && tile_imgs[f]) {
				lv_image_set_src(tile_imgs[f], &icon_files_image);
				lv_image_set_scale(tile_imgs[f], 256);
				lv_obj_set_style_image_recolor_opa(tile_imgs[f], LV_OPA_COVER, 0);
				lv_obj_set_style_image_opa(tile_imgs[f], LV_OPA_40, 0);
				break;
			}
		}
		cover_free(&thumb_pool[s].img);
	}
	memset(&thumb_pool[s], 0, sizeof(thumb_pool[s]));
}

static void release_all_thumbs(void) {
	for (int i = 0; i < THUMB_POOL_SIZE; i++) {
		thumb_release_slot(i);
	}
}

static int thumb_find_slot(int item_idx) {
	for (int i = 0; i < THUMB_POOL_SIZE; i++) {
		if (thumb_pool[i].in_use && thumb_pool[i].item_idx == item_idx) {
			return i;
		}
	}
	return -1;
}

static void request_visible_thumbs(void);

static void on_worker_result(void *user) {
	worker_result_t *res = (worker_result_t *)user;
	bool stale = (res->gen != session_gen);
	if (stale) {
		cover_free(&res->img);
		free(res);
		return;
	}

	if (res->is_viewer) {
		if (!in_viewer || viewer_pos < 0 || viewer_pos >= filtered_count ||
			filtered_indices[viewer_pos] != res->item_idx) {
			cover_free(&res->img);
			free(res);
			return;
		}
		lv_obj_set_hidden(viewer_busy, true);
		if (!res->ok) {
			lv_obj_set_hidden(viewer_err, false);
			free(res);
			return;
		}
		lv_image_set_src(viewer_img, NULL);
		cover_free(&viewer_cover);
		viewer_cover = res->img;
		viewer_cover.dsc.data = viewer_cover.pixels;
		viewer_has_img = true;

		int sw = (int)viewer_cover.dsc.header.w;
		int sh = (int)viewer_cover.dsc.header.h;
		int sx = sw > 0 ? ((int)g_cfg->screen_width * 256) / sw : 256;
		int sy = sh > 0 ? ((int)g_cfg->screen_height * 256) / sh : 256;
		viewer_base_scale = sx < sy ? sx : sy;
		if (viewer_base_scale < 256) {
			viewer_base_scale = 256;
		}

		lv_image_set_src(viewer_img, &viewer_cover.dsc);
		lv_image_set_pivot(viewer_img, viewer_cover.dsc.header.w / 2, viewer_cover.dsc.header.h / 2);
		lv_image_set_scale(viewer_img, (uint32_t)((viewer_base_scale * zoom_scale) / 256));
		lv_image_set_rotation(viewer_img, rot_deg * 10);
		lv_obj_align(viewer_img, LV_ALIGN_CENTER, pan_x, pan_y);
		lv_obj_set_hidden(viewer_img, false);
		free(res);
		return;
	}

	// Thumbnail result
	int slot = thumb_find_slot(res->item_idx);
	if (!res->ok || slot < 0) {
		cover_free(&res->img);
		if (slot >= 0 && !res->ok) {
			thumb_pool[slot].loaded = true; // mark settled (failed)
		}
		free(res);
		if (lv_screen_active() == gallerypage_screen && !in_viewer) {
			request_visible_thumbs();
		}
		return;
	}

	thumb_pool[slot].img = res->img;
	thumb_pool[slot].img.dsc.data = thumb_pool[slot].img.pixels;
	thumb_pool[slot].loaded = true;
	thumb_pool[slot].stamp = ++thumb_clock;

	for (int f = 0; f < filtered_count && f < tile_obj_count; f++) {
		if (filtered_indices[f] == res->item_idx && tile_imgs[f]) {
			lv_obj_set_style_image_recolor_opa(tile_imgs[f], LV_OPA_TRANSP, 0);
			lv_obj_set_style_image_opa(tile_imgs[f], LV_OPA_COVER, 0);
			lv_image_set_src(tile_imgs[f], &thumb_pool[slot].img.dsc);
			int tw = (int)thumb_pool[slot].img.dsc.header.w;
			int th = (int)thumb_pool[slot].img.dsc.header.h;
			lv_image_set_pivot(tile_imgs[f], tw / 2, th / 2);
			int tscale = (tw > 0 && tw < tile_sz) ? (tile_sz * 256 + tw / 2) / tw : 256;
			lv_image_set_scale(tile_imgs[f], (uint32_t)tscale);
			break;
		}
	}
	free(res);
	if (lv_screen_active() == gallerypage_screen && !in_viewer) {
		request_visible_thumbs();
	}
}

static void *gallery_worker(void *arg) {
	(void)arg;
	thread_be_low_priority("gallery");

	for (;;) {
		pthread_mutex_lock(&w_lock);
		while (!viewer_job.pending && !thumb_job.pending) {
			pthread_cond_wait(&w_cond, &w_lock);
		}
		bool is_v = viewer_job.pending;
		worker_job_t job = is_v ? viewer_job : thumb_job;
		if (is_v) {
			viewer_job.pending = false;
		} else {
			thumb_job.pending = false;
		}
		pthread_mutex_unlock(&w_lock);

		worker_result_t *res = calloc(1, sizeof(*res));
		if (!res) {
			continue;
		}
		res->gen = job.gen;
		res->item_idx = job.item_idx;
		res->is_viewer = is_v;
		res->ok = cover_load_image_file(job.path, job.w, job.h, is_v ? COVER_FIT_CONTAIN : COVER_FIT_COVER,
										&res->img);

		if (!gui_post(on_worker_result, res)) {
			cover_free(&res->img);
			free(res);
		}
	}
	return NULL;
}

static void ensure_worker_started(void) {
	pthread_mutex_lock(&w_lock);
	if (worker_started) {
		pthread_mutex_unlock(&w_lock);
		return;
	}
	worker_started = true;
	pthread_mutex_unlock(&w_lock);

	pthread_t th;
	if (pthread_create(&th, NULL, gallery_worker, NULL) != 0) {
		pthread_mutex_lock(&w_lock);
		worker_started = false;
		pthread_mutex_unlock(&w_lock);
		return;
	}
	pthread_detach(th);
}

static int pick_thumb_slot(int first_vis, int last_vis) {
	for (int i = 0; i < THUMB_POOL_SIZE; i++) {
		if (!thumb_pool[i].in_use) {
			return i;
		}
	}
	// Evict farthest offscreen slot first, then oldest LRU
	int best = 0;
	int best_score = -1;
	for (int i = 0; i < THUMB_POOL_SIZE; i++) {
		int pos = -1;
		for (int f = 0; f < filtered_count; f++) {
			if (filtered_indices[f] == thumb_pool[i].item_idx) {
				pos = f;
				break;
			}
		}
		bool offscreen = (pos < first_vis || pos >= last_vis);
		if (offscreen) {
			return i;
		}
		int age = (int)(thumb_clock - thumb_pool[i].stamp);
		if (age > best_score) {
			best_score = age;
			best = i;
		}
	}
	return best;
}

static void request_visible_thumbs(void) {
	if (!grid_scroll || filtered_count <= 0 || in_viewer)
		return;
	lv_obj_update_layout(grid_scroll);
	int sy = (int)lv_obj_get_scroll_y(grid_scroll);
	int vh = lv_obj_get_height(grid_scroll);
	int row_pitch = tile_sz + GRID_GAP;
	int first_row = sy / row_pitch;
	if (first_row < 0)
		first_row = 0;
	int last_row = (sy + vh) / row_pitch + 2;

	int first_vis = first_row * GRID_COLS;
	int last_vis = last_row * GRID_COLS;
	if (last_vis > filtered_count)
		last_vis = filtered_count;
	if (last_vis - first_vis > THUMB_POOL_SIZE)
		last_vis = first_vis + THUMB_POOL_SIZE;

	for (int f = first_vis; f < last_vis; f++) {
		int idx = filtered_indices[f];
		int slot = thumb_find_slot(idx);
		if (slot >= 0) {
			thumb_pool[slot].stamp = ++thumb_clock;
			continue;
		}
		int s = pick_thumb_slot(first_vis, last_vis);
		thumb_release_slot(s);
		thumb_pool[s].in_use = true;
		thumb_pool[s].item_idx = idx;
		thumb_pool[s].loaded = false;
		thumb_pool[s].stamp = ++thumb_clock;

		ensure_worker_started();
		pthread_mutex_lock(&w_lock);
		thumb_job.gen = session_gen;
		thumb_job.item_idx = idx;
		snprintf(thumb_job.path, sizeof(thumb_job.path), "%s", items[idx].path);
		thumb_job.w = THUMB_DECODE_SZ;
		thumb_job.h = THUMB_DECODE_SZ;
		thumb_job.pending = true;
		pthread_cond_signal(&w_cond);
		pthread_mutex_unlock(&w_lock);
		break; // queue one at a time; worker chains next on completion
	}
}

// ---------------------------------------------------------------------------
// Lightbox Viewer
// ---------------------------------------------------------------------------

static void viewer_drop_image(void) {
	lv_image_set_src(viewer_img, NULL);
	cover_free(&viewer_cover);
	viewer_has_img = false;
}

static void viewer_update_hud(void) {
	if (viewer_pos >= 0 && viewer_pos < filtered_count) {
		int idx = filtered_indices[viewer_pos];
		lv_label_set_text_fmt(viewer_title_lbl, "%s  (%d/%d)", items[idx].name, viewer_pos + 1, filtered_count);
	}
	int pct = (zoom_scale * 100 + 128) / 256;
	lv_label_set_text_fmt(viewer_zoom_lbl, "%d%%", pct);
	lv_obj_set_hidden(viewer_top_bar, !hud_visible);
	lv_obj_set_hidden(viewer_dock, !hud_visible);
}

static void viewer_load_current(void) {
	if (viewer_pos < 0 || viewer_pos >= filtered_count)
		return;
	int idx = filtered_indices[viewer_pos];

	viewer_drop_image();
	viewer_base_scale = 256;
	zoom_scale = 256;
	rot_deg = 0;
	pan_x = 0;
	pan_y = 0;

	lv_obj_set_hidden(viewer_img, true);
	lv_obj_set_hidden(viewer_err, true);
	lv_obj_set_hidden(viewer_busy, false);
	viewer_update_hud();

	ensure_worker_started();
	pthread_mutex_lock(&w_lock);
	viewer_job.gen = session_gen;
	viewer_job.item_idx = idx;
	snprintf(viewer_job.path, sizeof(viewer_job.path), "%s", items[idx].path);
	viewer_job.w = VIEWER_DECODE_W;
	viewer_job.h = VIEWER_DECODE_H;
	viewer_job.pending = true;
	pthread_cond_signal(&w_cond);
	pthread_mutex_unlock(&w_lock);
}

static void viewer_open_at(int pos) {
	if (pos < 0 || pos >= filtered_count)
		return;
	release_all_thumbs();
	malloc_trim(0);
	in_viewer = true;
	hud_visible = true;
	viewer_pos = pos;
	back_gesture_blocked(true);
	back_btn_tint_on_screen(gallerypage_screen, true, lv_color_white());
	lv_obj_set_hidden(viewer_box, false);
	lv_obj_move_foreground(viewer_box);
	viewer_load_current();
}

static void viewer_close(void) {
	if (!in_viewer)
		return;
	in_viewer = false;
	back_gesture_blocked(false);
	back_btn_tint_on_screen(gallerypage_screen, false, lv_color_white());
	pthread_mutex_lock(&w_lock);
	viewer_job.pending = false;
	pthread_mutex_unlock(&w_lock);
	viewer_drop_image();
	lv_obj_set_hidden(viewer_box, true);
	request_visible_thumbs();
}

static void viewer_step(int delta) {
	if (filtered_count <= 1)
		return;
	viewer_pos = (viewer_pos + delta + filtered_count) % filtered_count;
	viewer_load_current();
}

static void viewer_apply_transform(void) {
	if (!viewer_has_img)
		return;
	lv_image_set_scale(viewer_img, (uint32_t)((viewer_base_scale * zoom_scale) / 256));
	lv_image_set_rotation(viewer_img, rot_deg * 10);
	if (zoom_scale <= 256) {
		pan_x = 0;
		pan_y = 0;
	}
	lv_obj_align(viewer_img, LV_ALIGN_CENTER, pan_x, pan_y);
	viewer_update_hud();
}

static void viewer_dock_cb(lv_event_t *e) {
	int op = (int)(intptr_t)lv_event_get_user_data(e);
	if (op == 0) {
		viewer_step(-1);
	} else if (op == 1) {
		if (zoom_scale > 256) {
			zoom_scale -= 128;
			if (zoom_scale < 256)
				zoom_scale = 256;
			viewer_apply_transform();
		}
	} else if (op == 2) {
		if (zoom_scale < 768) {
			zoom_scale += 128;
			if (zoom_scale > 768)
				zoom_scale = 768;
			viewer_apply_transform();
		}
	} else if (op == 3) {
		rot_deg = (rot_deg + 90) % 360;
		viewer_apply_transform();
	} else if (op == 4) {
		viewer_step(1);
	} else if (op == 5) {
		viewer_close();
	}
}

static void viewer_touch_cb(lv_event_t *e) {
	lv_event_code_t code = lv_event_get_code(e);
	lv_indev_t *indev = lv_indev_active();
	if (!indev)
		return;
	lv_point_t pt;
	lv_indev_get_point(indev, &pt);

	if (code == LV_EVENT_PRESSED) {
		v_dragging = true;
		v_moved = false;
		v_start_pt = pt;
		v_prev_pt = pt;
		return;
	}
	if (!v_dragging)
		return;
	if (code == LV_EVENT_PRESSING) {
		int dx = pt.x - v_start_pt.x;
		int dy = pt.y - v_start_pt.y;
		if (LV_ABS(dx) > 10 || LV_ABS(dy) > 10)
			v_moved = true;
		if (zoom_scale > 256 && viewer_has_img) {
			pan_x += pt.x - v_prev_pt.x;
			pan_y += pt.y - v_prev_pt.y;
			int max_px = (g_cfg->screen_width * (zoom_scale - 256)) / 512 + 60;
			int max_py = (g_cfg->screen_height * (zoom_scale - 256)) / 512 + 60;
			if (pan_x > max_px)
				pan_x = max_px;
			if (pan_x < -max_px)
				pan_x = -max_px;
			if (pan_y > max_py)
				pan_y = max_py;
			if (pan_y < -max_py)
				pan_y = -max_py;
			lv_obj_align(viewer_img, LV_ALIGN_CENTER, pan_x, pan_y);
		}
		v_prev_pt = pt;
		return;
	}
	if (code == LV_EVENT_RELEASED || code == LV_EVENT_PRESS_LOST) {
		v_dragging = false;
		int dx = pt.x - v_start_pt.x;
		int dy = pt.y - v_start_pt.y;
		if (!v_moved && LV_ABS(dx) < 12 && LV_ABS(dy) < 12) {
			hud_visible = !hud_visible;
			viewer_update_hud();
		} else if (zoom_scale <= 256 && LV_ABS(dx) > 64 && LV_ABS(dx) > LV_ABS(dy) * 2) {
			viewer_step(dx < 0 ? 1 : -1);
		}
	}
}

// ---------------------------------------------------------------------------
// Grid view rebuild & callbacks
// ---------------------------------------------------------------------------

static void tile_clicked_cb(lv_event_t *e) {
	if (tap_blocked())
		return;
	int pos = (int)(intptr_t)lv_event_get_user_data(e);
	viewer_open_at(pos);
}

static void grid_scroll_cb(lv_event_t *e) {
	(void)e;
	request_visible_thumbs();
}

static void rebuild_grid(void) {
	release_all_thumbs();
	lv_obj_clean(grid_wrap);
	tile_obj_count = 0;

	filtered_count = 0;
	for (int i = 0; i < item_count; i++) {
		if (active_folder < 0 || items[i].folder_idx == active_folder) {
			filtered_indices[filtered_count++] = i;
		}
	}

	if (active_folder < 0) {
		lv_label_set_text_fmt(folder_lbl, "%s (%d)", tr("gallery_all"), item_count);
	} else {
		const char *fname = strcmp(folders[active_folder].rel_name, "/") == 0 ? tr("gallery_root")
																				 : folders[active_folder].rel_name;
		lv_label_set_text_fmt(folder_lbl, "%s (%d)", fname, filtered_count);
	}
	lv_obj_set_hidden(folder_btn, folder_count <= 1);

	if (filtered_count == 0) {
		lv_obj_set_hidden(grid_scroll, true);
		lv_obj_set_hidden(empty_box, false);
		return;
	}

	lv_obj_set_hidden(empty_box, true);
	lv_obj_set_hidden(grid_scroll, false);
	lv_obj_scroll_to_y(grid_scroll, 0, LV_ANIM_OFF);

	for (int f = 0; f < filtered_count; f++) {
		lv_obj_t *btn = lv_btn_create(grid_wrap);
		lv_obj_set_size(btn, tile_sz, tile_sz);
		lv_obj_add_style(btn, &theme_style_card, 0);
		lv_obj_add_style(btn, &theme_style_card_pressed, LV_STATE_PRESSED);
		lv_obj_set_style_radius(btn, 10, 0);
		lv_obj_set_style_border_width(btn, 0, 0);
		lv_obj_set_style_shadow_width(btn, 0, 0);
		lv_obj_set_style_pad_all(btn, 0, 0);
		lv_obj_set_style_clip_corner(btn, true, 0);
		lv_obj_set_scrollable(btn, false);
		lv_obj_set_event_bubble(btn, true);
		lv_obj_add_event_cb(btn, tile_clicked_cb, LV_EVENT_CLICKED, (void *)(intptr_t)f);

		lv_obj_t *img = lv_image_create(btn);
		lv_image_set_src(img, &icon_files_image);
		lv_obj_add_style(img, &theme_style_icon, 0);
		lv_obj_set_style_image_recolor_opa(img, LV_OPA_COVER, 0);
		lv_obj_set_style_image_opa(img, LV_OPA_40, 0);
		lv_obj_center(img);
		lv_obj_set_event_bubble(img, true);

		tile_btns[f] = btn;
		tile_imgs[f] = img;
		tile_obj_count++;
	}

	request_visible_thumbs();
}

static void folder_btn_cb(lv_event_t *e) {
	(void)e;
	if (tap_blocked() || folder_count <= 1)
		return;
	active_folder++;
	if (active_folder >= folder_count)
		active_folder = -1;
	rebuild_grid();
}

static bool gallery_back_stays(void) { return in_viewer; }

static bool gallery_back_guard(void) {
	if (!in_viewer)
		return false;
	viewer_close();
	return true;
}

static void screen_loaded_cb(lv_event_t *e) {
	(void)e;
	session_gen++;
	in_viewer = false;
	back_gesture_blocked(false);
	lv_obj_set_hidden(viewer_box, true);
	scan_all_photos();
	rebuild_grid();
}

static void screen_unloaded_cb(lv_event_t *e) {
	(void)e;
	session_gen++;
	in_viewer = false;
	v_dragging = false;
	back_gesture_blocked(false);
	back_btn_tint_on_screen(gallerypage_screen, false, lv_color_white());
	pthread_mutex_lock(&w_lock);
	viewer_job.pending = false;
	thumb_job.pending = false;
	pthread_mutex_unlock(&w_lock);
	viewer_drop_image();
	release_all_thumbs();
	lv_obj_clean(grid_wrap);
	tile_obj_count = 0;
	malloc_trim(0);
}

static void refresh_theme(void) {
	if (folder_btn) {
		lv_obj_set_style_bg_color(folder_btn, theme()->surface_pressed, 0);
	}
}

// ---------------------------------------------------------------------------
// Initialization
// ---------------------------------------------------------------------------

static lv_obj_t *make_dock_btn(lv_obj_t *parent, const char *txt, int op) {
	lv_obj_t *b = lv_btn_create(parent);
	lv_obj_set_size(b, 56, 44);
	lv_obj_set_style_bg_color(b, lv_color_white(), 0);
	lv_obj_set_style_bg_opa(b, LV_OPA_20, 0);
	lv_obj_set_style_radius(b, 12, 0);
	lv_obj_set_style_border_width(b, 0, 0);
	lv_obj_set_style_shadow_width(b, 0, 0);
	lv_obj_add_event_cb(b, viewer_dock_cb, LV_EVENT_CLICKED, (void *)(intptr_t)op);

	lv_obj_t *l = lv_label_create(b);
	lv_label_set_text(l, txt);
	lv_obj_set_style_text_color(l, lv_color_white(), 0);
	lv_obj_set_style_text_font(l, &font_ui_20_bold, 0);
	lv_obj_center(l);
	return b;
}

void gallerypage_init(gui_config_t *cfg) {
	g_cfg = cfg;
	gallerypage_screen = lv_obj_create(NULL);
	lv_obj_add_style(gallerypage_screen, &theme_style_screen, 0);
	lv_obj_t *title = settingsrow_title(gallerypage_screen, cfg, "gallery");
	settingsrow_title_corner_slots(title, cfg, 2);

	int pad = cfg->padding;
	int top = settingsrow_content_top(cfg);
	int usable_w = cfg->screen_width - 2 * pad;
	tile_sz = (usable_w - (GRID_COLS - 1) * GRID_GAP) / GRID_COLS;

	// Folder pill button in top-right header row
	folder_btn = lv_btn_create(gallerypage_screen);
	lv_obj_set_size(folder_btn, LV_SIZE_CONTENT, 36);
	lv_obj_set_style_max_width(folder_btn, 165, 0);
	lv_obj_set_style_bg_color(folder_btn, theme()->surface_pressed, 0);
	lv_obj_set_style_bg_opa(folder_btn, LV_OPA_COVER, 0);
	lv_obj_set_style_radius(folder_btn, LV_RADIUS_CIRCLE, 0);
	lv_obj_set_style_border_width(folder_btn, 0, 0);
	lv_obj_set_style_shadow_width(folder_btn, 0, 0);
	lv_obj_set_style_pad_hor(folder_btn, 12, 0);
	lv_obj_align(folder_btn, LV_ALIGN_TOP_RIGHT, -pad, pad + cfg->top_bar_height + 10);
	lv_obj_add_event_cb(folder_btn, folder_btn_cb, LV_EVENT_CLICKED, NULL);

	folder_lbl = lv_label_create(folder_btn);
	lv_label_set_long_mode(folder_lbl, LV_LABEL_LONG_DOT);
	lv_obj_set_style_max_width(folder_lbl, 140, 0);
	lv_obj_add_style(folder_lbl, &theme_style_text, 0);
	lv_obj_set_style_text_font(folder_lbl, &font_ui_16, 0);
	lv_obj_center(folder_lbl);

	// Grid scroller
	grid_scroll = lv_obj_create(gallerypage_screen);
	lv_obj_remove_style_all(grid_scroll);
	lv_obj_set_size(grid_scroll, cfg->screen_width, cfg->screen_height - top);
	lv_obj_align(grid_scroll, LV_ALIGN_TOP_LEFT, 0, top);
	lv_obj_set_style_pad_hor(grid_scroll, pad, 0);
	lv_obj_set_style_pad_bottom(grid_scroll, pad, 0);
	lv_obj_set_scroll_dir(grid_scroll, LV_DIR_VER);
	lv_obj_set_scrollbar_mode(grid_scroll, LV_SCROLLBAR_MODE_AUTO);
	lv_obj_set_event_bubble(grid_scroll, true);
	lv_obj_add_event_cb(grid_scroll, grid_scroll_cb, LV_EVENT_SCROLL, NULL);
	lv_obj_add_event_cb(grid_scroll, grid_scroll_cb, LV_EVENT_SCROLL_END, NULL);

	grid_wrap = lv_obj_create(grid_scroll);
	lv_obj_remove_style_all(grid_wrap);
	lv_obj_set_size(grid_wrap, usable_w, LV_SIZE_CONTENT);
	lv_obj_set_flex_flow(grid_wrap, LV_FLEX_FLOW_ROW_WRAP);
	lv_obj_set_style_pad_column(grid_wrap, GRID_GAP, 0);
	lv_obj_set_style_pad_row(grid_wrap, GRID_GAP, 0);
	lv_obj_set_scrollable(grid_wrap, false);
	lv_obj_set_event_bubble(grid_wrap, true);

	// Empty state
	empty_box = lv_obj_create(gallerypage_screen);
	lv_obj_set_width(empty_box, usable_w);
	lv_obj_set_height(empty_box, LV_SIZE_CONTENT);
	lv_obj_align(empty_box, LV_ALIGN_CENTER, 0, top / 2);
	lv_obj_add_style(empty_box, &theme_style_card, 0);
	lv_obj_set_style_radius(empty_box, 16, 0);
	lv_obj_set_style_border_width(empty_box, 0, 0);
	lv_obj_set_style_shadow_width(empty_box, 0, 0);
	lv_obj_set_style_pad_all(empty_box, 24, 0);
	lv_obj_set_style_pad_row(empty_box, 14, 0);
	lv_obj_set_flex_flow(empty_box, LV_FLEX_FLOW_COLUMN);
	lv_obj_set_flex_align(empty_box, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
	lv_obj_set_hidden(empty_box, true);

	lv_obj_t *eic = lv_image_create(empty_box);
	lv_image_set_src(eic, &icon_files_image);
	lv_obj_add_style(eic, &theme_style_icon, 0);

	empty_lbl = lv_label_create(empty_box);
	lv_obj_set_width(empty_lbl, lv_pct(100));
	lv_label_set_text(empty_lbl, tr("gallery_empty"));
	lv_label_set_long_mode(empty_lbl, LV_LABEL_LONG_WRAP);
	lv_obj_add_style(empty_lbl, &theme_style_text_dim, 0);
	lv_obj_set_style_text_font(empty_lbl, &font_ui_20, 0);
	lv_obj_set_style_text_align(empty_lbl, LV_TEXT_ALIGN_CENTER, 0);

	// Fullscreen Lightbox Overlay
	viewer_box = lv_obj_create(gallerypage_screen);
	lv_obj_remove_style_all(viewer_box);
	lv_obj_set_size(viewer_box, cfg->screen_width, cfg->screen_height);
	lv_obj_set_pos(viewer_box, 0, 0);
	lv_obj_set_style_bg_color(viewer_box, lv_color_hex(0x0D0D10), 0);
	lv_obj_set_style_bg_opa(viewer_box, LV_OPA_COVER, 0);
	lv_obj_set_scrollable(viewer_box, false);
	lv_obj_set_clickable(viewer_box, true);
	lv_obj_set_hidden(viewer_box, true);
	lv_obj_add_event_cb(viewer_box, viewer_touch_cb, LV_EVENT_PRESSED, NULL);
	lv_obj_add_event_cb(viewer_box, viewer_touch_cb, LV_EVENT_PRESSING, NULL);
	lv_obj_add_event_cb(viewer_box, viewer_touch_cb, LV_EVENT_RELEASED, NULL);
	lv_obj_add_event_cb(viewer_box, viewer_touch_cb, LV_EVENT_PRESS_LOST, NULL);

	viewer_img = lv_image_create(viewer_box);
	lv_obj_center(viewer_img);
	lv_obj_set_event_bubble(viewer_img, true);
	lv_obj_set_hidden(viewer_img, true);

	viewer_busy = spinner_create(viewer_box, &icon_loader_big);
	lv_obj_center(viewer_busy);
	lv_obj_set_hidden(viewer_busy, true);

	viewer_err = lv_label_create(viewer_box);
	lv_label_set_text(viewer_err, tr("files_image_unreadable"));
	lv_obj_set_style_text_color(viewer_err, lv_color_white(), 0);
	lv_obj_set_style_text_font(viewer_err, &font_ui_22, 0);
	lv_obj_center(viewer_err);
	lv_obj_set_hidden(viewer_err, true);

	// Lightbox top HUD bar (leaves left space for the global white back chevron)
	viewer_top_bar = lv_obj_create(viewer_box);
	lv_obj_remove_style_all(viewer_top_bar);
	lv_obj_set_size(viewer_top_bar, cfg->screen_width, 56);
	lv_obj_align(viewer_top_bar, LV_ALIGN_TOP_LEFT, 0, pad + cfg->top_bar_height);
	lv_obj_set_style_bg_color(viewer_top_bar, lv_color_black(), 0);
	lv_obj_set_style_bg_opa(viewer_top_bar, LV_OPA_50, 0);
	lv_obj_set_style_pad_left(viewer_top_bar, pad + 56 + 6, 0);
	lv_obj_set_style_pad_right(viewer_top_bar, pad, 0);
	lv_obj_set_flex_flow(viewer_top_bar, LV_FLEX_FLOW_ROW);
	lv_obj_set_flex_align(viewer_top_bar, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
	lv_obj_set_scrollable(viewer_top_bar, false);

	viewer_title_lbl = lv_label_create(viewer_top_bar);
	lv_obj_set_flex_grow(viewer_title_lbl, 1);
	lv_label_set_long_mode(viewer_title_lbl, LV_LABEL_LONG_DOT);
	lv_obj_set_style_text_color(viewer_title_lbl, lv_color_white(), 0);
	lv_obj_set_style_text_font(viewer_title_lbl, &font_ui_18, 0);

	// Lightbox bottom control dock
	viewer_dock = lv_obj_create(viewer_box);
	lv_obj_remove_style_all(viewer_dock);
	lv_obj_set_size(viewer_dock, usable_w, 60);
	lv_obj_align(viewer_dock, LV_ALIGN_BOTTOM_MID, 0, -pad);
	lv_obj_set_style_bg_color(viewer_dock, lv_color_black(), 0);
	lv_obj_set_style_bg_opa(viewer_dock, LV_OPA_70, 0);
	lv_obj_set_style_radius(viewer_dock, 16, 0);
	lv_obj_set_style_pad_hor(viewer_dock, 10, 0);
	lv_obj_set_flex_flow(viewer_dock, LV_FLEX_FLOW_ROW);
	lv_obj_set_flex_align(viewer_dock, LV_FLEX_ALIGN_SPACE_BETWEEN, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
	lv_obj_set_scrollable(viewer_dock, false);

	make_dock_btn(viewer_dock, "◀", 0);
	make_dock_btn(viewer_dock, "−", 1);

	viewer_zoom_lbl = lv_label_create(viewer_dock);
	lv_obj_set_style_text_color(viewer_zoom_lbl, lv_color_white(), 0);
	lv_obj_set_style_text_font(viewer_zoom_lbl, &font_ui_18, 0);

	make_dock_btn(viewer_dock, "+", 2);
	make_dock_btn(viewer_dock, "↻", 3);
	make_dock_btn(viewer_dock, "▶", 4);

	theme_register_refresh(refresh_theme);
	switcher_set_back_guard(gallerypage_screen, gallery_back_guard);
	switcher_set_back_guard_peek(gallerypage_screen, gallery_back_stays);
	lv_obj_add_event_cb(gallerypage_screen, screen_loaded_cb, LV_EVENT_SCREEN_LOADED, NULL);
	lv_obj_add_event_cb(gallerypage_screen, screen_unloaded_cb, LV_EVENT_SCREEN_UNLOADED, NULL);
	switcher_attach_back_gesture(gallerypage_screen);
	switcher_attach_back_gesture(grid_scroll);
	player_sheet_attach_drag(gallerypage_screen, true);
}
