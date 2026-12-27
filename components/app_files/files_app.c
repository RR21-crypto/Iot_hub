/*
 * Files: folder & file browser for MicroSD (/sdcard), internal /user, and /assets.
 * Opens JPG/GIF images (loaded into PSRAM under an SD lease), reads text/JSON files,
 * installs signed .aota firmware editions, and deletes files on writable volumes with confirmation.
 */
#include <ctype.h>
#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <unistd.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_system.h"
#include "app_registry.h"
#include "services/sd_svc.h"
#include "services/storage.h"
#include "services/store_svc.h"
#include "ui/motion.h"
#include "ui/ui_common.h"
#include "ui/ui_sound.h"
#include "src/libs/tjpgd/tjpgd.h"
#include "src/misc/cache/instance/lv_image_cache.h"

#define FILES_TJPGD_POOL    4096

static const char *TAG = "files_app";

#define MAX_ENTRIES         64
#define NAME_LEN            64
#define PATH_LEN            256
#define MAX_JPG_BYTES       (2 * 1024 * 1024)
#define MAX_GIF_BYTES       (4 * 1024 * 1024)
#define MAX_TEXT_BYTES      4096

typedef enum {
    ROOT_SD = 0,
    ROOT_USER = 1,
    ROOT_ASSETS = 2,
} root_kind_t;

typedef struct {
    char name[NAME_LEN];
    bool is_dir;
    size_t size;
} file_entry_t;

static const char *const root_paths[3] = {
    SD_SVC_MOUNT_POINT,
    STORAGE_USER_PATH,
    STORAGE_ASSETS_PATH,
};

static struct {
    lv_obj_t *root;
    lv_obj_t *tab_btns[3];
    lv_obj_t *path_bar;
    lv_obj_t *btn_up;
    lv_obj_t *lbl_path;
    lv_obj_t *list;
    lv_obj_t *strip;
    lv_obj_t *lbl_info;
    lv_obj_t *preview;
    lv_obj_t *confirm;

    root_kind_t kind;
    char rel_path[192];                 // "" at root, or "/sub/dir"
    file_entry_t *entries;              // PSRAM-allocated while app is open
    int entry_count;

    // Preview state
    char preview_path[PATH_LEN + NAME_LEN];
    char preview_name[NAME_LEN];
    size_t preview_size;
    uint8_t *media_buf;
    lv_image_dsc_t media_dsc;
} f;

static volatile bool ota_busy;
static char ota_path[PATH_LEN + NAME_LEN];

static void render_browser(void);
static void close_preview(void);

static void rebuild_async(void *unused)
{
    (void)unused;
    if (f.root && !f.preview) {
        render_browser();
    }
}

static void schedule_rebuild(void)
{
    lv_async_call_cancel(rebuild_async, NULL);
    lv_async_call(rebuild_async, NULL);
}

/* ---------- helpers ---------- */

static bool has_ext(const char *name, const char *ext)
{
    size_t n = strlen(name), e = strlen(ext);
    return n > e && strcasecmp(name + n - e, ext) == 0;
}

static bool is_jpg(const char *name)
{
    return has_ext(name, ".jpg") || has_ext(name, ".jpeg");
}

static bool is_gif(const char *name)
{
    return has_ext(name, ".gif");
}

static bool is_text(const char *name)
{
    return has_ext(name, ".txt") || has_ext(name, ".json") || has_ext(name, ".md") ||
           has_ext(name, ".log") || has_ext(name, ".csv") || has_ext(name, ".sha") ||
           has_ext(name, ".cfg") || has_ext(name, ".ini");
}

static bool is_aota(const char *name)
{
    return has_ext(name, ".aota");
}

static void fmt_bytes(char *buf, size_t n, uint64_t bytes)
{
    if (bytes >= 1024ULL * 1024ULL * 1024ULL) {
        snprintf(buf, n, "%.1f GB", (double)bytes / (1024.0 * 1024.0 * 1024.0));
    } else if (bytes >= 1024ULL * 1024ULL) {
        snprintf(buf, n, "%.1f MB", (double)bytes / (1024.0 * 1024.0));
    } else if (bytes >= 1024ULL) {
        snprintf(buf, n, "%.1f KB", (double)bytes / 1024.0);
    } else {
        snprintf(buf, n, "%u B", (unsigned)bytes);
    }
}

static void current_dir_path(char out[PATH_LEN])
{
    snprintf(out, PATH_LEN, "%s%s", root_paths[f.kind], f.rel_path);
}

typedef struct {
    const uint8_t *data;
    size_t size, pos;
    uint16_t *out;
    int out_w, out_h, src_w, src_h;
} files_jpg_t;

static size_t files_jpg_read(JDEC *jd, uint8_t *buf, size_t len)
{
    files_jpg_t *j = jd->device;
    len = LV_MIN(len, j->size - j->pos);
    if (buf) {
        memcpy(buf, j->data + j->pos, len);
    }
    j->pos += len;
    return len;
}

