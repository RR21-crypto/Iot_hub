/*
 * On-screen keyboard. See keyboard.h. LVGL's button matrix draws the keys; the touches are
 * handled here, because the matrix types on release and forgets a key when the finger slides.
 */
#include <stdlib.h>
#include <string.h>
#include "src/misc/lv_text_private.h"
#include "src/widgets/buttonmatrix/lv_buttonmatrix_private.h"
#include "ui/gestures.h"
#include "ui/keyboard.h"
#include "ui/ui_common.h"

#define SHIFT       LV_SYMBOL_UP
#define CAPS        LV_SYMBOL_EJECT         // looks like the caps lock sign
#define DEL         LV_SYMBOL_BACKSPACE
#define SPACE       " "
#define JUMP        30              // farther between two samples: another finger, not a slide
#define TWO_THUMBS  120             // too far for even a fast swipe: surely another finger

enum { LETTERS, SYMBOLS, MORE, PAGES };

typedef struct {
    lv_obj_t *textarea;
    const char *enter;
    int page;
    bool upper;                 // shift active on LETTERS page (no map rebuild needed)
    bool caps;                  // caps lock active
    lv_obj_t *preview;          // the letter above the finger (child of kb parent, not layer_top)
    int key;                    // under the finger, -1 = none
    bool pending;               // edge or Enter key: wait for release before acting
    uint32_t gseq;              // gestures_seq() at press time
    lv_point_t press;           // initial touch-down point
    lv_point_t last;
    const char *map[48];        // copy of the page with the right enter sign
} keyboard_t;

#define LAST_ROW(mode)  mode, ",", SPACE, ".", "\r", ""

static const char *const maps[PAGES][46] = {
    [LETTERS] = { "q", "w", "e", "r", "t", "y", "u", "i", "o", "p", "\n",
                  "", "a", "s", "d", "f", "g", "h", "j", "k", "l", "", "\n",
                  SHIFT, "z", "x", "c", "v", "b", "n", "m", DEL, "\n", LAST_ROW("?123") },
    [SYMBOLS] = { "1", "2", "3", "4", "5", "6", "7", "8", "9", "0", "\n",
                  "@", "#", "$", "_", "&", "-", "+", "(", ")", "/", "\n",
                  "=\\<", "*", "\"", "'", ":", ";", "!", "?", DEL, "\n", LAST_ROW("ABC") },
    [MORE] = { "~", "`", "|", "^", "°", "£", "¥", "§", "×", "÷", "\n",
               "=", "\\", "<", ">", "{", "}", "[", "]", "%", "±", "\n",
               "?123", "©", "®", "¡", "¿", "«", "»", "¢", DEL, "\n", LAST_ROW("ABC") },
};

_Static_assert(sizeof(CAPS) == sizeof(SHIFT), "draw_key writes CAPS over SHIFT");

static const char upper_letters[26][2] = {
    "A", "B", "C", "D", "E", "F", "G", "H", "I", "J", "K", "L", "M",
    "N", "O", "P", "Q", "R", "S", "T", "U", "V", "W", "X", "Y", "Z",
};

static bool is_lower_letter(const char *t)
{
    return t && t[0] >= 'a' && t[0] <= 'z' && t[1] == '\0';
}

static void show_page(lv_obj_t *kb, keyboard_t *k, int page)
{
    k->page = page;
    // LVGL ends a map at "", so the gaps beside "a" and "l" are a hidden key with a blank
    int n = 0, last = page == LETTERS ? 38 : 37;
    lv_buttonmatrix_ctrl_t ctrl[48];
    int keys = 0;
    for (int i = 0; i <= last && n < 47; i++) {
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
            c = 3 | LV_BUTTONMATRIX_CTRL_CHECKED;
        }
        k->map[n++] = t;
        if (keys < 48) {
            ctrl[keys++] = c;
        }
    }
    k->map[n] = "";
    lv_buttonmatrix_set_map(kb, k->map);
    lv_buttonmatrix_set_ctrl_map(kb, ctrl);
    k->key = -1;
    k->pending = false;
}

