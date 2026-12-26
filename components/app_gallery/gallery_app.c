/*
 * Gallery: a grid of small pictures; tap one to see it full screen, swipe for the next one.
 * Shows photos (.jpg/.jpeg) and animations (.gif).
 *
 * Prefers MicroSD (/sdcard/anna/gallery) under an SD I/O lease when mounted and non-empty,
 * otherwise falls back to internal LittleFS (/assets). Both JPGs and GIFs are loaded into
 * PSRAM before decoding so LVGL never holds open SD handles across eject.
 *
 * The small pictures are decoded one by one by a background task while the grid can be used.
 */
#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "bsp/esp-bsp.h"
#include "app_registry.h"
#include "services/sd_svc.h"
#include "services/storage.h"
#include "ui/motion.h"
#include "ui/ui_common.h"
#include "src/libs/tjpgd/tjpgd.h"
#include "src/misc/cache/instance/lv_image_cache.h"

static const char *TAG = "gallery";

#define GALLERY_MAX_FILES       32
#define GALLERY_NAME_LEN        40
#define GALLERY_SD_DIR          SD_SVC_ROOT_DIR "/gallery"
#define GALLERY_PATH_LEN        96
#define GALLERY_MAX_JPG_BYTES   (2 * 1024 * 1024)
#define GALLERY_MAX_GIF_BYTES   (4 * 1024 * 1024)

#define THUMB               146
// lv_image_set_src() alone needs 4 KB: LVGL asks its JPEG decoder, which has a big buffer on the stack
#define THUMB_TASK_STACK    10240
#define TJPGD_POOL          4096

// Shared with the background task; changed with the display lock held, freed by whoever is done last
typedef struct {
    volatile bool cancel;
    bool finished;
    bool from_sd;
    int count;
    char dir[48];
    char (*names)[GALLERY_NAME_LEN];
    lv_obj_t **cells;
    lv_image_dsc_t *images;
} thumbs_t;

static struct {
    lv_obj_t *root;
    thumbs_t *thumbs;
    char base_dir[48];
    bool from_sd;
    char names[GALLERY_MAX_FILES][GALLERY_NAME_LEN];
    int count;
    int index;
    lv_obj_t *view;         // full-screen picture; NULL while the grid is shown
    lv_obj_t *picture;      // current lv_image or lv_gif
    lv_obj_t *caption;
    uint8_t *img_data;      // PSRAM copy of the current JPG or GIF
    lv_image_dsc_t img_dsc;
} g;

static bool has_ext(const char *name, const char *ext)
{
    size_t n = strlen(name), e = strlen(ext);
    return n > e && strcasecmp(name + n - e, ext) == 0;
}

static int name_cmp(const void *a, const void *b)
{
    return strcmp(a, b);
}

static int scan_dir(const char *path, bool use_sd_lease)
{
    if (use_sd_lease && !sd_svc_io_begin()) {
        return 0;
    }
    int found = 0;
    DIR *dir = opendir(path);
    if (dir) {
        struct dirent *ent;
        while ((ent = readdir(dir)) != NULL && found < GALLERY_MAX_FILES) {
            if ((has_ext(ent->d_name, ".jpg") || has_ext(ent->d_name, ".jpeg") || has_ext(ent->d_name, ".gif"))
                    && strlen(ent->d_name) < GALLERY_NAME_LEN) {
                strcpy(g.names[found++], ent->d_name);
            }
        }
        closedir(dir);
    }
    if (use_sd_lease) {
        sd_svc_io_end();
    }
    return found;
}

static void scan_files(void)
{
    g.count = 0;
    g.from_sd = false;
    strlcpy(g.base_dir, STORAGE_ASSETS_PATH, sizeof(g.base_dir));

    // Prefer MicroSD (/sdcard/anna/gallery) when mounted and non-empty; fall back to /assets
    if (sd_svc_is_mounted()) {
        int n = scan_dir(GALLERY_SD_DIR, true);
        if (n > 0) {
            g.count = n;
            g.from_sd = true;
            strlcpy(g.base_dir, GALLERY_SD_DIR, sizeof(g.base_dir));
        }
    }
    if (g.count == 0) {
        g.count = scan_dir(STORAGE_ASSETS_PATH, false);
    }
    if (g.count > 0) {
        qsort(g.names, g.count, GALLERY_NAME_LEN, name_cmp);
    }
    ESP_LOGI(TAG, "%d file(s) in %s", g.count, g.base_dir);
}

