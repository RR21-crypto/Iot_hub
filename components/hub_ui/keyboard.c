/*
 * On-screen keyboard. See keyboard.h. LVGL's button matrix draws the keys; the touches are
 * handled here, because the matrix types on release and forgets a key when the finger slides.
 */
#include <stdlib.h>
#include <string.h>
#include "src/misc/lv_text_private.h"
#include "src/widgets/buttonmatrix/lv_buttonmatrix_private.h"
#include "ui/keyboard.h"
#include "ui/ui_common.h"

#define SHIFT       LV_SYMBOL_UP
#define CAPS        LV_SYMBOL_EJECT         // looks like the caps lock sign
#define DEL         LV_SYMBOL_BACKSPACE
#define SPACE       " "
#define COLOR_BOARD 0xD5DFE0
#define COLOR_FN    0xB9C8CB
#define COLOR_PRESSED 0xA9DCEB
#define JUMP        30              // farther between two samples: another finger, not a slide

enum { LOWER, UPPER, SYMBOLS, MORE, PAGES };

typedef struct {
    lv_obj_t *textarea;
    const char *enter;
    int page;
    bool caps;
    lv_obj_t *preview;          // the letter above the finger
    int key;                    // under the finger, -1 = none
    lv_point_t last;
    const char *map[48];        // copy of the page with the right enter and shift signs
} keyboard_t;

#define LAST_ROW(mode)  mode, ",", SPACE, ".", "\r", ""

static const char *const maps[PAGES][46] = {
    [LOWER] = { "q", "w", "e", "r", "t", "y", "u", "i", "o", "p", "\n",
                "", "a", "s", "d", "f", "g", "h", "j", "k", "l", "", "\n",
                SHIFT, "z", "x", "c", "v", "b", "n", "m", DEL, "\n", LAST_ROW("?123") },
    [UPPER] = { "Q", "W", "E", "R", "T", "Y", "U", "I", "O", "P", "\n",
                "", "A", "S", "D", "F", "G", "H", "J", "K", "L", "", "\n",
                SHIFT, "Z", "X", "C", "V", "B", "N", "M", DEL, "\n", LAST_ROW("?123") },
    [SYMBOLS] = { "1", "2", "3", "4", "5", "6", "7", "8", "9", "0", "\n",
                  "@", "#", "$", "_", "&", "-", "+", "(", ")", "/", "\n",
                  "=\\<", "*", "\"", "'", ":", ";", "!", "?", DEL, "\n", LAST_ROW("ABC") },
    [MORE] = { "~", "`", "|", "^", "°", "£", "¥", "§", "×", "÷", "\n",
               "=", "\\", "<", ">", "{", "}", "[", "]", "%", "±", "\n",
               "?123", "©", "®", "¡", "¿", "«", "»", "¢", DEL, "\n", LAST_ROW("ABC") },
};

static void show_page(lv_obj_t *kb, keyboard_t *k, int page)
{
    k->page = page;
    // LVGL ends a map at "", so the gaps beside "a" and "l" are a hidden key with a blank
    int n = 0, last = page <= UPPER ? 38 : 37;
    lv_buttonmatrix_ctrl_t ctrl[44];
    int keys = 0;
    for (int i = 0; i <= last; i++) {
        const char *t = maps[page][i];
        if (i == last) {
            k->map[n++] = "";
            break;
        }
        if (strcmp(t, "\n") == 0) {
            k->map[n++] = t;
            continue;
        }
        lv_buttonmatrix_ctrl_t c = 2;
        if (t[0] == '\0') {
            t = " ";
            c = 1 | LV_BUTTONMATRIX_CTRL_HIDDEN | LV_BUTTONMATRIX_CTRL_DISABLED;
        } else if (strcmp(t, SPACE) == 0) {
            c = 10;
        } else if (strcmp(t, DEL) == 0) {
            c = 3 | LV_BUTTONMATRIX_CTRL_CHECKED;
        } else if (strcmp(t, "\r") == 0) {
            t = k->enter;
            c = 3 | LV_BUTTONMATRIX_CTRL_CHECKED;
        } else if (strcmp(t, SHIFT) == 0 || strlen(t) > 2) {
            if (strcmp(t, SHIFT) == 0 && k->caps) {
                t = CAPS;
            }
            c = 3 | LV_BUTTONMATRIX_CTRL_CHECKED;
        }
        k->map[n++] = t;
        ctrl[keys++] = c;
    }
    lv_buttonmatrix_set_map(kb, k->map);
    lv_buttonmatrix_set_ctrl_map(kb, ctrl);
}

