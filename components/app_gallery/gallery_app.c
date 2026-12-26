/*
 * Gallery: browse photos (.jpg/.jpeg) and animations (.gif).
 *
 * Prefers MicroSD (/sdcard/anna/gallery) under an SD I/O lease when mounted and non-empty,
 * otherwise falls back to internal LittleFS (/assets). Both JPGs and GIFs are loaded into
 * PSRAM before decoding so LVGL never holds open SD handles across eject.
 */
#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "app_registry.h"
#include "services/sd_svc.h"
#include "services/storage.h"
#include "ui/ui_common.h"
#include "src/misc/cache/instance/lv_image_cache.h"

static const char *TAG = "gallery";

#define GALLERY_MAX_FILES       32
#define GALLERY_NAME_LEN        40
#define GALLERY_SD_DIR          SD_SVC_ROOT_DIR "/gallery"
#define GALLERY_PATH_LEN        96
#define GALLERY_MAX_JPG_BYTES   (2 * 1024 * 1024)
#define GALLERY_MAX_GIF_BYTES   (4 * 1024 * 1024)

static struct {
    char base_dir[48];
    bool from_sd;
    char names[GALLERY_MAX_FILES][GALLERY_NAME_LEN];
    int count;
    int index;
    lv_obj_t *view;         // area that holds the picture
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
    }
    lv_label_set_text_fmt(g.caption, "%d / %d   %s", g.index + 1, g.count, name);
}

static void nav_clicked(lv_event_t *e)
{
    show(g.index + (int)(intptr_t)lv_event_get_user_data(e));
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

static lv_obj_t *nav_button_create(lv_obj_t *parent, const char *symbol, int step, lv_align_t align)
{
    lv_obj_t *btn = lv_button_create(parent);
    lv_obj_set_size(btn, 56, 56);
    lv_obj_set_style_radius(btn, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_color(btn, lv_color_black(), 0);
    lv_obj_set_style_bg_opa(btn, LV_OPA_50, 0);
    lv_obj_align(btn, align, 0, 0);
    lv_obj_add_event_cb(btn, nav_clicked, LV_EVENT_CLICKED, (void *)(intptr_t)step);
    lv_obj_t *lbl = lv_label_create(btn);
    lv_label_set_text(lbl, symbol);
    lv_obj_center(lbl);
    return btn;
}

static void gallery_create(lv_obj_t *parent)
{
    memset(&g, 0, sizeof(g));
    lv_obj_set_style_pad_all(parent, 0, 0);
    lv_obj_remove_flag(parent, LV_OBJ_FLAG_SCROLLABLE);

    scan_files();
    if (g.count == 0) {
        lv_obj_t *lbl = lv_label_create(parent);
        lv_label_set_text(lbl, "Gallery is empty.\nPut JPG/GIF files in\n/sdcard/anna/gallery/\non a FAT32 MicroSD card.");
        lv_obj_set_style_text_align(lbl, LV_TEXT_ALIGN_CENTER, 0);
        lv_obj_center(lbl);
        return;
    }

    g.view = lv_obj_create(parent);
    lv_obj_set_size(g.view, lv_pct(100), lv_pct(100));
    lv_obj_set_style_bg_opa(g.view, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(g.view, 0, 0);
    lv_obj_set_style_pad_all(g.view, 0, 0);
    lv_obj_remove_flag(g.view, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_event_cb(g.view, view_gesture, LV_EVENT_GESTURE, NULL);

    if (g.count > 1) {
        nav_button_create(parent, LV_SYMBOL_LEFT, -1, LV_ALIGN_LEFT_MID);
        nav_button_create(parent, LV_SYMBOL_RIGHT, +1, LV_ALIGN_RIGHT_MID);
    }

    g.caption = lv_label_create(parent);
    lv_obj_set_style_text_font(g.caption, &lv_font_montserrat_14, 0);
    lv_obj_set_style_bg_color(g.caption, lv_color_black(), 0);
    lv_obj_set_style_bg_opa(g.caption, LV_OPA_60, 0);
    lv_obj_set_style_pad_hor(g.caption, 10, 0);
    lv_obj_set_style_pad_ver(g.caption, 4, 0);
    lv_obj_set_style_radius(g.caption, 8, 0);
    lv_obj_align(g.caption, LV_ALIGN_BOTTOM_MID, 0, -8);

    show(0);
}

static void gallery_destroy(void)
{
    free_picture();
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
};
HUB_REGISTER_APP(gallery_app);