static void free_picture(void)
{
    if (g.picture) {
        lv_obj_delete(g.picture);   // delete the widget before dropping cache and freeing backing data
        g.picture = NULL;
    }
    if (g.img_data) {
        lv_image_cache_drop(&g.img_dsc);
        free(g.img_data);
        g.img_data = NULL;
    }
    memset(&g.img_dsc, 0, sizeof(g.img_dsc));
}

// Extract width and height from JPEG SOF marker so LVGL's MEMFS TJPGD decoder gets real dimensions
static bool parse_jpg_dimensions(const uint8_t *buf, size_t len, uint16_t *w, uint16_t *h)
{
    if (!buf || len < 4 || buf[0] != 0xFF || buf[1] != 0xD8) {
        return false;
    }
    size_t i = 2;
    while (i + 1 < len) {
        if (buf[i] != 0xFF) {
            i++;
            continue;
        }
        while (i < len && buf[i] == 0xFF) {
            i++;
        }
        if (i >= len) {
            break;
        }
        uint8_t marker = buf[i++];
        if (marker == 0x00 || marker == 0x01 || (marker >= 0xD0 && marker <= 0xD8)) {
            continue;   // standalone marker without length
        }
        if (marker == 0xD9 || marker == 0xDA) {
            break;      // EOI or Start of Scan
        }
        if (i + 2 > len) {
            break;
        }
        uint16_t seg_len = ((uint16_t)buf[i] << 8) | buf[i + 1];
        if (seg_len < 2 || i + seg_len > len) {
            break;
        }
        bool is_sof = (marker >= 0xC0 && marker <= 0xCF && marker != 0xC4 && marker != 0xC8 && marker != 0xCC);
        if (is_sof && seg_len >= 7) {
            uint16_t jh = ((uint16_t)buf[i + 3] << 8) | buf[i + 4];
            uint16_t jw = ((uint16_t)buf[i + 5] << 8) | buf[i + 6];
            if (jw > 0 && jh > 0) {
                *w = jw;
                *h = jh;
                return true;
            }
            return false;
        }
        i += seg_len;
    }
    return false;
}

// Read a whole file into PSRAM (with size cap and SD lease when reading from MicroSD)
static uint8_t *load_file(const char *path, bool use_sd_lease, size_t max_bytes, size_t *size)
{
    if (use_sd_lease && !sd_svc_io_begin()) {
        *size = 0;
        return NULL;
    }
    FILE *f = fopen(path, "rb");
    uint8_t *buf = NULL;
    long len = 0;
    if (f) {
        fseek(f, 0, SEEK_END);
        len = ftell(f);
        fseek(f, 0, SEEK_SET);
        if (len > 0 && (size_t)len <= max_bytes) {
            buf = heap_caps_malloc((size_t)len, MALLOC_CAP_SPIRAM);
            if (buf && fread(buf, 1, (size_t)len, f) != (size_t)len) {
                free(buf);
                buf = NULL;
            }
        } else if (len > (long)max_bytes) {
            ESP_LOGW(TAG, "%s too large (%ld > %u bytes)", path, len, (unsigned)max_bytes);
        }
        fclose(f);
    }
    if (use_sd_lease) {
        sd_svc_io_end();
    }
    *size = buf ? (size_t)len : 0;
    return buf;
}

static lv_obj_t *gif_create(const char *name)
{
    char path[GALLERY_PATH_LEN];
    snprintf(path, sizeof(path), "%s/%.*s", g.base_dir, GALLERY_NAME_LEN - 1, name);

    size_t size;
    g.img_data = load_file(path, g.from_sd, GALLERY_MAX_GIF_BYTES, &size);
    if (!g.img_data) {
        ESP_LOGE(TAG, "cannot load %s", path);
        return NULL;
    }
    g.img_dsc = (lv_image_dsc_t) {
        .header = { .magic = LV_IMAGE_HEADER_MAGIC, .cf = LV_COLOR_FORMAT_RAW },
        .data = g.img_data,
        .data_size = size,
    };
    lv_obj_t *gif = lv_gif_create(g.view);
    lv_gif_set_color_format(gif, LV_COLOR_FORMAT_RGB565);
    lv_gif_set_src(gif, &g.img_dsc);
    return gif;
}

