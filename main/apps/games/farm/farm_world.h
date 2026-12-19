#pragma once

/*
 * The world of Desa Polos: several screens ("areas") of 15x11 tiles joined at their edges.
 * Walking off an edge that has an exit moves to the neighbouring area. Pure data, no LVGL.
 */

#include <stdint.h>
#include "farm_art.h"

#define WORLD_COLS      15
#define WORLD_ROWS      11

typedef enum {
    AREA_FARM,          // Kebun Mbah (start)
    AREA_LANE,          // Jalan Kenanga: houses for sale
    AREA_TOWN,          // Pusat Kota: shops
    AREA_BEACH,         // Pantai
    AREA_HALL,          // Balai Desa & Sekolah
    AREA_RIVER,         // Sungai & Kolam
    AREA_RANCH,         // Peternakan
    AREA_MINE,          // Tambang & Bukit Keramat
    AREA_COUNT,
} area_id_t;

typedef enum { EXIT_LEFT, EXIT_RIGHT, EXIT_UP, EXIT_DOWN, EXIT_COUNT } exit_side_t;

// A building or big picture drawn over the tiles (its tiles are marked in the map rows)
typedef struct {
    uint8_t tx, ty;             // top-left tile
    uint8_t w, h;               // size in tiles (for taps)
    farm_pix_id_t pix;          // picture (drawn at 2x)
    const char *name;           // shown when tapped; NULL = the farm's own things
    uint8_t glow;               // 1 = house-style windows that light up at night
} area_thing_t;

typedef struct {
    const char *name;
    /*
     * Tiles: . grass, p path/road, f flowers, T tree, R rock, w water, # field (farm only),
     * H farm house, S market stall, M mailbox, B shipping box, K building, s sand.
     * Walkable: . p f # s
     */
    const char rows[WORLD_ROWS][WORLD_COLS + 1];
    int8_t exit[EXIT_COUNT];    // neighbouring area per side, -1 = none
    const area_thing_t *things;
    uint8_t thing_count;
} area_t;

const area_t *world_area(int id);