// Redraw only the top 3 letter rows when shift/caps changes (avoids 165 ms full map rebuild)
static void invalidate_letters(lv_obj_t *kb)
{
    lv_area_t a = kb->coords;
    a.y2 = a.y1 + lv_area_get_height(&a) * 3 / 4;
    lv_obj_invalidate_area(kb, &a);
}

/* ---------- text: redraw only the glyph strip that changed ---------- */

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
    if (old[0] == '\0' || (!text && lv_text_get_encoded_length(old) == 1)) {    // the placeholder comes or goes
        if (text) {
            lv_textarea_add_text(ta, text);
        } else {
            lv_textarea_delete_char(ta);
        }
        return;
    }
    uint32_t pos = lv_textarea_get_cursor_pos(ta);
    bool at_end = pos >= lv_text_get_encoded_length(old);
    int scroll = lv_obj_get_scroll_y(ta);
    lv_point_t p1 = cursor_point(label, pos);
    lv_area_t before, after;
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
    lv_point_t p2 = cursor_point(label, lv_textarea_get_cursor_pos(ta));
    int line = lv_font_get_line_height(lv_obj_get_style_text_font(label, 0));
    int line_sp = lv_obj_get_style_text_line_space(label, 0);
    int right_edge = lv_area_get_width(&after) - 12;
    bool near_right = (p1.x >= right_edge) || (p2.x >= right_edge);
    lv_area_t a = after;
    a.y1 = after.y1 + LV_MIN(p1.y, p2.y) - 6;          // the cursor is taller than the line
    a.y2 = at_end ? after.y1 + LV_MAX(p1.y, p2.y) + line + 4 : LV_MAX(before.y2, after.y2) + 4;
    if (near_right || before.y2 > after.y2) {
        // When a line is full, LVGL wraps the cursor onto the next line at after.x1
        a.y2 = LV_MAX(a.y2, after.y1 + LV_MAX(p1.y, p2.y) + 2 * line + line_sp + 6);
        a.y2 = LV_MAX(a.y2, before.y2 + line + 4);
        a.x1 = after.x1 - 4;
        a.x2 = after.x2 + 12;
    } else if (at_end && p1.y == p2.y) {
        // Only the newly added or deleted character + cursor changed on this line
        a.x1 = LV_MAX(after.x1 - 4, after.x1 + LV_MIN(p1.x, p2.x) - 14);
        a.x2 = LV_MIN(after.x2 + 12, after.x1 + LV_MAX(p1.x, p2.x) + 18);
    } else {
        a.x1 -= 4;
        a.x2 += 4;
    }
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
    bool has_old = old >= 0 && old < (int)m->btn_cnt;
    bool has_new = key >= 0 && key < (int)m->btn_cnt;
    if (has_old && has_new) {
        lv_area_t a1 = m->button_areas[old], a2 = m->button_areas[key];
        lv_area_move(&a1, kb->coords.x1, kb->coords.y1);
        lv_area_move(&a2, kb->coords.x1, kb->coords.y1);
        // Merge adjacent keys into one dirty area to cut LVGL per-area dispatch overhead
        if (LV_ABS(a1.x1 - a2.x1) < 110 && LV_ABS(a1.y1 - a2.y1) < 64) {
            lv_area_t u = { LV_MIN(a1.x1, a2.x1), LV_MIN(a1.y1, a2.y1),
                            LV_MAX(a1.x2, a2.x2), LV_MAX(a1.y2, a2.y2) };
            lv_obj_invalidate_area(kb, &u);
            return;
        }
        lv_obj_invalidate_area(kb, &a1);
        lv_obj_invalidate_area(kb, &a2);
    } else if (has_old) {
        lv_area_t a = m->button_areas[old];
        lv_area_move(&a, kb->coords.x1, kb->coords.y1);
        lv_obj_invalidate_area(kb, &a);
    } else if (has_new) {
        lv_area_t a = m->button_areas[key];
        lv_area_move(&a, kb->coords.x1, kb->coords.y1);
        lv_obj_invalidate_area(kb, &a);
    }
}

