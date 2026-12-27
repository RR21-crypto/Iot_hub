/*
 * On-screen keyboard in the style of a phone: big keys, a preview above the finger, one-shot
 * shift (tap twice for caps lock) and two pages with symbols.
 */
#pragma once

#include "lvgl.h"

#define UI_KEYBOARD_H   236

/**
 * @brief Create a keyboard (480 x UI_KEYBOARD_H) that types into `textarea`
 *
 * @param enter symbol on the enter key. LV_SYMBOL_NEW_LINE types a line break; with any other
 *              symbol the key sends LV_EVENT_READY to the keyboard.
 */
lv_obj_t *ui_keyboard_create(lv_obj_t *parent, lv_obj_t *textarea, const char *enter);

/**
 * @brief Redirect an existing keyboard to type into a different textarea
 */
void ui_keyboard_set_textarea(lv_obj_t *kb, lv_obj_t *textarea);