static lv_obj_t *jpg_create(const char *name)
{
    char path[GALLERY_PATH_LEN];
    snprintf(path, sizeof(path), "%s/%.*s", g.base_dir, GALLERY_NAME_LEN - 1, name);

    // Load into PSRAM under an SD lease (if on SD) so LVGL never holds open handles across eject,
    // and use the same memory-backed MEMFS path for /assets so both sources behave identically.
    size_t size = 0;
    g.img_data = load_file(path, g.from_sd, GALLERY_MAX_JPG_BYTES, &size);
    if (!g.img_data) {
        ESP_LOGE(TAG, "cannot load %s", path);
        return NULL;
    }
    uint16_t w = 0, h = 0;
    if (!parse_jpg_dimensions(g.img_data, size, &w, &h)) {
        ESP_LOGE(TAG, "invalid JPG header in %s", path);
        free(g.img_data);
        g.img_data = NULL;
        return NULL;
    }
    g.img_dsc = (lv_image_dsc_t) {
        .header = {
            .magic = LV_IMAGE_HEADER_MAGIC,
            .cf = LV_COLOR_FORMAT_RAW,
            .w = w,
            .h = h,
            .stride = (uint32_t)w * 3,
        },
        .data = g.img_data,
        .data_size = size,
    };
    lv_image_cache_drop(&g.img_dsc);
    lv_obj_t *img = lv_image_create(g.view);
    lv_image_set_src(img, &g.img_dsc);
    return img;
}

static void show(int index)
{
    if (g.count == 0) {
        return;
    }
    g.index = (index + g.count) % g.count;     // wrap around both ways
    const char *name = g.names[g.index];

    free_picture();
    g.picture = has_ext(name, ".gif") ? gif_create(name) : jpg_create(name);
    if (g.picture) {
        lv_obj_remove_flag(g.picture, LV_OBJ_FLAG_CLICKABLE);  // let swipes reach the view
        lv_obj_center(g.picture);
        lv_obj_move_to_index(g.picture, 0);     // the caption stays on top
    }
    lv_label_set_text_fmt(g.caption, "%d / %d   %s", g.index + 1, g.count, name);
}

static void view_gesture(lv_event_t *e)
{
    lv_dir_t dir = lv_indev_get_gesture_dir(lv_indev_active());
    if (dir == LV_DIR_LEFT) {
        show(g.index + 1);
    } else if (dir == LV_DIR_RIGHT) {
        show(g.index - 1);
    }
}

/* ---------- small pictures ---------- */

typedef struct {
    const uint8_t *data;
    size_t size, pos;
    uint16_t *out;          // THUMB x THUMB
    int side, left, top;    // square in the middle of the photo
} thumb_job_t;

static size_t thumb_read(JDEC *jd, uint8_t *buf, size_t len)
{
    thumb_job_t *j = jd->device;
    len = LV_MIN(len, j->size - j->pos);
    if (buf) {
        memcpy(buf, j->data + j->pos, len);
    }
    j->pos += len;
    return len;
}

// First output pixel whose source position is not before `src`
static int first_pixel(int src, int side)
{
    int p = src <= 0 ? 0 : (src * THUMB + side - 1) / side;
    return LV_MIN(p, THUMB);
}

static int thumb_block(JDEC *jd, void *bitmap, JRECT *rect)
{
    thumb_job_t *j = jd->device;
    int w = rect->right - rect->left + 1;
    int x0 = first_pixel(rect->left - j->left, j->side), x1 = first_pixel(rect->right + 1 - j->left, j->side);
    int y0 = first_pixel(rect->top - j->top, j->side), y1 = first_pixel(rect->bottom + 1 - j->top, j->side);
    for (int y = y0; y < y1; y++) {
        int sy = j->top + y * j->side / THUMB - rect->top;
        for (int x = x0; x < x1; x++) {
            int sx = j->left + x * j->side / THUMB - rect->left;
            const uint8_t *p = (const uint8_t *)bitmap + (sy * w + sx) * 3;     // B, G, R
            j->out[y * THUMB + x] = lv_color_to_u16(lv_color_make(p[2], p[1], p[0]));
        }
    }
    return 1;
}

static uint16_t *thumb_decode(const char *path, bool from_sd)
{
    size_t size;
    uint8_t *data = load_file(path, from_sd, GALLERY_MAX_JPG_BYTES, &size);
    uint16_t *out = heap_caps_calloc(THUMB * THUMB, 2, MALLOC_CAP_SPIRAM);
    void *pool = heap_caps_malloc(TJPGD_POOL, MALLOC_CAP_SPIRAM);
    bool ok = false;
    if (data && out && pool) {
        JDEC jd;
        thumb_job_t job = { .data = data, .size = size, .out = out };
        if (jd_prepare(&jd, thumb_read, pool, TJPGD_POOL, &job) == JDR_OK) {
            job.side = LV_MIN(jd.width, jd.height);
            job.left = (jd.width - job.side) / 2;
            job.top = (jd.height - job.side) / 2;
            ok = jd_decomp(&jd, thumb_block, 0) == JDR_OK;
        }
    }
    free(data);
    free(pool);
    if (!ok) {
        ESP_LOGW(TAG, "no small picture for %s", path);
        free(out);
        out = NULL;
    }
    return out;
}