static void preview_show(lv_obj_t *kb, keyboard_t *k, int key, const char *t)
{
    const lv_area_t *a = &((const lv_buttonmatrix_t *)kb)->button_areas[key];
    lv_obj_t *par = lv_obj_get_parent(kb);
    int pad_l = lv_obj_get_style_pad_left(par, 0);
    int pad_t = lv_obj_get_style_pad_top(par, 0);
    int px = (kb->coords.x1 - par->coords.x1 - pad_l) + (a->x1 + a->x2) / 2 - 26;
    int py = (kb->coords.y1 - par->coords.y1 - pad_t) + a->y1 - 56 - 6;
    lv_label_set_text(lv_obj_get_child(k->preview, 0), t);
    lv_obj_set_pos(k->preview, px, py);
    lv_obj_remove_flag(k->preview, LV_OBJ_FLAG_HIDDEN);
    lv_obj_move_foreground(k->preview);
}

static bool is_enter_key(lv_obj_t *kb, const keyboard_t *k, int key)
{
    const char *t = key < 0 ? NULL : lv_buttonmatrix_get_button_text(kb, key);
    return t && strcmp(t, k->enter) == 0;
}

static void key_down(lv_obj_t *kb, keyboard_t *k, int key, bool show_preview)
{
    const char *t = key < 0 ? NULL : lv_buttonmatrix_get_button_text(kb, key);
    if (!t) {
        return;
    }
    if (strcmp(t, DEL) == 0) {
        edit(k->textarea, NULL);
    } else if (strcmp(t, SHIFT) == 0) {
        if (k->caps) {
            k->caps = false;
            k->upper = false;
        } else if (k->upper) {
            k->caps = true;                     // second tap: caps lock
        } else {
            k->upper = true;
        }
        invalidate_letters(kb);
    } else if (strcmp(t, "?123") == 0) {
        show_page(kb, k, SYMBOLS);
    } else if (strcmp(t, "=\\<") == 0) {
        show_page(kb, k, MORE);
    } else if (strcmp(t, "ABC") == 0) {
        show_page(kb, k, LETTERS);
    } else if (strcmp(t, k->enter) == 0) {
        if (strcmp(t, LV_SYMBOL_NEW_LINE) == 0) {
            edit(k->textarea, "\n");
        } else {
            lv_obj_send_event(kb, LV_EVENT_READY, NULL);    // may delete the keyboard
        }
    } else {
        const char *out = t;
        if (k->page == LETTERS && k->upper && is_lower_letter(t)) {
            out = upper_letters[t[0] - 'a'];
        }
        bool space = strcmp(out, SPACE) == 0;
        if (show_preview && !space) {
            preview_show(kb, k, key, out);
        }
        edit(k->textarea, out);
        if (k->page == LETTERS && k->upper && !k->caps && !space) {
            k->upper = false;
            invalidate_letters(kb);
        }
    }
}

