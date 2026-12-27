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

#define GALLERY_MAX_FILES       64
#define GALLERY_NAME_LEN        128
#define GALLERY_SD_DIR          SD_SVC_ROOT_DIR "/gallery"
#define GALLERY_PATH_LEN        192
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
    char (*names)[GALLERY_NAME_LEN];    // PSRAM-allocated while app is open
    int count;
    int index;
    lv_obj_t *view;         // full-screen picture; NULL while the grid is shown
    lv_obj_t *picture;      // current lv_image or lv_gif
    lv_obj_t *caption;
    uint8_t *img_data;      // PSRAM copy of the current JPG or GIF
    lv_image_dsc_t img_dsc;
    const char *last_err;
} g;

static bool restore_view;
static int restore_index;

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
    if (!g.names) {
        return;
    }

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

// Read a whole file into PSRAM (with size cap and SD lease when reading from MicroSD)
static uint8_t *load_file(const char *path, bool use_sd_lease, size_t max_bytes, size_t *size)
{
    g.last_err = NULL;
    if (use_sd_lease && !sd_svc_io_begin()) {
        g.last_err = "MicroSD card was removed";
        *size = 0;
        return NULL;
    }
    FILE *f = fopen(path, "rb");
    uint8_t *buf = NULL;
    long len = 0;
    if (!f) {
        g.last_err = use_sd_lease && !sd_svc_is_mounted() ? "MicroSD card was removed" : "File cannot be read";
    } else {
        fseek(f, 0, SEEK_END);
        len = ftell(f);
        fseek(f, 0, SEEK_SET);
        if (len <= 0) {
            g.last_err = "File is empty or unreadable";
        } else if ((size_t)len > max_bytes) {
            g.last_err = "File is too large";
            ESP_LOGW(TAG, "%s too large (%ld > %u bytes)", path, len, (unsigned)max_bytes);
        } else {
            buf = heap_caps_malloc((size_t)len, MALLOC_CAP_SPIRAM);
            if (!buf) {
                g.last_err = "Not enough memory";
            } else if (fread(buf, 1, (size_t)len, f) != (size_t)len) {
                free(buf);
                buf = NULL;
                g.last_err = "File cannot be read";
            }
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

typedef struct {
    const uint8_t *data;
    size_t size, pos;
    uint16_t *out;
    int out_w, out_h;
    int src_w, src_h;
} full_job_t;

static size_t full_read(JDEC *jd, uint8_t *buf, size_t len)
{
    full_job_t *j = jd->device;
    len = LV_MIN(len, j->size - j->pos);
    if (buf) {
        memcpy(buf, j->data + j->pos, len);
    }
    j->pos += len;
    return len;
}

static int full_block(JDEC *jd, void *bitmap, JRECT *rect)
{
    full_job_t *j = jd->device;
    int bw = rect->right - rect->left + 1;
    // Direct 1:1 copy when decoded dimensions already fit the screen
    if (j->src_w == j->out_w && j->src_h == j->out_h) {
        for (int y = rect->top; y <= rect->bottom && y < j->out_h; y++) {
            const uint8_t *src = (const uint8_t *)bitmap + (y - rect->top) * bw * 3;
            uint16_t *dst = j->out + y * j->out_w + rect->left;
            int xmax = LV_MIN(rect->right, j->out_w - 1);
            for (int x = rect->left; x <= xmax; x++, src += 3) {
                *dst++ = (uint16_t)(((src[2] & 0xF8) << 8) | ((src[1] & 0xFC) << 3) | (src[0] >> 3));
            }
        }
        return 1;
    }
    // Nearest-neighbor fit when still slightly larger than 480x448
    int y0 = rect->top * j->out_h / j->src_h;
    int y1 = LV_MIN(j->out_h, ((rect->bottom + 1) * j->out_h + j->src_h - 1) / j->src_h);
    int x0 = rect->left * j->out_w / j->src_w;
    int x1 = LV_MIN(j->out_w, ((rect->right + 1) * j->out_w + j->src_w - 1) / j->src_w);
    for (int y = y0; y < y1; y++) {
        int sy = y * j->src_h / j->out_h - rect->top;
        if (sy < 0 || sy > rect->bottom - rect->top) continue;
        uint16_t *dst = j->out + y * j->out_w + x0;
        for (int x = x0; x < x1; x++) {
            int sx = x * j->src_w / j->out_w - rect->left;
            if (sx < 0 || sx >= bw) { dst++; continue; }
            const uint8_t *p = (const uint8_t *)bitmap + (sy * bw + sx) * 3;
            *dst++ = (uint16_t)(((p[2] & 0xF8) << 8) | ((p[1] & 0xFC) << 3) | (p[0] >> 3));
        }
    }
    return 1;
}

static lv_obj_t *jpg_create(const char *name)
{
    char path[GALLERY_PATH_LEN];
    snprintf(path, sizeof(path), "%s/%.*s", g.base_dir, GALLERY_NAME_LEN - 1, name);

    // Pre-decode ONCE into RGB565 in PSRAM so animations & redraws run at 60 fps with zero re-decode
    size_t size = 0;
    uint8_t *raw = load_file(path, g.from_sd, GALLERY_MAX_JPG_BYTES, &size);
    void *pool = heap_caps_malloc(TJPGD_POOL, MALLOC_CAP_SPIRAM);
    if (!raw || !pool) {
        free(raw);
        free(pool);
        ESP_LOGE(TAG, "cannot load %s", path);
        return NULL;
    }

    JDEC jd;
    full_job_t job = { .data = raw, .size = size };
    uint16_t *px = NULL;
    bool ok = false;
    if (jd_prepare(&jd, full_read, pool, TJPGD_POOL, &job) == JDR_OK) {
        uint8_t scale = 0;
#if JD_USE_SCALE
        while (scale < 3 && (jd.width >> (scale + 1)) >= UI_SCREEN_W &&
               (jd.height >> (scale + 1)) >= (UI_SCREEN_H - UI_STATUSBAR_H)) {
            scale++;
        }
#endif
        int sw = jd.width >> scale;
        int sh = jd.height >> scale;
        int max_w = UI_SCREEN_W;
        int max_h = UI_SCREEN_H - UI_STATUSBAR_H;
        int ow = sw, oh = sh;
        if (ow > max_w) {
            oh = oh * max_w / ow;
            ow = max_w;
        }
        if (oh > max_h) {
            ow = ow * max_h / oh;
            oh = max_h;
        }
        if (ow > 0 && oh > 0) {
            px = heap_caps_malloc((size_t)ow * (size_t)oh * 2, MALLOC_CAP_SPIRAM);
            if (px) {
                job.out = px;
                job.out_w = ow;
                job.out_h = oh;
                job.src_w = sw;
                job.src_h = sh;
                ok = (jd_decomp(&jd, full_block, scale) == JDR_OK);
            }
        }
    }
    free(raw);
    free(pool);
    if (!ok || !px) {
        free(px);
        if (!g.last_err) {
            g.last_err = "Format not supported";
        }
        ESP_LOGE(TAG, "cannot decode %s", path);
        return NULL;
    }

    g.img_data = (uint8_t *)px;
    g.img_dsc = (lv_image_dsc_t) {
        .header = {
            .magic = LV_IMAGE_HEADER_MAGIC,
            .cf = LV_COLOR_FORMAT_RGB565,
            .w = (uint32_t)job.out_w,
            .h = (uint32_t)job.out_h,
            .stride = (uint32_t)job.out_w * 2,
        },
        .data = g.img_data,
        .data_size = (size_t)job.out_w * (size_t)job.out_h * 2,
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
    g.last_err = NULL;
    g.picture = has_ext(name, ".gif") ? gif_create(name) : jpg_create(name);
    if (g.picture) {
        lv_obj_remove_flag(g.picture, LV_OBJ_FLAG_CLICKABLE);  // let swipes reach the view
        lv_obj_center(g.picture);
        lv_obj_move_to_index(g.picture, 0);     // the caption stays on top
    } else {
        lv_obj_t *box = lv_obj_create(g.view);
        lv_obj_remove_style_all(box);
        lv_obj_set_size(box, UI_SCREEN_W - 64, LV_SIZE_CONTENT);
        lv_obj_set_flex_flow(box, LV_FLEX_FLOW_COLUMN);
        lv_obj_set_flex_align(box, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
        lv_obj_set_style_pad_row(box, 10, 0);
        lv_obj_remove_flag(box, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_center(box);
        lv_obj_t *ic = lv_label_create(box);
        lv_label_set_text(ic, LV_SYMBOL_WARNING);
        lv_obj_set_style_text_font(ic, &ui_font_48, 0);
        lv_obj_set_style_text_color(ic, lv_color_hex(0xD89B3C), 0);
        lv_obj_t *t = lv_label_create(box);
        lv_label_set_text(t, "This picture cannot be opened");
        lv_obj_set_style_text_font(t, &ui_font_20, 0);
        lv_obj_set_style_text_color(t, lv_color_white(), 0);
        lv_obj_set_style_text_align(t, LV_TEXT_ALIGN_CENTER, 0);
        lv_obj_t *r = lv_label_create(box);
        lv_label_set_text(r, g.last_err ? g.last_err : "File cannot be read");
        lv_obj_set_style_text_font(r, &ui_font_16, 0);
        lv_obj_set_style_text_color(r, lv_color_hex(0xB4C7D0), 0);
        lv_obj_set_style_text_align(r, LV_TEXT_ALIGN_CENTER, 0);
        lv_obj_move_to_index(box, 0);
        g.picture = box;
    }
    lv_label_set_text_fmt(g.caption, "%d / %d   %s", g.index + 1, g.count, name);
}

static lv_point_t swipe_start;
static bool swipe_armed;

static void view_swipe_event(lv_event_t *e)
{
    lv_event_code_t code = lv_event_get_code(e);
    lv_indev_t *indev = lv_indev_active();
    if (!indev) {
        return;
    }
    lv_point_t p;
    lv_indev_get_point(indev, &p);
    if (code == LV_EVENT_PRESSED) {
        swipe_start = p;
        swipe_armed = (p.x >= 28 && p.x <= UI_SCREEN_W - 28);   // leave edges for system back
    } else if (code == LV_EVENT_PRESSING && swipe_armed) {
        int dx = p.x - swipe_start.x;
        int dy = p.y - swipe_start.y;
        if (LV_ABS(dx) >= 44 && LV_ABS(dx) > LV_ABS(dy)) {
            swipe_armed = false;
            lv_indev_wait_release(indev);
            show(dx < 0 ? g.index + 1 : g.index - 1);
        }
    } else if (code == LV_EVENT_RELEASED || code == LV_EVENT_PRESS_LOST) {
        swipe_armed = false;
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
            uint8_t scale = 0;
#if JD_USE_SCALE
            while (scale < 3 && (jd.width >> (scale + 1)) >= THUMB && (jd.height >> (scale + 1)) >= THUMB) {
                scale++;
            }
#endif
            int sw = jd.width >> scale;
            int sh = jd.height >> scale;
            job.side = LV_MIN(sw, sh);
            job.left = (sw - job.side) / 2;
            job.top = (sh - job.side) / 2;
            ok = jd_decomp(&jd, thumb_block, scale) == JDR_OK;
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
        if (t->images[i].data) {
            lv_image_cache_drop(&t->images[i]);
            free((void *)t->images[i].data);
        }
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
    lv_obj_add_flag(g.view, UI_FLAG_ALLOW_DRAG);
    lv_obj_add_event_cb(g.view, view_swipe_event, LV_EVENT_PRESSED, NULL);
    lv_obj_add_event_cb(g.view, view_swipe_event, LV_EVENT_PRESSING, NULL);
    lv_obj_add_event_cb(g.view, view_swipe_event, LV_EVENT_RELEASED, NULL);
    lv_obj_add_event_cb(g.view, view_swipe_event, LV_EVENT_PRESS_LOST, NULL);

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
    lv_obj_add_event_cb(cell, view_open, LV_EVENT_SHORT_CLICKED, (void *)(intptr_t)index);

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
    thumbs_t *t = heap_caps_calloc(1, sizeof(*t), MALLOC_CAP_SPIRAM);
    lv_obj_t **cells = heap_caps_calloc(g.count, sizeof(*cells), MALLOC_CAP_SPIRAM);
    lv_image_dsc_t *images = heap_caps_calloc(g.count, sizeof(*images), MALLOC_CAP_SPIRAM);
    char (*names)[GALLERY_NAME_LEN] = heap_caps_malloc((size_t)g.count * GALLERY_NAME_LEN, MALLOC_CAP_SPIRAM);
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
    if (xTaskCreate(thumbs_task, "thumbs", THUMB_TASK_STACK, t, 2, NULL) != pdPASS) {
        ESP_LOGE(TAG, "cannot start the thumbnail task");
        t->finished = true;
    }
    g.thumbs = t;
}

static void stop_thumbs(void)
{
    thumbs_t *t = g.thumbs;
    g.thumbs = NULL;
    if (t) {
        t->cancel = true;       // the task frees it if it is still working
        if (t->finished) {
            thumbs_free(t);
        }
    }
}

static void build_grid(void)
{
    stop_thumbs();
    lv_obj_clean(g.root);
    scan_files();
    if (g.count == 0) {
        lv_obj_t *lbl = lv_label_create(g.root);
        lv_label_set_text(lbl, "No photos yet.\nPut JPG or GIF files in\nanna/gallery on a FAT32 MicroSD card.");
        lv_obj_set_width(lbl, lv_pct(100));
        lv_obj_set_style_pad_top(lbl, 130, 0);
        lv_obj_set_style_text_align(lbl, LV_TEXT_ALIGN_CENTER, 0);
        return;
    }
    lv_obj_t *grid = motion_scroller_create(g.root);
    lv_obj_set_flex_flow(grid, LV_FLEX_FLOW_ROW_WRAP);
    lv_obj_set_style_pad_hor(grid, 15, 0);
    lv_obj_set_style_pad_bottom(grid, 24, 0);
    lv_obj_set_style_pad_row(grid, 6, 0);
    lv_obj_set_style_pad_column(grid, 6, 0);
    grid_fill(grid);
}

static void view_open_index(int index)
{
    g.view = lv_obj_create(lv_obj_get_screen(g.root));
    lv_obj_remove_style_all(g.view);
    lv_obj_set_size(g.view, UI_SCREEN_W, UI_SCREEN_H - UI_STATUSBAR_H);
    lv_obj_set_pos(g.view, 0, UI_STATUSBAR_H);
    lv_obj_set_style_bg_color(g.view, lv_color_black(), 0);
    lv_obj_set_style_bg_opa(g.view, LV_OPA_COVER, 0);
    lv_obj_remove_flag(g.view, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_remove_flag(g.view, LV_OBJ_FLAG_GESTURE_BUBBLE);
    lv_obj_add_flag(g.view, UI_FLAG_ALLOW_DRAG);
    lv_obj_add_event_cb(g.view, view_swipe_event, LV_EVENT_PRESSED, NULL);
    lv_obj_add_event_cb(g.view, view_swipe_event, LV_EVENT_PRESSING, NULL);
    lv_obj_add_event_cb(g.view, view_swipe_event, LV_EVENT_RELEASED, NULL);
    lv_obj_add_event_cb(g.view, view_swipe_event, LV_EVENT_PRESS_LOST, NULL);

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
}

static void gallery_create(lv_obj_t *parent)
{
    memset(&g, 0, sizeof(g));
    g.root = parent;
    g.names = heap_caps_calloc(GALLERY_MAX_FILES, GALLERY_NAME_LEN, MALLOC_CAP_SPIRAM);
    lv_obj_set_style_pad_all(parent, 0, 0);
    lv_obj_set_flex_flow(parent, LV_FLEX_FLOW_COLUMN);
    lv_obj_remove_flag(parent, LV_OBJ_FLAG_SCROLLABLE);
    build_grid();
    if (restore_view) {
        restore_view = false;
        if (g.count > 0) {
            view_open_index(restore_index % g.count);
        }
    }
}

static void gallery_destroy(void)
{
    free_picture();
    lv_obj_clean(g.root);       // before the pictures in it are freed
    stop_thumbs();
    free(g.names);
    g.names = NULL;
}

static void gallery_event(hub_event_id_t event, int arg)
{
    (void)arg;
    if (event == HUB_EVT_SD_CHANGED && g.root) {
        if (g.view && g.from_sd && !sd_svc_is_mounted()) {
            free_picture();
            lv_obj_delete(g.view);
            g.view = NULL;
        }
        build_grid();
    } else if (event == HUB_EVT_THEME_CHANGED) {
        restore_view = (g.view != NULL);
        restore_index = g.index;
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
    .on_event = gallery_event,
};
HUB_REGISTER_APP(gallery_app);
