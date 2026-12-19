/*
 * Tani Santuy mini games on screen: tic-tac-toe, ular tangga and catur against a villager.
 * The rules and bots live in farm_mg.c; this draws the boards and handles taps.
 */
#pragma once

#include <stdint.h>
#include "lvgl.h"

typedef enum { MG_TTT, MG_ULAR, MG_CATUR } farm_mg_kind_t;

typedef struct {
    uint8_t kind;               // farm_mg_kind_t
    const char *name;           // the villager
    uint8_t skill;              // tic-tac-toe: chance (percent) of the best move
    uint8_t depth;              // catur: search depth
    uint8_t noise;              // catur: random centipawns per move (higher = weaker)
    uint32_t nodes;             // catur: thinking limit
    uint16_t reward;            // coins for the first win of the day
} farm_mg_opp_t;

#define FARM_MG_OPP_COUNT   7   // opponent ids are 1..FARM_MG_OPP_COUNT (0 = no game)

const farm_mg_opp_t *farm_mg_opp(int opp);
const char *farm_mg_game_name(int kind);

typedef struct {
    int (*finished)(int opp, int result);   // result 1 won, 0 draw, -1 lost; returns coins given
    void (*leave)(void);                    // the Leave button: close the screen
} farm_mg_cb_t;

/**
 * @brief Build the mini game screen (480 x 448) on `parent` and start a game.
 * @param me / them   pictures of the farmer and the villager (tokens, the side column)
 * @return the screen object (the caller deletes it; call farm_mg_closing() first)
 */
lv_obj_t *farm_mg_open(lv_obj_t *parent, int opp, const lv_image_dsc_t *me, const lv_image_dsc_t *them,
                       const farm_mg_cb_t *cb);

void farm_mg_closing(void);
bool farm_mg_active(void);
void farm_mg_release(void);     // free the board buffer (when the farm closes)

// Tap the board at board coordinates (console tests). Returns false when no game is open.
bool farm_mg_tap(int x, int y);
// Press a button: "roll", "again", "leave"
bool farm_mg_press(const char *name);
// Print the game state (console tests)
void farm_mg_print(void);

// Rule and bot checks (perft, bot timing), run in their own task. Returns the number of failures.
int farm_mg_selftest(void);