/* ---------- text: redraw only the lines that changed ---------- */

static lv_point_t cursor_point(lv_obj_t *label, uint32_t pos)
{
    lv_point_t p;
    lv_label_get_letter_pos(label, pos, &p);
    return p;
}

// Type `text`, or delete one character when it is NULL
static void edit(lv_obj_t *ta, const char *text)
{
    lv_obj_t *label = lv_textarea_get_label(ta);
    const char *old = lv_label_get_text(label);
    if (old[0] == '\0' || (!text && old[1] == '\0')) {      // the placeholder comes or goes
        if (text) {
            lv_textarea_add_text(ta, text);
        } else {
            lv_textarea_delete_char(ta);
        }
        return;
    }
    uint32_t pos = lv_textarea_get_cursor_pos(ta);
    bool at_end = pos >= lv_text_get_encoded_length(old);
    int scroll = lv_obj_get_scroll_y(ta), y1 = cursor_point(label, pos).y;
    lv_area_t before, after;
    lv_obj_update_layout(ta);
    lv_obj_get_coords(label, &before);

    lv_display_t *disp = lv_obj_get_display(ta);
    lv_display_enable_invalidation(disp, false);
    if (text) {
        lv_textarea_add_text(ta, text);
    } else {
        lv_textarea_delete_char(ta);
    }
    lv_obj_update_layout(ta);
    lv_display_enable_invalidation(disp, true);

    lv_obj_get_coords(label, &after);
    if (lv_obj_get_scroll_y(ta) != scroll || after.y1 != before.y1) {
        lv_obj_invalidate(ta);
        return;
    }
    int y2 = cursor_point(label, lv_textarea_get_cursor_pos(ta)).y;
    int line = lv_font_get_line_height(lv_obj_get_style_text_font(label, 0));
    // A wrap can take the start of the word to the next line: begin where the change can begin
    lv_area_t a = after;
    a.y1 = after.y1 + LV_MIN(y1, y2) - 6;          // the cursor is taller than the line
    a.y2 = at_end ? after.y1 + LV_MAX(y1, y2) + line + 4 : LV_MAX(before.y2, after.y2) + 4;
    a.x1 -= 4;
    a.x2 += 4;
    lv_obj_invalidate_area(ta, &a);
}

/* ---------- touch ---------- */

static int key_at(lv_obj_t *kb, const lv_point_t *p)
{
    const lv_buttonmatrix_t *m = (const lv_buttonmatrix_t *)kb;
    int best = -1, best_dist = INT32_MAX;
    for (uint32_t i = 0; i < m->btn_cnt; i++) {
        if (lv_buttonmatrix_has_button_ctrl(kb, i, LV_BUTTONMATRIX_CTRL_HIDDEN)) {
            continue;
        }
        const lv_area_t *a = &m->button_areas[i];
        int x = p->x - kb->coords.x1, y = p->y - kb->coords.y1;
        int dx = LV_MAX3(a->x1 - x, x - a->x2, 0), dy = LV_MAX3(a->y1 - y, y - a->y2, 0);
        int dist = dx * dx + dy * dy;
        if (dist < best_dist) {     // a touch in a gap goes to the nearest key
            best_dist = dist;
            best = (int)i;
        }
    }
    return best;
}

// The pressed look is drawn in draw_key: a style for the pressed state would make LVGL redraw
// the whole keyboard for every letter
static void set_key(lv_obj_t *kb, keyboard_t *k, int key)
{
    const lv_buttonmatrix_t *m = (const lv_buttonmatrix_t *)kb;
    int old = k->key;
    k->key = key;
    for (int i = 0; i < 2; i++) {
        int b = i ? key : old;
        if (b >= 0 && b < (int)m->btn_cnt) {
            lv_area_t a = m->button_areas[b];
            lv_area_move(&a, kb->coords.x1, kb->coords.y1);
            lv_obj_invalidate_area(kb, &a);
        }
    }
}