static void thumbs_free(thumbs_t *t)
{
    for (int i = 0; i < t->count; i++) {
        free((void *)t->images[i].data);
    }
    free(t->images);
    free(t->cells);
    free(t->names);
    free(t);
}

static void thumbs_task(void *arg)
{
    thumbs_t *t = arg;
    for (int i = 0; i < t->count && !t->cancel; i++) {
        if (has_ext(t->names[i], ".gif")) {
            continue;
        }
        char path[GALLERY_PATH_LEN];
        snprintf(path, sizeof(path), "%s/%.*s", t->dir, GALLERY_NAME_LEN - 1, t->names[i]);
        uint16_t *px = thumb_decode(path, t->from_sd);
        bsp_display_lock(0);
        if (px && !t->cancel) {
            t->images[i] = (lv_image_dsc_t) {
                .header = { .magic = LV_IMAGE_HEADER_MAGIC, .cf = LV_COLOR_FORMAT_RGB565,
                            .w = THUMB, .h = THUMB, .stride = THUMB * 2 },
                .data_size = THUMB * THUMB * 2,
                .data = (const uint8_t *)px,
            };
            lv_obj_clean(t->cells[i]);
            lv_obj_t *img = lv_image_create(t->cells[i]);
            lv_image_set_src(img, &t->images[i]);
        } else {
            free(px);
        }
        bsp_display_unlock();
        vTaskDelay(1);
    }
    bsp_display_lock(0);
    t->finished = true;
    if (t->cancel) {
        thumbs_free(t);
    }
    bsp_display_unlock();
    vTaskDelete(NULL);
}

/* ---------- full screen ---------- */

