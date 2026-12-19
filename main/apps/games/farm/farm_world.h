#pragma once

/*
 * The world of Desa Polos: several screens ("areas") of 15x13 tiles joined at their edges.
 * Walking off an edge that has an exit moves to the neighbouring area. Pure data, no LVGL.
 */

#include <stdint.h>
#include "farm_art.h"

#define WORLD_COLS      15
#define WORLD_ROWS      13

typedef enum {
    AREA_FARM,          // Kebun Mbah (start)
    AREA_LANE,          // Jalan Kenanga: houses for sale
    AREA_TOWN,          // Pusat Kota: crossroads, cars, shop houses
    AREA_ALUN,          // Alun-Alun: town square, mosque, market
    AREA_BEACH,         // Pantai
    AREA_HALL,          // Balai Desa & Sekolah
    AREA_RIVER,         // Sungai & Kolam
    AREA_RANCH,         // Peternakan
    AREA_MINE,          // Tambang & Bukit Keramat
    // shop interiors (entered through a building's door, left over the door mat)
    AREA_IN_MINI,
    AREA_IN_BESI,
    AREA_IN_APOTEK,
    AREA_IN_WARUNG,
    AREA_IN_TANI,
    AREA_COUNT,
} area_id_t;

typedef enum { EXIT_LEFT, EXIT_RIGHT, EXIT_UP, EXIT_DOWN, EXIT_COUNT } exit_side_t;

// A building or big picture drawn over the tiles (its tiles are marked in the map rows)
typedef struct {
    uint8_t tx, ty;             // top-left tile
    uint8_t w, h;               // size in tiles (for taps)
    farm_pix_id_t pix;          // picture (drawn at 2x)
    const char *name;           // shown when tapped; NULL = the farm's own things
    uint8_t inside;             // area behind its door (area_id_t), 0 = cannot be entered
    uint8_t door;               // door column + 1 (0 = the middle column)
} area_thing_t;

// Someone (or some animal) living in an area: wanders around its home tile
typedef enum { NPC_PERSON, NPC_ANIMAL } npc_kind_t;

typedef struct {
    uint8_t kind;               // npc_kind_t
    uint8_t look;               // person: farm_look_t; animal: farm_animal_t
    uint8_t tx, ty;             // home tile
    uint8_t range;              // how far it wanders from home (tiles), 0 = stays
    uint8_t shop;               // shopkeeper of this farm_shop_t, 0 = none
    uint8_t game;               // offers a mini game: opponent id (farm_minigame.h), 0 = none
    uint16_t portrait;          // farm_pix_id_t of a big dialog portrait, 0 = none (small sprite)
    const char *name;           // people only
    const char *lines;          // what they say, lines separated by '|'
} area_npc_t;

typedef struct {
    const char *name;
    /*
     * Ground (walkable): . grass, f flowers, p dirt road, r cobbles, s sand, = bridge, # field,
     * k pavement, asphalt: a plain, | centre line, [ ] left / right edge, ^ _ top / bottom edge,
     * z zebra crossing over a north-south road, q over an east-west road.
     * Blocked: w water, T tree, b bush, R rock, O ore, F fence, W well, h hay, v beehive,
     * g signpost, m mushrooms, o barrel, c cart, l street lamp, n bench, y hydrant, u bin,
     * x post box, e hedge, L traffic light, G road sign, P fruit stall, V vegetable stall,
     * H farm house, S market stall, M mailbox, B shipping box, K building (tap: its name),
     * X other big picture.
     * Inside shops: , floor, D door mat (walk on it to leave); blocked: 0 nothing, I wall,
     * Q floor behind the counter, C counter (talk to the shopkeeper), t table, j stool, Z plant,
     * Y sack.
     * Roads, sand, water and fences join up with their neighbours when drawn.
     */
    const char rows[WORLD_ROWS][WORLD_COLS + 1];
    int8_t exit[EXIT_COUNT];    // neighbouring area per side, -1 = none
    const area_thing_t *things;
    uint8_t thing_count;
    const area_npc_t *npcs;
    uint8_t npc_count;
    int16_t car_lane[2];        // cars: x centre (map px) of the down lane and the up lane, 0 = none
    uint16_t floor;             // inside: floor picture (farm_pix_id_t), 0 = outdoors
    uint16_t wall;              // inside: upper wall picture; the lower wall is the next one
} area_t;

const area_t *world_area(int id);