static void touched(lv_event_t *e)
{
    lv_obj_t *kb = lv_event_get_current_target_obj(e);
    keyboard_t *k = lv_event_get_user_data(e);
    lv_point_t p;
    switch (lv_event_get_code(e)) {
    case LV_EVENT_PRESSED: {
        lv_indev_get_point(lv_indev_active(), &p);
        k->press = p;
        k->last = p;
        int key = key_at(kb, &p);
        set_key(kb, k, key);
        if (gestures_in_edge(&p) || is_enter_key(kb, k, key)) {
            k->pending = true;
            k->gseq = gestures_seq();
        } else {
            k->pending = false;
            key_down(kb, k, key, true);
        }
        break;
    }
    case LV_EVENT_PRESSING:
        lv_indev_get_point(lv_indev_active(), &p);
        if (k->pending && k->gseq == gestures_seq()
                && (LV_ABS(p.x - k->last.x) > TWO_THUMBS || LV_ABS(p.y - k->last.y) > TWO_THUMBS)) {
            // Fast typing: the other thumb came down before this key was released, so it counts now
            k->pending = false;
            if (!is_enter_key(kb, k, k->key) || strcmp(k->enter, LV_SYMBOL_NEW_LINE) == 0) {
                key_down(kb, k, k->key, false);
            }
        }
        if (k->pending) {
            if (LV_ABS(p.x - k->press.x) > 24 || LV_ABS(p.y - k->press.y) > 24) {
                k->pending = false;
                set_key(kb, k, -1);
            }
            k->last = p;
            break;
        }
        // Fast typing: the next finger is down before the first one is up
        if (LV_ABS(p.x - k->last.x) > JUMP || LV_ABS(p.y - k->last.y) > JUMP) {
            int key = key_at(kb, &p);
            if (key != k->key) {
                set_key(kb, k, key);
                k->last = p;
                if (is_enter_key(kb, k, key)) {
                    k->pending = true;
                    k->gseq = gestures_seq();
                    k->press = p;
                } else {
                    key_down(kb, k, key, true);
                }
                break;
            }
        }
        k->last = p;
        break;
    case LV_EVENT_LONG_PRESSED_REPEAT: {
        const char *t = k->key < 0 ? NULL : lv_buttonmatrix_get_button_text(kb, k->key);
        if (t && strcmp(t, DEL) == 0) {
            if (k->pending) {
                lv_indev_get_point(lv_indev_active(), &p);
                if (k->gseq != gestures_seq() || LV_ABS(p.x - k->press.x) > 16 || LV_ABS(p.y - k->press.y) > 16) {
                    break;
                }
                k->pending = false;
            }
            edit(k->textarea, NULL);
        }
        break;
    }
    case LV_EVENT_RELEASED: {
        bool fire = k->pending && k->gseq == gestures_seq();
        int key = k->key;
        lv_point_t press = k->press;
        k->pending = false;
        set_key(kb, k, -1);
        lv_obj_add_flag(k->preview, LV_OBJ_FLAG_HIDDEN);
        if (fire && key >= 0) {
            lv_indev_get_point(lv_indev_active(), &p);
            if (LV_ABS(p.x - press.x) <= 24 && LV_ABS(p.y - press.y) <= 24) {
                key_down(kb, k, key, false);        // may delete kb and free k on LV_EVENT_READY
            }
        }
        break;
    }
    default:                    // LV_EVENT_PRESS_LOST
        k->pending = false;
        set_key(kb, k, -1);
        lv_obj_add_flag(k->preview, LV_OBJ_FLAG_HIDDEN);
        break;
    }
}

// Custom draw: pressed highlight, enter accent color, and zero-rebuild uppercase letters.
// label->text is a heap copy that LVGL frees after drawing (text_local): change the characters
// in it, never the pointer.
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
    lv_draw_label_dsc_t *label = lv_draw_task_get_label_dsc(task);

    if (fill && (int)base->id1 == k->key) {
        fill->color = lv_color_hex(ui_palette()->kb_pressed);
    } else if (t && strcmp(t, k->enter) == 0) {
        if (fill) {
            fill->color = lv_color_hex(UI_COLOR_ACCENT);
        }
        if (label) {
            label->color = lv_color_white();
        }
    } else if (t && k->page == LETTERS && k->upper && strcmp(t, SHIFT) == 0) {
        if (fill) {
            fill->color = lv_color_hex(UI_COLOR_ACCENT);
        }
        if (label) {
            label->color = lv_color_white();
            if (k->caps) {
                memcpy((char *)label->text, CAPS, sizeof(CAPS));
            }
        }
    }
    if (label && k->page == LETTERS && k->upper && is_lower_letter(t)) {
        *(char *)label->text = upper_letters[t[0] - 'a'][0];
    }
}

static void preview_deleted(lv_event_t *e)
{
    keyboard_t *k = lv_event_get_user_data(e);
    if (k) {
        k->preview = NULL;
    }
}

static void deleted(lv_event_t *e)
{
    keyboard_t *k = lv_event_get_user_data(e);
    gestures_set_keyboard_open(false);
    if (k->preview) {
        lv_obj_remove_event_cb(k->preview, preview_deleted);
        lv_obj_delete(k->preview);
    }
    free(k);
}