static void view_open(lv_event_t *e)
{
    int index = (int)(intptr_t)lv_event_get_user_data(e);
    lv_area_t cell;
    lv_obj_get_coords(lv_event_get_target_obj(e), &cell);
    motion_reveal_begin();
    g.view = lv_obj_create(lv_obj_get_screen(g.root));
    lv_obj_remove_style_all(g.view);
    lv_obj_set_size(g.view, UI_SCREEN_W, UI_SCREEN_H - UI_STATUSBAR_H);
    lv_obj_set_pos(g.view, 0, UI_STATUSBAR_H);
    lv_obj_set_style_bg_color(g.view, lv_color_black(), 0);
    lv_obj_set_style_bg_opa(g.view, LV_OPA_COVER, 0);
    lv_obj_remove_flag(g.view, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_remove_flag(g.view, LV_OBJ_FLAG_GESTURE_BUBBLE);
    lv_obj_add_event_cb(g.view, view_gesture, LV_EVENT_GESTURE, NULL);

    g.caption = lv_label_create(g.view);
    lv_obj_set_style_text_font(g.caption, &ui_font_14, 0);
    lv_obj_set_style_text_color(g.caption, lv_color_white(), 0);
    lv_obj_set_style_bg_color(g.caption, lv_color_black(), 0);
    lv_obj_set_style_bg_opa(g.caption, LV_OPA_60, 0);
    lv_obj_set_style_pad_hor(g.caption, 12, 0);
    lv_obj_set_style_pad_ver(g.caption, 5, 0);
    lv_obj_set_style_radius(g.caption, 13, 0);
    lv_obj_align(g.caption, LV_ALIGN_BOTTOM_MID, 0, -18);
    show(index);
    motion_reveal_grow(&cell);
}

/* ---------- grid ---------- */

static lv_obj_t *cell_create(lv_obj_t *grid, int index)
{
    lv_obj_t *cell = lv_obj_create(grid);
    lv_obj_remove_style_all(cell);
    lv_obj_set_size(cell, THUMB, THUMB);
    lv_obj_set_style_bg_color(cell, lv_color_hex(UI_COLOR_TRACK), 0);
    lv_obj_set_style_bg_opa(cell, LV_OPA_COVER, 0);
    lv_obj_remove_flag(cell, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_event_cb(cell, view_open, LV_EVENT_CLICKED, (void *)(intptr_t)index);

    lv_obj_t *icon = lv_label_create(cell);
    lv_label_set_text(icon, has_ext(g.names[index], ".gif") ? LV_SYMBOL_PLAY : LV_SYMBOL_IMAGE);
    lv_obj_set_style_text_font(icon, &ui_font_48, 0);
    lv_obj_set_style_text_color(icon, lv_color_hex(ui_palette()->icon_off), 0);
    lv_obj_align(icon, LV_ALIGN_CENTER, 0, -8);
    lv_obj_t *name = lv_label_create(cell);
    lv_label_set_text(name, g.names[index]);
    lv_label_set_long_mode(name, LV_LABEL_LONG_MODE_DOTS);
    lv_obj_set_style_text_font(name, &ui_font_14, 0);
    lv_obj_set_style_text_align(name, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_size(name, THUMB - 12, lv_font_get_line_height(&ui_font_14));
    lv_obj_align(name, LV_ALIGN_BOTTOM_MID, 0, -8);
    return cell;
}

static void grid_fill(lv_obj_t *grid)
{
    thumbs_t *t = calloc(1, sizeof(*t));
    lv_obj_t **cells = calloc(g.count, sizeof(*cells));
    lv_image_dsc_t *images = calloc(g.count, sizeof(*images));
    char (*names)[GALLERY_NAME_LEN] = malloc(g.count * GALLERY_NAME_LEN);
    for (int i = 0; i < g.count; i++) {
        lv_obj_t *cell = cell_create(grid, i);
        if (cells) {
            cells[i] = cell;
        }
    }
    if (!t || !cells || !images || !names) {
        free(t);
        free(cells);
        free(images);
        free(names);
        ESP_LOGE(TAG, "no memory for the small pictures");
        return;
    }
    memcpy(names, g.names, g.count * GALLERY_NAME_LEN);
    *t = (thumbs_t) { .from_sd = g.from_sd, .count = g.count, .names = names, .cells = cells, .images = images };
    strlcpy(t->dir, g.base_dir, sizeof(t->dir));
    if (xTaskCreate(thumbs_task, "thumbs", THUMB_TASK_STACK, t, 1, NULL) != pdPASS) {
        ESP_LOGE(TAG, "cannot start the thumbnail task");
        t->finished = true;
    }
    g.thumbs = t;
}

static void gallery_create(lv_obj_t *parent)
{
    memset(&g, 0, sizeof(g));
    g.root = parent;
    lv_obj_set_style_pad_all(parent, 0, 0);
    lv_obj_set_flex_flow(parent, LV_FLEX_FLOW_COLUMN);
    lv_obj_remove_flag(parent, LV_OBJ_FLAG_SCROLLABLE);

    scan_files();
    if (g.count == 0) {
        lv_obj_t *lbl = lv_label_create(parent);
        lv_label_set_text(lbl, "No photos yet.\nPut JPG or GIF files in\nanna/gallery on a FAT32 MicroSD card.");
        lv_obj_set_width(lbl, lv_pct(100));
        lv_obj_set_style_pad_top(lbl, 130, 0);
        lv_obj_set_style_text_align(lbl, LV_TEXT_ALIGN_CENTER, 0);
        return;
    }
    lv_obj_t *grid = motion_scroller_create(parent);
    lv_obj_set_flex_flow(grid, LV_FLEX_FLOW_ROW_WRAP);
    lv_obj_set_style_pad_hor(grid, 15, 0);
    lv_obj_set_style_pad_bottom(grid, 24, 0);
    lv_obj_set_style_pad_row(grid, 6, 0);
    lv_obj_set_style_pad_column(grid, 6, 0);
    grid_fill(grid);
}

static void gallery_destroy(void)
{
    free_picture();
    lv_obj_clean(g.root);       // before the pictures in it are freed
    thumbs_t *t = g.thumbs;
    g.thumbs = NULL;
    if (t) {
        t->cancel = true;       // the task frees it if it is still working
        if (t->finished) {
            thumbs_free(t);
        }
    }
}

static bool gallery_back(void)
{
    if (!g.view) {
        return false;
    }
    motion_reveal_begin();
    free_picture();
    lv_obj_delete(g.view);
    g.view = NULL;
    motion_reveal_side(false);
    return true;
}

HUB_APP_ICON(app_icon, gallery);

static const app_desc_t gallery_app = {
    .name = "Gallery",
    .icon = LV_SYMBOL_IMAGE,
    .icon_img = &app_icon,
    .color = 0xB8643C,
    .order = 30,
    .create = gallery_create,
    .destroy = gallery_destroy,
    .on_back = gallery_back,
};
HUB_REGISTER_APP(gallery_app);
