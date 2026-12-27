/*
 * Notes: a wall of colored cards; tap one to edit it, + for a new one.
 *
 * Notes are saved when the editor is left, in whatever way. Switching views deletes the widgets
 * of the current one, so it is done with lv_async_call() (never delete the button whose click
 * is being handled).
 */
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "app_registry.h"
#include "ui/keyboard.h"
#include "ui/motion.h"
#include "ui/notif_shade.h"
#include "ui/ui_common.h"
#include "notes_store.h"

static const char *TAG = "notes_app";

#define CARD_W      220
#define CARD_H      124

static struct {
    lv_obj_t *root;         // the app area
    lv_obj_t *textarea;     // editor only
    lv_obj_t *kb;
    bool editing;
    uint32_t id;            // note being edited, 0 = new
    uint32_t open_id;       // note to open on the next show_editor() call
} n;

static void show_editor(void *unused);

static void open_clicked(lv_event_t *e)
{
    n.open_id = (uint32_t)(uintptr_t)lv_event_get_user_data(e);
    lv_async_call(show_editor, NULL);
}

static void card_create(lv_obj_t *wall, const note_info_t *note)
{
    static const uint32_t dawn_colors[]  = { 0xFFF0B8, 0xCFEBDA, 0xCFE4F5, 0xF9D8CC, 0xE2D9F3 };
    static const uint32_t night_colors[] = { 0x3B321C, 0x1B3629, 0x1C303F, 0x3C251F, 0x2E263E };
    const uint32_t *colors = ui_night_is_enabled() ? night_colors : dawn_colors;
    lv_obj_t *card = lv_obj_create(wall);
    lv_obj_remove_style_all(card);
    lv_obj_set_size(card, CARD_W, CARD_H);
    lv_obj_set_style_radius(card, 20, 0);
    lv_obj_set_style_bg_color(card, lv_color_hex(colors[note->id % 5]), 0);
    lv_obj_set_style_bg_opa(card, LV_OPA_COVER, 0);
    lv_obj_set_style_bg_color(card, lv_color_hex(UI_COLOR_TRACK), LV_STATE_PRESSED);
    lv_obj_set_style_pad_all(card, 14, 0);
    lv_obj_remove_flag(card, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_event_cb(card, open_clicked, LV_EVENT_CLICKED, (void *)(uintptr_t)note->id);

    lv_obj_t *title = lv_label_create(card);
    lv_label_set_text(title, note->title);
    lv_label_set_long_mode(title, LV_LABEL_LONG_MODE_DOTS);
    lv_obj_set_size(title, CARD_W - 28, lv_font_get_line_height(&ui_font_20));

    lv_obj_t *text = lv_label_create(card);
    lv_label_set_text(text, note->preview);
    lv_label_set_long_mode(text, LV_LABEL_LONG_MODE_DOTS);
    lv_obj_set_style_text_font(text, &ui_font_16, 0);
    lv_obj_set_style_text_color(text, lv_color_hex(UI_COLOR_TEXT_DIM), 0);
    lv_obj_set_size(text, CARD_W - 28, 3 * lv_font_get_line_height(&ui_font_16));
    lv_obj_set_y(text, 32);
}

static void show_list(void)
{
    n.editing = false;
    n.textarea = NULL;
    lv_obj_clean(n.root);
    lv_obj_set_style_pad_all(n.root, 0, 0);
    ui_app_title_set(n.root, "Notes");
    ui_app_actions_clear(n.root);
    ui_app_action_add(n.root, LV_SYMBOL_PLUS, open_clicked);    // no id: a new note

    note_info_t *notes = heap_caps_malloc(NOTES_MAX_COUNT * sizeof(*notes), MALLOC_CAP_SPIRAM);
    int count = notes ? notes_store_list(notes, NOTES_MAX_COUNT) : 0;
    if (count == 0) {
        lv_obj_t *empty = lv_label_create(n.root);
        lv_label_set_text(empty, "No notes yet.\nTap + to write one.");
        lv_obj_set_style_text_align(empty, LV_TEXT_ALIGN_CENTER, 0);
        lv_obj_set_style_text_color(empty, lv_color_hex(UI_COLOR_TEXT_DIM), 0);
        lv_obj_set_width(empty, lv_pct(100));
        lv_obj_set_style_pad_top(empty, 140, 0);
    } else {
        lv_obj_t *wall = motion_scroller_create(n.root);
        lv_obj_set_flex_flow(wall, LV_FLEX_FLOW_ROW_WRAP);
        lv_obj_set_style_pad_hor(wall, 14, 0);
        lv_obj_set_style_pad_bottom(wall, 24, 0);
        lv_obj_set_style_pad_row(wall, 12, 0);
        lv_obj_set_style_pad_column(wall, 12, 0);
        for (int i = 0; i < count; i++) {
            card_create(wall, &notes[i]);
        }
    }
    free(notes);
}

static void save_current(void)
{
    const char *text = lv_textarea_get_text(n.textarea);
    if (text[0] == '\0') {
        return;     // nothing typed: don't create empty notes
    }
    if (notes_store_save(&n.id, text) != ESP_OK) {
        ESP_LOGE(TAG, "save failed");
        notif_shade_push(LV_SYMBOL_WARNING, "Notes", "The note could not be saved", true);
    }
}

static void back_to_list(void *unused)
{
    motion_reveal_begin();
    show_list();
    motion_reveal_side(false);
}

static void save_clicked(lv_event_t *e)
{
    save_current();
    lv_async_call(back_to_list, NULL);
}

static void delete_clicked(lv_event_t *e)
{
    if (n.id) {
        notes_store_delete(n.id);
    }
    lv_async_call(back_to_list, NULL);
}

static void hide_keyboard(lv_event_t *e)
{
    lv_obj_add_flag(n.kb, LV_OBJ_FLAG_HIDDEN);
}

static void text_clicked(lv_event_t *e)
{
    lv_obj_remove_flag(n.kb, LV_OBJ_FLAG_HIDDEN);
}

static void show_editor(void *unused)
{
    motion_reveal_begin();
    n.editing = true;
    n.id = n.open_id;
    lv_obj_clean(n.root);
    ui_app_title_set(n.root, n.id ? "Edit note" : "New note");
    ui_app_actions_clear(n.root);
    ui_app_action_add(n.root, LV_SYMBOL_OK, save_clicked);
    lv_obj_t *del = ui_app_action_add(n.root, LV_SYMBOL_TRASH, delete_clicked);
    lv_obj_set_style_bg_color(del, lv_color_hex(0xB8443C), 0);
    lv_obj_t *hide = ui_app_action_add(n.root, LV_SYMBOL_DOWN, hide_keyboard);
    lv_obj_set_style_bg_color(hide, lv_color_hex(0x68787F), 0);

    // The text gets all the space above the keyboard, and the full page when that is hidden
    n.textarea = lv_textarea_create(n.root);
    lv_obj_set_width(n.textarea, lv_pct(100));
    lv_obj_set_flex_grow(n.textarea, 1);
    lv_obj_set_style_radius(n.textarea, 0, 0);
    lv_obj_set_style_border_width(n.textarea, 0, 0);
    lv_obj_set_style_pad_hor(n.textarea, 20, 0);
    lv_obj_set_style_pad_ver(n.textarea, 12, 0);
    lv_obj_set_style_bg_color(n.textarea, lv_color_hex(ui_palette()->editor_bg), 0);
    lv_obj_set_style_text_color(n.textarea, lv_color_hex(UI_COLOR_TEXT), 0);
    lv_textarea_set_max_length(n.textarea, NOTES_MAX_LEN - 1);
    lv_textarea_set_placeholder_text(n.textarea, "The first line becomes the title...");
    if (n.id) {
        char *buf = heap_caps_malloc(NOTES_MAX_LEN, MALLOC_CAP_SPIRAM);
        if (buf) {
            if (notes_store_load(n.id, buf, NOTES_MAX_LEN) == ESP_OK) {
                lv_textarea_set_text(n.textarea, buf);
            }
            free(buf);
        }
    }
    lv_obj_add_event_cb(n.textarea, text_clicked, LV_EVENT_CLICKED, NULL);

    n.kb = ui_keyboard_create(n.root, n.textarea, LV_SYMBOL_NEW_LINE);
    motion_reveal_side(true);
}

static void notes_create(lv_obj_t *parent)
{
    memset(&n, 0, sizeof(n));
    n.root = parent;
    lv_obj_set_flex_flow(parent, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(parent, 0, 0);
    lv_obj_remove_flag(parent, LV_OBJ_FLAG_SCROLLABLE);
    show_list();
}

static void notes_destroy(void)
{
    lv_async_call_cancel(back_to_list, NULL);
    lv_async_call_cancel(show_editor, NULL);
    if (n.editing) {
        save_current();     // going home keeps what was typed
    }
}

static bool notes_back(void)
{
    if (!n.editing) {
        return false;
    }
    save_current();
    back_to_list(NULL);
    return true;
}

HUB_APP_ICON(app_icon, notes);

static const app_desc_t notes_app = {
    .name = "Notes",
    .icon = LV_SYMBOL_EDIT,
    .icon_img = &app_icon,
    .color = 0xD39A2C,
    .order = 40,
    .dock = 3,
    .create = notes_create,
    .destroy = notes_destroy,
    .on_back = notes_back,
};
HUB_REGISTER_APP(notes_app);