static int files_jpg_block(JDEC *jd, void *bitmap, JRECT *rect)
{
    files_jpg_t *j = jd->device;
    int bw = rect->right - rect->left + 1;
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

static bool decode_jpg_rgb565(const uint8_t *raw, size_t size, int max_w, int max_h,
                              uint8_t **out_buf, int *out_w, int *out_h)
{
    void *pool = heap_caps_malloc(FILES_TJPGD_POOL, MALLOC_CAP_SPIRAM);
    if (!pool) return false;
    JDEC jd;
    files_jpg_t job = { .data = raw, .size = size };
    uint16_t *px = NULL;
    bool ok = false;
    if (jd_prepare(&jd, files_jpg_read, pool, FILES_TJPGD_POOL, &job) == JDR_OK) {
        uint8_t scale = 0;
#if JD_USE_SCALE
        while (scale < 3 && (jd.width >> (scale + 1)) >= max_w && (jd.height >> (scale + 1)) >= max_h) {
            scale++;
        }
#endif
        int sw = jd.width >> scale, sh = jd.height >> scale;
        int ow = sw, oh = sh;
        if (ow > max_w) { oh = oh * max_w / ow; ow = max_w; }
        if (oh > max_h) { ow = ow * max_h / oh; oh = max_h; }
        if (ow > 0 && oh > 0) {
            px = heap_caps_malloc((size_t)ow * (size_t)oh * 2, MALLOC_CAP_SPIRAM);
            if (px) {
                job.out = px; job.out_w = ow; job.out_h = oh; job.src_w = sw; job.src_h = sh;
                ok = (jd_decomp(&jd, files_jpg_block, scale) == JDR_OK);
            }
        }
    }
    free(pool);
    if (!ok || !px) {
        free(px);
        return false;
    }
    *out_buf = (uint8_t *)px;
    *out_w = job.out_w;
    *out_h = job.out_h;
    return true;
}

static uint8_t *load_file_psram(const char *path, bool use_sd_lease, size_t max_bytes, size_t *out_size)
{
    *out_size = 0;
    if (use_sd_lease && !sd_svc_io_begin()) {
        return NULL;
    }
    FILE *fp = fopen(path, "rb");
    uint8_t *buf = NULL;
    long len = 0;
    if (fp) {
        fseek(fp, 0, SEEK_END);
        len = ftell(fp);
        fseek(fp, 0, SEEK_SET);
        if (len > 0 && (size_t)len <= max_bytes) {
            buf = heap_caps_malloc((size_t)len + 1, MALLOC_CAP_SPIRAM);
            if (buf) {
                if (fread(buf, 1, (size_t)len, fp) != (size_t)len) {
                    free(buf);
                    buf = NULL;
                } else {
                    buf[len] = '\0';
                }
            }
        }
        fclose(fp);
    }
    if (use_sd_lease) {
        sd_svc_io_end();
    }
    if (buf) {
        *out_size = (size_t)len;
    }
    return buf;
}

static int entry_cmp(const void *a, const void *b)
{
    const file_entry_t *ea = (const file_entry_t *)a;
    const file_entry_t *eb = (const file_entry_t *)b;
    if (ea->is_dir != eb->is_dir) {
        return ea->is_dir ? -1 : 1;
    }
    return strcasecmp(ea->name, eb->name);
}

static void scan_current_dir(void)
{
    f.entry_count = 0;
    if (!f.entries) {
        return;
    }
    bool use_sd = (f.kind == ROOT_SD);
    if (use_sd && !sd_svc_is_mounted()) {
        return;
    }
    if (use_sd && !sd_svc_io_begin()) {
        return;
    }
    char dir_path[PATH_LEN];
    current_dir_path(dir_path);
    DIR *dir = opendir(dir_path);
    if (dir) {
        struct dirent *ent;
        while ((ent = readdir(dir)) != NULL && f.entry_count < MAX_ENTRIES) {
            if (strcmp(ent->d_name, ".") == 0 || strcmp(ent->d_name, "..") == 0) {
                continue;
            }
            if (strlen(ent->d_name) >= NAME_LEN) {
                continue;
            }
            char full[PATH_LEN];
            int n = snprintf(full, sizeof(full), "%s/%s", dir_path, ent->d_name);
            if (n <= 0 || n >= (int)sizeof(full)) {
                continue;
            }
            struct stat st;
            bool is_dir = (ent->d_type == DT_DIR);
            size_t sz = 0;
            if (stat(full, &st) == 0) {
                is_dir = S_ISDIR(st.st_mode);
                sz = is_dir ? 0 : (size_t)st.st_size;
            }
            file_entry_t *dst = &f.entries[f.entry_count++];
            strlcpy(dst->name, ent->d_name, sizeof(dst->name));
            dst->is_dir = is_dir;
            dst->size = sz;
        }
        closedir(dir);
    }
    if (use_sd) {
        sd_svc_io_end();
    }
    if (f.entry_count > 1) {
        qsort(f.entries, (size_t)f.entry_count, sizeof(file_entry_t), entry_cmp);
    }
}

/* ---------- Tier 2 .aota install worker ---------- */

static void aota_worker(void *arg)
{
    (void)arg;
    esp_err_t err = store_svc_install_edition(ota_path);
    ota_busy = false;
    if (err == ESP_OK) {
        ESP_LOGI(TAG, "edition installed from Files, restarting");
        vTaskDelay(pdMS_TO_TICKS(1500));
        esp_restart();
    } else {
        ESP_LOGW(TAG, "edition install failed: %s", esp_err_to_name(err));
    }
    vTaskDelete(NULL);
}

static void install_aota_clicked(lv_event_t *e)
{
    (void)e;
    if (ota_busy || !f.preview_path[0]) {
        return;
    }
    ota_busy = true;
    strlcpy(ota_path, f.preview_path, sizeof(ota_path));
    ui_sound_beep(1);
    ui_toast_show("Verifying .aota signature...");
    if (xTaskCreate(aota_worker, "files_ota", 8192, NULL, 5, NULL) != pdPASS) {
        ota_busy = false;
        ui_toast_show("Not enough RAM for installer");
    }
}

/* ---------- Delete confirmation ---------- */

static void close_confirm(void)
{
    if (f.confirm) {
        lv_obj_delete(f.confirm);
        f.confirm = NULL;
    }
}

static void confirm_cancel_clicked(lv_event_t *e)
{
    (void)e;
    close_confirm();
}

static void confirm_delete_clicked(lv_event_t *e)
{
    (void)e;
    close_confirm();
    if (f.kind == ROOT_ASSETS || !f.preview_path[0]) {
        return;
    }
    bool use_sd = (f.kind == ROOT_SD);
    int rc = -1;
    if (!use_sd || sd_svc_io_begin()) {
        rc = unlink(f.preview_path);
        if (use_sd) {
            sd_svc_io_end();
        }
    }
    ui_sound_beep(1);
    if (rc == 0) {
        if (use_sd) {
            sd_svc_refresh_space();
        }
        ui_toast_show("File deleted");
        close_preview();
        schedule_rebuild();
    } else {
        ui_toast_show("Could not delete file");
    }
}

static void delete_clicked(lv_event_t *e)
{
    (void)e;
    if (f.kind == ROOT_ASSETS || !f.root) {
        return;
    }
    close_confirm();
    f.confirm = lv_obj_create(lv_screen_active());
    lv_obj_remove_style_all(f.confirm);
    lv_obj_set_size(f.confirm, UI_SCREEN_W, UI_SCREEN_H);
    lv_obj_set_style_bg_color(f.confirm, lv_color_black(), 0);
    lv_obj_set_style_bg_opa(f.confirm, LV_OPA_50, 0);
    lv_obj_add_event_cb(f.confirm, confirm_cancel_clicked, LV_EVENT_CLICKED, NULL);

    lv_obj_t *card = lv_obj_create(f.confirm);
    lv_obj_set_size(card, 340, LV_SIZE_CONTENT);
    lv_obj_center(card);
    lv_obj_set_style_bg_color(card, lv_color_hex(UI_COLOR_SURFACE), 0);
    lv_obj_set_style_bg_opa(card, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(card, 22, 0);
    lv_obj_set_style_border_color(card, lv_color_hex(ui_palette()->glass_border), 0);
    lv_obj_set_style_border_width(card, 1, 0);
    lv_obj_set_style_pad_all(card, 20, 0);
    lv_obj_set_style_pad_row(card, 12, 0);
    lv_obj_set_flex_flow(card, LV_FLEX_FLOW_COLUMN);
    lv_obj_remove_flag(card, LV_OBJ_FLAG_SCROLLABLE);

    lv_obj_t *title = lv_label_create(card);
    lv_label_set_text(title, "Delete file?");
    lv_obj_set_style_text_font(title, &ui_font_20, 0);
    lv_obj_set_style_text_color(title, lv_color_hex(UI_COLOR_TEXT), 0);

    lv_obj_t *msg = lv_label_create(card);
    lv_obj_set_width(msg, lv_pct(100));
    lv_label_set_long_mode(msg, LV_LABEL_LONG_MODE_WRAP);
    lv_label_set_text_fmt(msg, "Permanently remove \"%s\"?", f.preview_name);
    lv_obj_set_style_text_font(msg, &ui_font_14, 0);
    lv_obj_set_style_text_color(msg, lv_color_hex(UI_COLOR_TEXT_DIM), 0);

    lv_obj_t *row = lv_obj_create(card);
    lv_obj_remove_style_all(row);
    lv_obj_set_size(row, lv_pct(100), LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
    lv_obj_set_style_pad_column(row, 10, 0);

    lv_obj_t *btn_del = lv_button_create(row);
    lv_obj_set_height(btn_del, 42);
    lv_obj_set_flex_grow(btn_del, 1);
    lv_obj_set_style_radius(btn_del, 14, 0);
    lv_obj_set_style_shadow_width(btn_del, 0, 0);
    lv_obj_set_style_bg_color(btn_del, lv_color_hex(0xB8463C), 0);
    lv_obj_add_event_cb(btn_del, confirm_delete_clicked, LV_EVENT_CLICKED, NULL);
    lv_obj_t *l_del = lv_label_create(btn_del);
    lv_label_set_text(l_del, LV_SYMBOL_TRASH " Delete");
    lv_obj_set_style_text_font(l_del, &ui_font_16, 0);
    lv_obj_set_style_text_color(l_del, lv_color_white(), 0);
    lv_obj_center(l_del);

    lv_obj_t *btn_no = lv_button_create(row);
    lv_obj_set_height(btn_no, 42);
    lv_obj_set_flex_grow(btn_no, 1);
    lv_obj_set_style_radius(btn_no, 14, 0);
    lv_obj_set_style_shadow_width(btn_no, 0, 0);
    lv_obj_set_style_bg_color(btn_no, lv_color_hex(UI_COLOR_TRACK), 0);
    lv_obj_add_event_cb(btn_no, confirm_cancel_clicked, LV_EVENT_CLICKED, NULL);
    lv_obj_t *l_no = lv_label_create(btn_no);
    lv_label_set_text(l_no, "Cancel");
    lv_obj_set_style_text_font(l_no, &ui_font_16, 0);
    lv_obj_set_style_text_color(l_no, lv_color_hex(UI_COLOR_TEXT), 0);
    lv_obj_center(l_no);
}

/* ---------- File preview ---------- */

static void free_media(void)
{
    if (f.media_buf) {
        lv_image_cache_drop(&f.media_dsc);
        free(f.media_buf);
        f.media_buf = NULL;
    }
    memset(&f.media_dsc, 0, sizeof(f.media_dsc));
}

static void close_preview(void)
{
    close_confirm();
    if (f.preview) {
        lv_obj_delete(f.preview);
        f.preview = NULL;
    }
    free_media();
    if (f.root) {
        ui_app_title_set(f.root, "Files");
        for (uint32_t i = 0; i < lv_obj_get_child_count(f.root); i++) {
            lv_obj_remove_flag(lv_obj_get_child(f.root, i), LV_OBJ_FLAG_HIDDEN);
        }
    }
}

static void preview_back_clicked(lv_event_t *e)
{
    (void)e;
    close_preview();
}

static void open_file_preview(const file_entry_t *ent)
{
    if (!f.root || !ent) {
        return;
    }
    char dir_path[PATH_LEN];
    current_dir_path(dir_path);
    int pn = snprintf(f.preview_path, sizeof(f.preview_path), "%s/%s", dir_path, ent->name);
    if (pn <= 0 || pn >= (int)sizeof(f.preview_path)) {
        ui_toast_show("Path too long");
        return;
    }
    strlcpy(f.preview_name, ent->name, sizeof(f.preview_name));
    f.preview_size = ent->size;

    // Hide browser children while preview is shown
    for (uint32_t i = 0; i < lv_obj_get_child_count(f.root); i++) {
        lv_obj_add_flag(lv_obj_get_child(f.root, i), LV_OBJ_FLAG_HIDDEN);
    }
    ui_app_title_set(f.root, ent->name);

    f.preview = lv_obj_create(f.root);
    lv_obj_remove_style_all(f.preview);
    lv_obj_set_size(f.preview, lv_pct(100), lv_pct(100));
    lv_obj_set_flex_flow(f.preview, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(f.preview, 10, 0);
    lv_obj_remove_flag(f.preview, LV_OBJ_FLAG_SCROLLABLE);

    bool use_sd = (f.kind == ROOT_SD);
    char sz_str[24];
    fmt_bytes(sz_str, sizeof(sz_str), ent->size);

    if (is_jpg(ent->name) || is_gif(ent->name)) {
        lv_obj_t *frame = lv_obj_create(f.preview);
        lv_obj_set_width(frame, lv_pct(100));
        lv_obj_set_flex_grow(frame, 1);
        lv_obj_set_style_radius(frame, 18, 0);
        lv_obj_set_style_bg_color(frame, lv_color_hex(0x0D1418), 0);
        lv_obj_set_style_bg_opa(frame, LV_OPA_COVER, 0);
        lv_obj_set_style_border_width(frame, 0, 0);
        lv_obj_set_style_pad_all(frame, 6, 0);
        lv_obj_remove_flag(frame, LV_OBJ_FLAG_SCROLLABLE);

        size_t sz = 0;
        uint8_t *raw = load_file_psram(f.preview_path, use_sd,
                                       is_gif(ent->name) ? MAX_GIF_BYTES : MAX_JPG_BYTES, &sz);
        bool shown = false;
        if (raw && sz > 0) {
            if (is_gif(ent->name)) {
                f.media_buf = raw;
                f.media_dsc = (lv_image_dsc_t) {
                    .header = { .magic = LV_IMAGE_HEADER_MAGIC, .cf = LV_COLOR_FORMAT_RAW },
                    .data = f.media_buf,
                    .data_size = sz,
                };
                lv_obj_t *gif = lv_gif_create(frame);
                lv_gif_set_color_format(gif, LV_COLOR_FORMAT_RGB565);
                lv_gif_set_src(gif, &f.media_dsc);
                lv_obj_center(gif);
                shown = true;
            } else {
                int w = 0, h = 0;
                uint8_t *rgb = NULL;
                if (decode_jpg_rgb565(raw, sz, 444, 326, &rgb, &w, &h)) {
                    f.media_buf = rgb;
                    f.media_dsc = (lv_image_dsc_t) {
                        .header = { .magic = LV_IMAGE_HEADER_MAGIC, .cf = LV_COLOR_FORMAT_RGB565,
                                    .w = (uint32_t)w, .h = (uint32_t)h, .stride = (uint32_t)w * 2 },
                        .data = f.media_buf,
                        .data_size = (size_t)w * (size_t)h * 2,
                    };
                    lv_image_cache_drop(&f.media_dsc);
                    lv_obj_t *img = lv_image_create(frame);
                    lv_image_set_src(img, &f.media_dsc);
                    lv_obj_center(img);
                    shown = true;
                }
                free(raw);
            }
        }
        if (!shown) {
            free_media();
            lv_obj_t *err = lv_label_create(frame);
            lv_label_set_text(err, "Cannot decode image\n(too large or unsupported format)");
            lv_obj_set_style_text_align(err, LV_TEXT_ALIGN_CENTER, 0);
            lv_obj_set_style_text_color(err, lv_color_white(), 0);
            lv_obj_center(err);
        }
    } else if (is_text(ent->name)) {
        lv_obj_t *box = lv_obj_create(f.preview);
        lv_obj_set_width(box, lv_pct(100));
        lv_obj_set_flex_grow(box, 1);
        ui_glass_style(box);
        lv_obj_set_style_radius(box, 18, 0);
        lv_obj_set_style_pad_all(box, 12, 0);
        lv_obj_set_scroll_dir(box, LV_DIR_VER);

        size_t sz = 0;
        uint8_t *txt = load_file_psram(f.preview_path, use_sd, MAX_TEXT_BYTES, &sz);
        lv_obj_t *lbl = lv_label_create(box);
        lv_obj_set_width(lbl, lv_pct(100));
        lv_label_set_long_mode(lbl, LV_LABEL_LONG_MODE_WRAP);
        lv_obj_set_style_text_font(lbl, &ui_font_14, 0);
        lv_obj_set_style_text_color(lbl, lv_color_hex(UI_COLOR_TEXT), 0);
        if (txt && sz > 0) {
            for (size_t i = 0; i < sz; i++) {
                if (txt[i] < 0x20 && txt[i] != '\n' && txt[i] != '\r' && txt[i] != '\t') {
                    txt[i] = '.';
                }
            }
            lv_label_set_text(lbl, (const char *)txt);
        } else {
            lv_label_set_text(lbl, ent->size > MAX_TEXT_BYTES
                ? "Text file larger than 4 KB preview limit."
                : "(Empty file)");
        }
        free(txt);
    } else {
        lv_obj_t *card = ui_card_create(f.preview, is_aota(ent->name) ? "Signed Firmware Edition" : "File Info");
        lv_obj_set_flex_grow(card, 1);
        lv_obj_t *meta = lv_label_create(card);
        lv_obj_set_width(meta, lv_pct(100));
        lv_label_set_long_mode(meta, LV_LABEL_LONG_MODE_WRAP);
        lv_obj_set_style_text_font(meta, &ui_font_16, 0);
        lv_obj_set_style_text_color(meta, lv_color_hex(UI_COLOR_TEXT_DIM), 0);
        lv_label_set_text_fmt(meta, "Path: %s\nSize: %s (%u bytes)",
                              f.preview_path, sz_str, (unsigned)ent->size);
        if (is_aota(ent->name)) {
            lv_obj_t *btn_inst = lv_button_create(card);
            lv_obj_set_size(btn_inst, lv_pct(100), 46);
            lv_obj_set_style_radius(btn_inst, 14, 0);
            lv_obj_set_style_shadow_width(btn_inst, 0, 0);
            lv_obj_set_style_bg_color(btn_inst, lv_color_hex(UI_COLOR_ACCENT), 0);
            lv_obj_add_event_cb(btn_inst, install_aota_clicked, LV_EVENT_CLICKED, NULL);
            lv_obj_t *l = lv_label_create(btn_inst);
            lv_label_set_text(l, LV_SYMBOL_DOWNLOAD " Install Signed Edition");
            lv_obj_set_style_text_font(l, &ui_font_16, 0);
            lv_obj_set_style_text_color(l, lv_color_white(), 0);
            lv_obj_center(l);
        }
    }

    // Action row at bottom of preview
    lv_obj_t *bar = lv_obj_create(f.preview);
    lv_obj_remove_style_all(bar);
    lv_obj_set_size(bar, lv_pct(100), 42);
    lv_obj_set_flex_flow(bar, LV_FLEX_FLOW_ROW);
    lv_obj_set_style_pad_column(bar, 10, 0);

    lv_obj_t *btn_back = lv_button_create(bar);
    lv_obj_set_height(btn_back, 40);
    lv_obj_set_flex_grow(btn_back, 1);
    lv_obj_set_style_radius(btn_back, 14, 0);
    lv_obj_set_style_shadow_width(btn_back, 0, 0);
    lv_obj_set_style_bg_color(btn_back, lv_color_hex(UI_COLOR_TRACK), 0);
    lv_obj_add_event_cb(btn_back, preview_back_clicked, LV_EVENT_CLICKED, NULL);
    lv_obj_t *l_b = lv_label_create(btn_back);
    lv_label_set_text_fmt(l_b, LV_SYMBOL_LEFT " Back (%s)", sz_str);
    lv_obj_set_style_text_font(l_b, &ui_font_14, 0);
    lv_obj_set_style_text_color(l_b, lv_color_hex(UI_COLOR_TEXT), 0);
    lv_obj_center(l_b);

    if (f.kind != ROOT_ASSETS) {
        lv_obj_t *btn_del = lv_button_create(bar);
        lv_obj_set_size(btn_del, 112, 40);
        lv_obj_set_style_radius(btn_del, 14, 0);
        lv_obj_set_style_shadow_width(btn_del, 0, 0);
        lv_obj_set_style_bg_color(btn_del, lv_color_hex(0xB8463C), 0);
        lv_obj_add_event_cb(btn_del, delete_clicked, LV_EVENT_CLICKED, NULL);
        lv_obj_t *l_d = lv_label_create(btn_del);
        lv_label_set_text(l_d, LV_SYMBOL_TRASH " Delete");
        lv_obj_set_style_text_font(l_d, &ui_font_14, 0);
        lv_obj_set_style_text_color(l_d, lv_color_white(), 0);
        lv_obj_center(l_d);
    }
}

/* ---------- Browser navigation ---------- */

static void entry_clicked(lv_event_t *e)
{
    int idx = (int)(intptr_t)lv_event_get_user_data(e);
    if (!f.entries || idx < 0 || idx >= f.entry_count) {
        return;
    }
    file_entry_t ent = f.entries[idx];
    ui_sound_beep(1);
    if (ent.is_dir) {
        if (strlen(f.rel_path) + strlen(ent.name) + 2 < sizeof(f.rel_path)) {
            strlcat(f.rel_path, "/", sizeof(f.rel_path));
            strlcat(f.rel_path, ent.name, sizeof(f.rel_path));
            schedule_rebuild();
        }
    } else {
        open_file_preview(&ent);
    }
}

static bool go_up_dir(void)
{
    if (!f.rel_path[0]) {
        return false;
    }
    char *slash = strrchr(f.rel_path, '/');
    if (slash) {
        *slash = '\0';
    } else {
        f.rel_path[0] = '\0';
    }
    schedule_rebuild();
    return true;
}

static void up_clicked(lv_event_t *e)
{
    (void)e;
    ui_sound_beep(1);
    go_up_dir();
}

static void tab_clicked(lv_event_t *e)
{
    root_kind_t next = (root_kind_t)(uintptr_t)lv_event_get_user_data(e);
    if (next == f.kind && !f.rel_path[0]) {
        return;
    }
    f.kind = next;
    f.rel_path[0] = '\0';
    ui_sound_beep(1);
    render_browser();
}

static void refresh_storage_strip(void)
{
    if (!f.lbl_info) {
        return;
    }
    if (f.strip) {
        ui_glass_style(f.strip);
    }
    lv_obj_set_style_text_color(f.lbl_info, lv_color_hex(UI_COLOR_TEXT_DIM), 0);

    if (f.kind == ROOT_SD) {
        sd_status_t sd;
        sd_svc_get_status(&sd);
        if (sd.state == SD_STATE_MOUNTED) {
            char free_s[24], tot_s[24];
            fmt_bytes(free_s, sizeof(free_s), sd.free_bytes);
            fmt_bytes(tot_s, sizeof(tot_s), sd.total_bytes);
            lv_label_set_text_fmt(f.lbl_info, LV_SYMBOL_SD_CARD " %s free of %s", free_s, tot_s);
        } else {
            lv_label_set_text_fmt(f.lbl_info, LV_SYMBOL_SD_CARD " %s", sd_state_name(sd.state));
        }
    } else {
        storage_area_t area = (f.kind == ROOT_USER) ? STORAGE_USER : STORAGE_ASSETS;
        size_t tot = 0, used = 0;
        if (storage_get_usage(area, &tot, &used) == ESP_OK && tot >= used) {
            char free_s[24], tot_s[24];
            fmt_bytes(free_s, sizeof(free_s), tot - used);
            fmt_bytes(tot_s, sizeof(tot_s), tot);
            lv_label_set_text_fmt(f.lbl_info, "%s free of %s (%s)",
                                  free_s, tot_s, f.kind == ROOT_ASSETS ? "read-only" : "writable");
        } else {
            lv_label_set_text(f.lbl_info, "Storage --");
        }
    }
}

static void mount_sd_clicked(lv_event_t *e)
{
    (void)e;
    ui_sound_beep(1);
    ui_toast_show("Mounting MicroSD...");
    sd_svc_mount(false);
}

static void render_browser(void)
{
    if (!f.list) {
        return;
    }
    for (int i = 0; i < 3; i++) {
        bool active = ((int)f.kind == i);
        lv_obj_set_style_bg_color(f.tab_btns[i], lv_color_hex(active ? UI_COLOR_ACCENT : UI_COLOR_TRACK), 0);
        lv_obj_t *lbl = lv_obj_get_child(f.tab_btns[i], 0);
        if (lbl) {
            lv_obj_set_style_text_color(lbl, active ? lv_color_white() : lv_color_hex(UI_COLOR_TEXT), 0);
        }
    }

    char dir_path[PATH_LEN];
    current_dir_path(dir_path);
    lv_label_set_text(f.lbl_path, dir_path);
    lv_obj_set_style_text_color(f.lbl_path, lv_color_hex(UI_COLOR_TEXT), 0);
    if (f.rel_path[0]) {
        lv_obj_remove_flag(f.btn_up, LV_OBJ_FLAG_HIDDEN);
        lv_obj_set_style_bg_color(f.btn_up, lv_color_hex(UI_COLOR_TRACK), 0);
        lv_obj_t *l_up = lv_obj_get_child(f.btn_up, 0);
        if (l_up) {
            lv_obj_set_style_text_color(l_up, lv_color_hex(UI_COLOR_TEXT), 0);
        }
    } else {
        lv_obj_add_flag(f.btn_up, LV_OBJ_FLAG_HIDDEN);
    }

    uint32_t sheet_col = motion_scroller_bg_color();
    lv_obj_t *sheet = lv_obj_get_parent(f.list);
    if (sheet) {
        lv_obj_set_style_bg_color(sheet, lv_color_hex(sheet_col), 0);
    }
    lv_obj_set_style_bg_color(f.list, lv_color_hex(sheet_col), 0);
    lv_obj_clean(f.list);
    lv_obj_scroll_to_y(f.list, 0, LV_ANIM_OFF);

    if (f.kind == ROOT_SD && !sd_svc_is_mounted()) {
        lv_obj_t *card = ui_solid_card_create(f.list, "MicroSD not mounted");
        lv_obj_t *hint = lv_label_create(card);
        lv_obj_set_width(hint, lv_pct(100));
        lv_label_set_long_mode(hint, LV_LABEL_LONG_MODE_WRAP);
        lv_obj_set_style_text_font(hint, &ui_font_14, 0);
        lv_obj_set_style_text_color(hint, lv_color_hex(UI_COLOR_TEXT_DIM), 0);
        lv_label_set_text(hint, "Insert a FAT32 MicroSD card, then tap Mount below.");
        lv_obj_t *btn = lv_button_create(card);
        lv_obj_set_size(btn, lv_pct(100), 42);
        lv_obj_set_style_radius(btn, 14, 0);
        lv_obj_set_style_shadow_width(btn, 0, 0);
        lv_obj_set_style_bg_color(btn, lv_color_hex(UI_COLOR_ACCENT), 0);
        lv_obj_add_event_cb(btn, mount_sd_clicked, LV_EVENT_CLICKED, NULL);
        lv_obj_t *l = lv_label_create(btn);
        lv_label_set_text(l, LV_SYMBOL_SD_CARD " Mount MicroSD");
        lv_obj_set_style_text_font(l, &ui_font_16, 0);
        lv_obj_set_style_text_color(l, lv_color_white(), 0);
        lv_obj_center(l);
        refresh_storage_strip();
        return;
    }

    scan_current_dir();
    if (f.entry_count == 0) {
        lv_obj_t *lbl = lv_label_create(f.list);
        lv_label_set_text(lbl, "This folder is empty.");
        lv_obj_set_style_text_font(lbl, &ui_font_16, 0);
        lv_obj_set_style_text_color(lbl, lv_color_hex(UI_COLOR_TEXT_DIM), 0);
        refresh_storage_strip();
        return;
    }

    for (int i = 0; i < f.entry_count; i++) {
        const file_entry_t *ent = &f.entries[i];
        lv_obj_t *row = lv_obj_create(f.list);
        lv_obj_set_size(row, lv_pct(100), 54);
        ui_solid_card_style(row);
        lv_obj_set_style_radius(row, 14, 0);
        lv_obj_set_style_pad_hor(row, 12, 0);
        lv_obj_set_style_pad_ver(row, 6, 0);
        lv_obj_set_style_pad_column(row, 12, 0);
        lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
        lv_obj_set_flex_align(row, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
        lv_obj_remove_flag(row, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_PRESS_LOCK);
        lv_obj_add_event_cb(row, entry_clicked, LV_EVENT_SHORT_CLICKED, (void *)(intptr_t)i);

        const char *sym = LV_SYMBOL_FILE;
        uint32_t col = 0x5E727D;
        if (ent->is_dir) {
            sym = LV_SYMBOL_DIRECTORY;
            col = 0xC48A2C;
        } else if (is_jpg(ent->name) || is_gif(ent->name)) {
            sym = LV_SYMBOL_IMAGE;
            col = 0xB8643C;
        } else if (is_aota(ent->name)) {
            sym = LV_SYMBOL_DOWNLOAD;
            col = 0x3585AD;
        }

        lv_obj_t *badge = lv_obj_create(row);
        lv_obj_remove_style_all(badge);
        lv_obj_set_size(badge, 36, 36);
        lv_obj_set_style_radius(badge, 10, 0);
        lv_obj_set_style_bg_color(badge, lv_color_hex(col), 0);
        lv_obj_set_style_bg_opa(badge, LV_OPA_COVER, 0);
        lv_obj_remove_flag(badge, LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_remove_flag(badge, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_t *ic = lv_label_create(badge);
        lv_label_set_text(ic, sym);
        lv_obj_set_style_text_font(ic, &ui_font_16, 0);
        lv_obj_set_style_text_color(ic, lv_color_white(), 0);
        lv_obj_center(ic);

        lv_obj_t *name = lv_label_create(row);
        lv_label_set_text(name, ent->name);
        lv_label_set_long_mode(name, LV_LABEL_LONG_MODE_DOTS);
        lv_obj_set_flex_grow(name, 1);
        lv_obj_set_style_text_font(name, &ui_font_16, 0);
        lv_obj_set_style_text_color(name, lv_color_hex(UI_COLOR_TEXT), 0);

        lv_obj_t *meta = lv_label_create(row);
        if (ent->is_dir) {
            lv_label_set_text(meta, LV_SYMBOL_RIGHT);
        } else {
            char sz[24];
            fmt_bytes(sz, sizeof(sz), ent->size);
            lv_label_set_text(meta, sz);
        }
        lv_obj_set_style_text_font(meta, &ui_font_14, 0);
        lv_obj_set_style_text_color(meta, lv_color_hex(UI_COLOR_TEXT_DIM), 0);
    }
    refresh_storage_strip();
}

/* ---------- app callbacks ---------- */

static void files_create(lv_obj_t *parent)
{
    memset(&f, 0, sizeof(f));
    f.root = parent;
    f.entries = heap_caps_calloc(MAX_ENTRIES, sizeof(file_entry_t), MALLOC_CAP_SPIRAM);
    f.kind = sd_svc_is_mounted() ? ROOT_SD : ROOT_USER;

    lv_obj_set_flex_flow(parent, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(parent, 8, 0);
    lv_obj_remove_flag(parent, LV_OBJ_FLAG_SCROLLABLE);

    // Volume tabs: MicroSD / User / Assets
    lv_obj_t *tabs = lv_obj_create(parent);
    lv_obj_remove_style_all(tabs);
    lv_obj_set_size(tabs, lv_pct(100), 38);
    lv_obj_set_flex_flow(tabs, LV_FLEX_FLOW_ROW);
    lv_obj_set_style_pad_column(tabs, 8, 0);

    static const char *const names[] = { "MicroSD", "User", "Assets" };
    for (int i = 0; i < 3; i++) {
        lv_obj_t *btn = lv_button_create(tabs);
        lv_obj_set_height(btn, 36);
        lv_obj_set_flex_grow(btn, 1);
        lv_obj_set_style_radius(btn, 12, 0);
        lv_obj_set_style_shadow_width(btn, 0, 0);
        lv_obj_add_event_cb(btn, tab_clicked, LV_EVENT_CLICKED, (void *)(uintptr_t)i);
        lv_obj_t *lbl = lv_label_create(btn);
        lv_label_set_text(lbl, names[i]);
        lv_obj_set_style_text_font(lbl, &ui_font_16, 0);
        lv_obj_center(lbl);
        f.tab_btns[i] = btn;
    }

    // Path breadcrumb + Up button
    f.path_bar = lv_obj_create(parent);
    lv_obj_remove_style_all(f.path_bar);
    lv_obj_set_size(f.path_bar, lv_pct(100), 32);
    lv_obj_set_flex_flow(f.path_bar, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(f.path_bar, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(f.path_bar, 8, 0);

    f.btn_up = lv_button_create(f.path_bar);
    lv_obj_set_size(f.btn_up, 64, 30);
    lv_obj_set_style_radius(f.btn_up, 10, 0);
    lv_obj_set_style_shadow_width(f.btn_up, 0, 0);
    lv_obj_set_style_bg_color(f.btn_up, lv_color_hex(UI_COLOR_TRACK), 0);
    lv_obj_add_event_cb(f.btn_up, up_clicked, LV_EVENT_CLICKED, NULL);
    lv_obj_t *l_up = lv_label_create(f.btn_up);
    lv_label_set_text(l_up, LV_SYMBOL_LEFT " Up");
    lv_obj_set_style_text_font(l_up, &ui_font_14, 0);
    lv_obj_set_style_text_color(l_up, lv_color_hex(UI_COLOR_TEXT), 0);
    lv_obj_center(l_up);

    f.lbl_path = lv_label_create(f.path_bar);
    lv_label_set_long_mode(f.lbl_path, LV_LABEL_LONG_MODE_DOTS);
    lv_obj_set_flex_grow(f.lbl_path, 1);
    lv_obj_set_style_text_font(f.lbl_path, &ui_font_14, 0);

    // Scrollable directory list
    f.list = motion_scroller_create(parent);
    lv_obj_set_flex_flow(f.list, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(f.list, 8, 0);
    lv_obj_set_style_pad_hor(f.list, 10, 0);
    lv_obj_set_style_pad_bottom(f.list, 10, 0);

    // Bottom storage strip
    f.strip = lv_obj_create(parent);
    lv_obj_set_size(f.strip, lv_pct(100), 32);
    ui_glass_style(f.strip);
    lv_obj_set_style_radius(f.strip, 12, 0);
    lv_obj_set_style_pad_hor(f.strip, 12, 0);
    lv_obj_set_style_pad_ver(f.strip, 5, 0);
    lv_obj_remove_flag(f.strip, LV_OBJ_FLAG_SCROLLABLE);

    f.lbl_info = lv_label_create(f.strip);
    lv_obj_set_style_text_font(f.lbl_info, &ui_font_14, 0);
    lv_obj_align(f.lbl_info, LV_ALIGN_LEFT_MID, 0, 0);

    render_browser();
}

static void files_destroy(void)
{
    lv_async_call_cancel(rebuild_async, NULL);
    close_confirm();
    free_media();
    free(f.entries);
    f.entries = NULL;
    f.root = NULL;
    f.list = NULL;
    f.preview = NULL;
}

static bool files_back(void)
{
    if (f.confirm) {
        close_confirm();
        return true;
    }
    if (f.preview) {
        close_preview();
        return true;
    }
    if (go_up_dir()) {
        return true;
    }
    return false;
}

static void files_event(hub_event_id_t event, int arg)
{
    (void)arg;
    switch (event) {
    case HUB_EVT_SD_CHANGED:
        if (f.kind == ROOT_SD && !sd_svc_is_mounted()) {
            f.rel_path[0] = '\0';
            if (f.preview) {
                close_preview();
            }
        }
        schedule_rebuild();
        break;
    case HUB_EVT_STORE_CHANGED:
    case HUB_EVT_THEME_CHANGED:
        schedule_rebuild();
        break;
    default:
        break;
    }
}

HUB_APP_ICON(app_icon, files);

static const app_desc_t files_app = {
    .name = "Files",
    .icon = LV_SYMBOL_DIRECTORY,
    .icon_img = &app_icon,
    .color = 0x3D7A8A,
    .order = 70,
    .handles_theme = true,
    .create = files_create,
    .destroy = files_destroy,
    .on_back = files_back,
    .on_event = files_event,
};
HUB_REGISTER_APP(files_app);