lv_obj_t *ui_keyboard_create(lv_obj_t *parent, lv_obj_t *textarea, const char *enter)
{
    keyboard_t *k = calloc(1, sizeof(*k));
    if (!k) {
        return NULL;
    }
    lv_obj_t *kb = lv_buttonmatrix_create(parent);
    k->textarea = textarea;
    k->enter = enter;
    lv_obj_remove_style_all(kb);
    lv_obj_set_size(kb, UI_SCREEN_W, UI_KEYBOARD_H);
    lv_obj_remove_flag(kb, LV_OBJ_FLAG_CLICK_FOCUSABLE);    // the text keeps its cursor
    const ui_palette_t *pal = ui_palette();
    lv_obj_set_style_bg_color(kb, lv_color_hex(pal->kb_board), 0);
    lv_obj_set_style_bg_opa(kb, LV_OPA_COVER, 0);
    lv_obj_set_style_pad_hor(kb, 4, 0);
    lv_obj_set_style_pad_top(kb, 8, 0);
    lv_obj_set_style_pad_bottom(kb, 14, 0);                 // room for the home bar
    lv_obj_set_style_pad_row(kb, 8, 0);
    lv_obj_set_style_pad_column(kb, 6, 0);

    lv_obj_set_style_radius(kb, 9, LV_PART_ITEMS);
    lv_obj_set_style_bg_color(kb, lv_color_hex(pal->kb_key), LV_PART_ITEMS);
    lv_obj_set_style_bg_opa(kb, LV_OPA_COVER, LV_PART_ITEMS);
    lv_obj_set_style_text_color(kb, lv_color_hex(pal->text), LV_PART_ITEMS);
    lv_obj_set_style_text_font(kb, &ui_font_24, LV_PART_ITEMS);
    lv_obj_set_style_bg_color(kb, lv_color_hex(pal->kb_fn), LV_PART_ITEMS | LV_STATE_CHECKED);
    lv_obj_set_style_text_font(kb, &ui_font_20, LV_PART_ITEMS | LV_STATE_CHECKED);

    lv_obj_add_flag(kb, LV_OBJ_FLAG_SEND_DRAW_TASK_EVENTS);
    lv_obj_add_event_cb(kb, draw_key, LV_EVENT_DRAW_TASK_ADDED, k);
    static const lv_event_code_t codes[] = { LV_EVENT_PRESSED, LV_EVENT_PRESSING, LV_EVENT_LONG_PRESSED_REPEAT,
                                             LV_EVENT_RELEASED, LV_EVENT_PRESS_LOST };
    for (int i = 0; i < 5; i++) {
        lv_obj_add_event_cb(kb, touched, codes[i], k);
    }
    lv_obj_remove_flag(kb, LV_OBJ_FLAG_GESTURE_BUBBLE);

    // Parented to the same container as kb (not layer_top) to avoid full-layer recompositing lag
    k->key = -1;
    k->preview = lv_obj_create(parent);
    lv_obj_remove_style_all(k->preview);
    lv_obj_add_flag(k->preview, LV_OBJ_FLAG_IGNORE_LAYOUT);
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
    lv_obj_add_event_cb(k->preview, preview_deleted, LV_EVENT_DELETE, k);
    lv_obj_set_user_data(kb, k);
    lv_obj_add_event_cb(kb, deleted, LV_EVENT_DELETE, k);
    gestures_set_keyboard_open(true);
    lv_obj_add_state(textarea, LV_STATE_FOCUSED);
    // Start capitalized on an empty multi-line text field (e.g. new note)
    k->upper = (enter && strcmp(enter, LV_SYMBOL_NEW_LINE) == 0
                && textarea && lv_textarea_get_text(textarea)[0] == '\0');
    show_page(kb, k, LETTERS);
    return kb;
}

void ui_keyboard_set_textarea(lv_obj_t *kb, lv_obj_t *textarea)
{
    if (!kb || !textarea) {
        return;
    }
    keyboard_t *k = lv_obj_get_user_data(kb);
    if (!k) {
        return;
    }
    if (k->textarea && k->textarea != textarea) {
        lv_obj_remove_state(k->textarea, LV_STATE_FOCUSED);
    }
    k->textarea = textarea;
    lv_obj_add_state(textarea, LV_STATE_FOCUSED);
}