static void preview_show(lv_obj_t *kb, keyboard_t *k, const char *t)
{
    const lv_area_t *a = &((const lv_buttonmatrix_t *)kb)->button_areas[k->key];
    lv_label_set_text(lv_obj_get_child(k->preview, 0), t);
    lv_obj_set_pos(k->preview, kb->coords.x1 + (a->x1 + a->x2) / 2 - lv_obj_get_width(k->preview) / 2,
                   kb->coords.y1 + a->y1 - lv_obj_get_height(k->preview) - 6);
    lv_obj_remove_flag(k->preview, LV_OBJ_FLAG_HIDDEN);
}

static void key_down(lv_obj_t *kb, keyboard_t *k)
{
    const char *t = k->key < 0 ? NULL : lv_buttonmatrix_get_button_text(kb, k->key);
    if (!t) {
        return;
    }
    if (strcmp(t, DEL) == 0) {
        edit(k->textarea, NULL);
    } else if (strcmp(t, SHIFT) == 0) {
        k->caps = k->page == UPPER;             // second tap
        show_page(kb, k, UPPER);
    } else if (strcmp(t, CAPS) == 0) {
        k->caps = false;
        show_page(kb, k, LOWER);
    } else if (strcmp(t, "?123") == 0) {
        show_page(kb, k, SYMBOLS);
    } else if (strcmp(t, "=\\<") == 0) {
        show_page(kb, k, MORE);
    } else if (strcmp(t, "ABC") == 0) {
        show_page(kb, k, k->caps ? UPPER : LOWER);
    } else if (strcmp(t, k->enter) == 0) {
        if (strcmp(t, LV_SYMBOL_NEW_LINE) == 0) {
            edit(k->textarea, "\n");
        } else {
            lv_obj_send_event(kb, LV_EVENT_READY, NULL);    // may delete the keyboard
        }
    } else {
        bool space = strcmp(t, SPACE) == 0;
        if (!space) {
            preview_show(kb, k, t);
        }
        edit(k->textarea, t);
        if (k->page == UPPER && !k->caps && !space) {
            show_page(kb, k, LOWER);
        }
    }
}

static void touched(lv_event_t *e)
{
    lv_obj_t *kb = lv_event_get_current_target_obj(e);
    keyboard_t *k = lv_event_get_user_data(e);
    lv_point_t p;
    switch (lv_event_get_code(e)) {
    case LV_EVENT_PRESSED:
        lv_indev_get_point(lv_indev_active(), &p);
        k->last = p;
        set_key(kb, k, key_at(kb, &p));
        key_down(kb, k);
        break;
    case LV_EVENT_PRESSING:
        // Fast typing: the next finger is down before the first one is up
        lv_indev_get_point(lv_indev_active(), &p);
        if (LV_ABS(p.x - k->last.x) > JUMP || LV_ABS(p.y - k->last.y) > JUMP) {
            int key = key_at(kb, &p);
            if (key != k->key) {
                set_key(kb, k, key);
                k->last = p;
                key_down(kb, k);
                break;
            }
        }
        k->last = p;
        break;
    case LV_EVENT_LONG_PRESSED_REPEAT: {
        const char *t = k->key < 0 ? NULL : lv_buttonmatrix_get_button_text(kb, k->key);
        if (t && strcmp(t, DEL) == 0) {
            edit(k->textarea, NULL);
        }
        break;
    }
    default:                    // released or lost
        set_key(kb, k, -1);
        lv_obj_add_flag(k->preview, LV_OBJ_FLAG_HIDDEN);
        break;
    }
}

// The enter key gets the accent color
static void draw_key(lv_event_t *e)
{
    lv_draw_task_t *task = lv_event_get_draw_task(e);
    lv_draw_dsc_base_t *base = lv_draw_task_get_draw_dsc(task);
    keyboard_t *k = lv_event_get_user_data(e);
    if (base->part != LV_PART_ITEMS) {
        return;
    }
    const char *t = lv_buttonmatrix_get_button_text(lv_event_get_target_obj(e), base->id1);
    lv_draw_fill_dsc_t *fill = lv_draw_task_get_fill_dsc(task);
    if (fill && (int)base->id1 == k->key) {
        fill->color = lv_color_hex(COLOR_PRESSED);
        return;
    }
    if (!t || strcmp(t, k->enter) != 0) {
        return;
    }
    lv_draw_label_dsc_t *label = lv_draw_task_get_label_dsc(task);
    if (fill) {
        fill->color = lv_color_hex(UI_COLOR_ACCENT);
    }
    if (label) {
        label->color = lv_color_white();
    }
}

static void deleted(lv_event_t *e)
{
    keyboard_t *k = lv_event_get_user_data(e);
    lv_obj_delete(k->preview);
    free(k);
}

lv_obj_t *ui_keyboard_create(lv_obj_t *parent, lv_obj_t *textarea, const char *enter)
{
    keyboard_t *k = calloc(1, sizeof(*k));
    lv_obj_t *kb = lv_buttonmatrix_create(parent);
    if (!k) {
        return kb;
    }
    k->textarea = textarea;
    k->enter = enter;
    lv_obj_remove_style_all(kb);
    lv_obj_set_size(kb, UI_SCREEN_W, UI_KEYBOARD_H);
    lv_obj_remove_flag(kb, LV_OBJ_FLAG_CLICK_FOCUSABLE);    // the text keeps its cursor
    lv_obj_set_style_bg_color(kb, lv_color_hex(COLOR_BOARD), 0);
    lv_obj_set_style_bg_opa(kb, LV_OPA_COVER, 0);
    lv_obj_set_style_pad_hor(kb, 4, 0);
    lv_obj_set_style_pad_top(kb, 8, 0);
    lv_obj_set_style_pad_bottom(kb, 14, 0);                 // room for the home bar
    lv_obj_set_style_pad_row(kb, 8, 0);
    lv_obj_set_style_pad_column(kb, 6, 0);

    lv_obj_set_style_radius(kb, 9, LV_PART_ITEMS);
    lv_obj_set_style_bg_color(kb, lv_color_white(), LV_PART_ITEMS);
    lv_obj_set_style_bg_opa(kb, LV_OPA_COVER, LV_PART_ITEMS);
    lv_obj_set_style_text_color(kb, lv_color_hex(UI_COLOR_TEXT), LV_PART_ITEMS);
    lv_obj_set_style_text_font(kb, &ui_font_24, LV_PART_ITEMS);
    lv_obj_set_style_bg_color(kb, lv_color_hex(COLOR_FN), LV_PART_ITEMS | LV_STATE_CHECKED);
    lv_obj_set_style_text_font(kb, &ui_font_20, LV_PART_ITEMS | LV_STATE_CHECKED);

    lv_obj_add_flag(kb, LV_OBJ_FLAG_SEND_DRAW_TASK_EVENTS);
    lv_obj_add_event_cb(kb, draw_key, LV_EVENT_DRAW_TASK_ADDED, k);
    static const lv_event_code_t codes[] = { LV_EVENT_PRESSED, LV_EVENT_PRESSING, LV_EVENT_LONG_PRESSED_REPEAT,
                                             LV_EVENT_RELEASED, LV_EVENT_PRESS_LOST };
    for (int i = 0; i < 5; i++) {
        lv_obj_add_event_cb(kb, touched, codes[i], k);
    }
    lv_obj_remove_flag(kb, LV_OBJ_FLAG_GESTURE_BUBBLE);

    k->key = -1;
    k->preview = lv_obj_create(lv_layer_top());
    lv_obj_remove_style_all(k->preview);
    lv_obj_set_size(k->preview, 52, 56);
    lv_obj_set_style_radius(k->preview, 12, 0);
    lv_obj_set_style_bg_color(k->preview, lv_color_hex(UI_COLOR_ACCENT), 0);
    lv_obj_set_style_bg_opa(k->preview, LV_OPA_COVER, 0);
    lv_obj_remove_flag(k->preview, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_flag(k->preview, LV_OBJ_FLAG_HIDDEN);
    lv_obj_t *letter = lv_label_create(k->preview);
    lv_obj_set_style_text_font(letter, &ui_font_24, 0);
    lv_obj_set_style_text_color(letter, lv_color_white(), 0);
    lv_obj_center(letter);
    lv_obj_add_event_cb(kb, deleted, LV_EVENT_DELETE, k);
    lv_obj_add_state(textarea, LV_STATE_FOCUSED);
    show_page(kb, k, LOWER);
    return kb;
}
