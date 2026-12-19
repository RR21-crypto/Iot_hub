/*
 * Tani Santuy: screen, controls and saving. See farm_game.h.
 *
 * Layout (480 x 448 under the status bar):
 *   top bar   32 px   back, coins, day + time, weather, mail, settings
 *   map      416 px   15 x 13 tiles of 32 px (16 px pixel art drawn 2x) in one canvas
 * The tools live in a bag button over the map: the tool row only opens when it is tapped. The
 * default tool is "auto": it picks dig / water / plant / pick from what the plot needs, and the
 * A button shows which one it will use.
 * Two ways to play, both always on:
 *   joystick + A   walk with the stick, A uses the tool on the tile in front (marked by a frame)
 *   tap            tap a tile: the farmer walks next to it and uses the selected tool
 * The shipping box sells, the market stall buys, the mailbox has letters, the house has settings.
 * Shops in town are entered through their door (tap the building): inside, the shopkeeper behind
 * the counter talks (big portrait), then the shop's panel opens. Work costs stamina; food and
 * jamu give it back, and a new day fills it up.
 *
 * Drawing: the world is drawn once into `world_buf` (only changed tiles are redrawn). Night and
 * rain are not overlays: `canvas_buf` is the world with a colour filter (lookup tables) applied,
 * recomputed only when the light changes. So the screen is one image and moving things (farmer,
 * rain drops) only redraw small areas: an overlay over the whole map made rain drop to 8 FPS.
 */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <time.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_heap_caps.h"
#include "esp_lcd_panel_ops.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "nvs.h"
#include "bsp/esp-bsp.h"
#include "assets/weather_icons.h"
#include "services/bt_svc.h"
#include "services/dev_console.h"
#include "services/time_svc.h"
#include "services/weather_svc.h"
#include "services/wifi_svc.h"
#include "ui/ui_common.h"
#include "farm_art.h"
#include "farm_logic.h"
#include "farm_minigame.h"
#include "farm_world.h"
#include "farm_game.h"

static const char *TAG = "farm";

#define TILE            32
#define MAP_COLS        15
#define MAP_ROWS        13
#define HUD_H           32
#define MAP_W           (MAP_COLS * TILE)
#define MAP_H           (MAP_ROWS * TILE)
#define LOOP_MS         20
#define WALK_PX         4                   // per loop tick: one tile in 160 ms
#define RUN_SPEED       210.0f              // joystick top speed, px per second
#define RAIN_DROPS      22
#define DROP_W          2
#define DROP_H          12
#define DROP_DX         (-2)                // movement per loop tick
#define DROP_DY         11
#define PUSH_MAX_PX     4096                // bigger dirty rectangles go through LVGL
#define JOY_ZONE        200                 // touch area for the floating stick (bottom-left of the map)
#define JOY_SIZE        120                 // ring diameter
#define JOY_KNOB        56
#define JOY_RANGE       42                  // how far the knob moves from the centre
#define JOY_DEAD        6                   // below this the stick is "centred"
#define JOY_START       14                  // the thumb must move this far before a touch becomes the stick
#define BTN_A_SIZE      80
#define BAG_SIZE        56
#define LIGHT_STEPS     16                  // night darkness levels
#define LIGHT_BAND      32                  // rows brought to a new light per loop tick
#define SAVE_EVERY_S    30
#define WEATHER_MAX_AGE_US  (30LL * 60 * 1000000)
#define NVS_NS          "farm"
#define NVS_KEY         "state"
#define NVS_KEY_JOY     "joy"

#define COL_GOLD        0xFFD54F
#define COL_PANEL       0x2A2433

typedef enum { TOOL_AUTO, TOOL_HOE, TOOL_CAN, TOOL_SEEDS, TOOL_BASKET, TOOL_COUNT } tool_t;
typedef enum { DIR_DOWN, DIR_UP, DIR_RIGHT, DIR_LEFT } dir_t;
typedef enum { ACT_NONE, ACT_FIELD, ACT_BIN, ACT_STALL, ACT_MAIL, ACT_HOUSE, ACT_WATER, ACT_BUILDING, ACT_EXIT, ACT_TALK,
               ACT_SHOP } act_t;

static farm_state_t st;
static bool dirty;
static int64_t last_us;
static int64_t acc_us;
static int save_countdown;

static game_exit_cb_t exit_cb;
static lv_obj_t *root;
static lv_obj_t *map_box;
static lv_obj_t *canvas;
static uint16_t *canvas_buf;               // what is shown: world_buf through the light filter
static uint16_t *world_buf;                // the world in daylight
static lv_obj_t *player_img, *player_shadow, *cursor;
static int16_t drop_x[RAIN_DROPS], drop_y[RAIN_DROPS];   // rain is drawn into canvas_buf, not as objects
static uint16_t push_buf[PUSH_MAX_PX];
// loop statistics for "farm fps"
static uint32_t st_ticks, st_busy_max_us, st_gap_max_us;
static uint64_t st_busy_us;
static int64_t st_last_tick_us;
static lv_obj_t *joy_zone, *joy_base, *joy_knob, *btn_a, *img_a;
static float joy_vx, joy_vy;               // stick vector, length 0..1 (0 = centred)
static int joy_cx, joy_cy;                 // stick centre: where the thumb landed (map coordinates)
static int ring_x, ring_y;                 // where the ring is drawn (kept inside the map)
static bool joy_active;                    // the thumb moved: this touch is the stick, not a tap
static bool joy_block;                     // through a door: the stick does nothing until released
static int64_t joy_turn_us;                // a short push only turns the farmer until this time
static lv_obj_t *moon;                     // HUD night icon (clear sky after dark)
static lv_obj_t *shop_msg;                 // feedback line in the stall panel
static lv_obj_t *shop_seed_btn[FARM_CROP_COUNT][2], *shop_up_btn[FARM_UPGRADE_COUNT], *shop_food_btn[FARM_FOOD_COUNT];
static int shop_id;                        // farm_shop_t of the open shop panel
static lv_obj_t *sta_fill;                 // HUD stamina bar
static int64_t move_us;                    // time of the last joystick move
static bool joystick_on = true;
static int light_key = -1;                 // darkness level * 2 + rain, -1 = not drawn yet
static int light_row = MAP_H;              // dusk/dawn: next row to redraw in the new light (MAP_H = done)
static float light_k;                      // 0 day .. 1 night
static uint16_t lut_r[32], lut_g[64], lut_b[32];
static lv_obj_t *lbl_coins, *lbl_time, *img_weather, *btn_mail;
static lv_obj_t *tool_btn[TOOL_COUNT], *tool_img[TOOL_COUNT], *tool_lbl[TOOL_COUNT];
static lv_obj_t *btn_bag, *img_bag_tool, *tool_row;     // bag button, its small tool badge, the tool row
static lv_obj_t *lbl_a;                    // "A" when the A button has no tool to show
static lv_obj_t *panel;
static lv_obj_t *panel_title;
static lv_timer_t *loop_timer;
static uint8_t plot_vis[FARM_PLOTS];
static bool rain_shown;
static int64_t weather_asked_us;

static tool_t tool = TOOL_AUTO;
static farm_crop_t seed_sel = FARM_CROP_CHILI;

// Farmer
static int pl_x, pl_y, pl_tx, pl_ty;       // sprite top-left in map pixels; tile under the feet
static float pl_fx, pl_fy;                 // sub-pixel remainder of joystick movement
static int pl_walked;                      // px walked since the last animation frame
static dir_t pl_dir;
static int pl_frame, pl_anim;
static uint8_t path_x[MAP_COLS * MAP_ROWS], path_y[MAP_COLS * MAP_ROWS];
static int path_len, path_pos;
static act_t pending;
static int pend_tx, pend_ty;
static int pend_exit;                      // exit_side_t for ACT_EXIT

// World
static int area = AREA_FARM;               // area_id_t on screen
static int ret_area, ret_tx, ret_ty;       // inside a shop: where its door is outside
#define GLOW_MAX 16
#define ROAD_CHARS  "a|[]^_zq"      // asphalt pieces, in the order of the road[] pictures
static int16_t glow_xy[GLOW_MAX][2];       // lit window centres in this area (map px)
static int glow_n;

// People, animals and cars of the area on screen (see "people, animals and cars")
#define ACTOR_MAX       16
#define CAR_SPEED       3
#define TALKING         0xFFFF              // wait value: stands still while the dialog is open

typedef enum { AK_PERSON, AK_ANIMAL, AK_CAR } actor_kind_t;

typedef struct {
    const area_npc_t *def;                  // NULL for cars
    uint8_t kind;                           // actor_kind_t
    bool on;                                // cars: on the road
    int16_t x, y;                           // people, animals: their 32x32 tile box; cars: picture top-left
    int8_t gx, gy;                          // tile it stands on or walks to
    int8_t vx, vy;                          // px per tick
    uint8_t steps;                          // ticks left in this step
    uint16_t wait;                          // ticks before the next step (cars: before driving in)
    uint8_t dir;                            // dir_t
    bool flip;                              // facing right (pictures face left)
    uint8_t frame, walked, lane, talks;
    farm_pix_id_t pix;
    int16_t sx, sy, sw, sh;                 // box drawn last time (sw = 0: nothing)
    bool dirty;
} actor_t;

static actor_t actors[ACTOR_MAX];
static int actor_n;
static int talk_actor = -1;                 // who the farmer walks to / talks to
static lv_obj_t *dlg;                       // dialog box
static uint8_t portrait_px[16 * 16 * 4];
static lv_image_dsc_t portrait_dsc;
#define VN_SCALE        3                   // big portraits: 64x72 pixel art shown 3x
static uint8_t *vn_px;                      // big portrait, ARGB8888, already enlarged (PSRAM)
static lv_image_dsc_t vn_dsc;
static lv_obj_t *dlg_pic;                   // big portrait over the dialog box
static uint8_t dlg_shop;                    // the dialog is a shopkeeper's: its shop opens next
static uint8_t dlg_game;                    // the villager offers this mini game next (opponent id)

static void actors_load(void);
static void actors_mark_drawn(void);
static void hud_refresh(void);
static void panel_close(void);
static void open_shop(int shop);
static void open_offer(int game);
static void open_food(void);
static void area_enter(int to, int tx, int ty, int dir);
static void open_settings(void);
static void open_mail(void);
static void open_help(void);
static void open_seed_picker(void);
static void controls_show(void);
static void set_hidden(lv_obj_t *obj, bool hidden);
static void tools_refresh(void);
static void tool_row_close(void);
static void bag_create(void);
static void dialog_close(void);
static int actor_at(int tx, int ty);
static lv_obj_t *plain_obj(lv_obj_t *parent, int x, int y, int w, int h);

/* ======================================================================== save / load */

static bool rtc_epoch(int64_t *out)
{
    struct tm now;
    if (!time_svc_now(&now)) {
        return false;
    }
    *out = (int64_t)mktime(&now);
    return true;
}

static void save(void)
{
    rtc_epoch(&st.saved_epoch);
    nvs_handle_t h;
    if (nvs_open(NVS_NS, NVS_READWRITE, &h) != ESP_OK) {
        return;
    }
    if (nvs_set_blob(h, NVS_KEY, &st, sizeof(st)) == ESP_OK) {
        nvs_commit(h);
        dirty = false;
    }
    nvs_close(h);
}

static void load(void)
{
    nvs_handle_t h;
    size_t len = sizeof(st);
    bool ok = false;
    if (nvs_open(NVS_NS, NVS_READONLY, &h) == ESP_OK) {
        // a smaller blob is an older save: farm_upgrade_save() fills in the new fields
        ok = nvs_get_blob(h, NVS_KEY, &st, &len) == ESP_OK && farm_upgrade_save(&st, len);
        nvs_close(h);
    }
    if (!ok) {
        farm_new(&st);
        dirty = true;
    }
}

/* ======================================================================== world helpers */

static char map_at(int tx, int ty)
{
    if (tx < 0 || ty < 0 || tx >= MAP_COLS || ty >= MAP_ROWS) {
        return 0;
    }
    return world_area(area)->rows[ty][tx];
}

// Field plot index under a tile, only on the farm
static int plot_at(int tx, int ty)
{
    return area == AREA_FARM ? farm_plot_at(tx, ty) : -1;
}

static bool walkable(int tx, int ty)
{
    if (ty == 0) {
        return false;   // top row: the farmer's head would be hidden under the HUD
    }
    char c = map_at(tx, ty);
    return c && strchr(".pf#sr=k,D" ROAD_CHARS, c) != NULL;
}

static bool indoors(void)
{
    return world_area(area)->floor != 0;
}

static bool raining(void)
{
    if (st.rain == FARM_RAIN_ON) {
        return true;
    }
    if (st.rain == FARM_RAIN_OFF) {
        return false;
    }
    weather_t w;
    if (!weather_svc_get(&w)) {
        return false;
    }
    weather_icon_t icon = weather_svc_icon(w.code);
    return icon == WEATHER_ICON_RAIN || icon == WEATHER_ICON_THUNDER;
}

// Hour of day (with fraction) for the light: real clock in real-time mode, game clock otherwise
static float hour_now(int *hh, int *mm)
{
    struct tm now;
    int minutes;
    if (st.mode == FARM_MODE_REAL && time_svc_now(&now)) {
        minutes = now.tm_hour * 60 + now.tm_min;
    } else {
        minutes = farm_minute_of_day(&st);
    }
    *hh = minutes / 60;
    *mm = minutes % 60;
    return minutes / 60.0f;
}

/* ======================================================================== drawing into the canvas */

static inline uint16_t rgb(uint32_t c)
{
    return lv_color_to_u16(lv_color_hex(c));
}

// Copy part of a picture (sx, sy, w, h in picture pixels) 2x enlarged to map pixel px, py
static void put_part(int px, int py, farm_pix_id_t id, int sx, int sy, int w, int h)
{
    const farm_pix_t *p = &farm_pix[id];
    for (int y = 0; y < h; y++) {
        int dy = py + y * 2;
        if (dy < 0 || dy + 1 >= MAP_H) {
            continue;
        }
        const uint16_t *src = p->px + (sy + y) * p->w + sx;
        for (int x = 0; x < w; x++) {
            uint16_t v = src[x];
            int dx = px + x * 2;
            if (v == FARM_KEY || dx < 0 || dx + 1 >= MAP_W) {
                continue;
            }
            uint16_t *d = world_buf + dy * MAP_W + dx;
            d[0] = d[1] = d[MAP_W] = d[MAP_W + 1] = v;
        }
    }
}

static void put_pix(int px, int py, farm_pix_id_t id)
{
    put_part(px, py, id, 0, 0, farm_pix[id].w, farm_pix[id].h);
}

/*
 * Ground that joins up with its neighbours (roads, sand, water). Each set has 13 tiles: the
 * edges and outer corners (TL T TR L C R BL B BR) and inner corners (iTL iTR iBL iBR). A tile is
 * built from four quarters, each picked from its two side neighbours and the diagonal one, so
 * even a road one tile wide gets edges on both sides. split: row where top and bottom quarters
 * meet (water banks are taller than 8 px).
 */
enum { AT_TL, AT_T, AT_TR, AT_L, AT_C, AT_R, AT_BL, AT_B, AT_BR, AT_ITL, AT_ITR, AT_IBL, AT_IBR };

static bool in_set(int tx, int ty, const char *set)
{
    char c = map_at(tx, ty);
    return c == 0 || strchr(set, c) != NULL;      // off the map counts as the same: it goes on
}

static void put_auto(int tx, int ty, farm_pix_id_t base, const char *set, int split)
{
    bool n = in_set(tx, ty - 1, set), s = in_set(tx, ty + 1, set);
    bool e = in_set(tx + 1, ty, set), w = in_set(tx - 1, ty, set);
    int q[4];
    q[0] = n && w ? (in_set(tx - 1, ty - 1, set) ? AT_C : AT_ITL) : n ? AT_L : w ? AT_T : AT_TL;
    q[1] = n && e ? (in_set(tx + 1, ty - 1, set) ? AT_C : AT_ITR) : n ? AT_R : e ? AT_T : AT_TR;
    q[2] = s && w ? (in_set(tx - 1, ty + 1, set) ? AT_C : AT_IBL) : s ? AT_L : w ? AT_B : AT_BL;
    q[3] = s && e ? (in_set(tx + 1, ty + 1, set) ? AT_C : AT_IBR) : s ? AT_R : e ? AT_B : AT_BR;
    int px = tx * TILE, py = ty * TILE;
    put_part(px, py, base + q[0], 0, 0, 8, split);
    put_part(px + 16, py, base + q[1], 8, 0, 8, split);
    put_part(px, py + split * 2, base + q[2], 0, split, 8, 16 - split);
    put_part(px + 16, py + split * 2, base + q[3], 8, split, 8, 16 - split);
}

#define SET_DIRT    "pRO"           // rocks and ore sit on bare earth
#define PROP_CHARS  "lnyuxeLGPV"    // street furniture: stands on pavement when next to it

static bool near_pavement(int tx, int ty)
{
    return map_at(tx - 1, ty) == 'k' || map_at(tx + 1, ty) == 'k' || map_at(tx, ty - 1) == 'k' || map_at(tx, ty + 1) == 'k';
}
#define SET_SAND    "sw="
#define SET_WATER   "w="

static bool near_sand(int tx, int ty)
{
    for (int dy = -1; dy <= 1; dy++) {
        for (int dx = -1; dx <= 1; dx++) {
            if (map_at(tx + dx, ty + dy) == 's') {
                return true;
            }
        }
    }
    return false;
}

static void fill_world(int x0, int y0, int w, int h, uint16_t col)
{
    for (int y = y0; y < y0 + h; y++) {
        for (int x = x0; x < x0 + w; x++) {
            world_buf[y * MAP_W + x] = col;
        }
    }
}

// Inside a shop: nothing (dark), walls, door mat, or floor with a shadow along the room's edge
static void draw_inside(int tx, int ty)
{
    const area_t *ar = world_area(area);
    int px = tx * TILE, py = ty * TILE;
    char c = map_at(tx, ty);
    const uint16_t dark = 0x18A3;       // around the room
    if (c == '0') {
        fill_world(px, py, TILE, TILE, dark);
        return;
    }
    if (c == 'I') {
        put_pix(px, py, (farm_pix_id_t)(ar->wall + (map_at(tx, ty - 1) == 'I' ? 1 : 0)));
        return;
    }
    if (c == 'D') {
        put_pix(px, py, FARM_PIX_DOORMAT);
        return;
    }
    put_pix(px, py, (farm_pix_id_t)ar->floor);
    const uint16_t edge = 0x4208;
    if (map_at(tx - 1, ty) == '0') {
        fill_world(px, py, 6, TILE, edge);
    }
    if (map_at(tx + 1, ty) == '0') {
        fill_world(px + TILE - 6, py, 6, TILE, edge);
    }
    if (map_at(tx, ty + 1) == '0' || map_at(tx, ty + 1) == 'D') {
        fill_world(px, py + TILE - 6, TILE, 6, edge);
    }
    if (map_at(tx, ty - 1) == 'I') {        // shadow of the wall on the floor
        for (int y = py; y < py + 4; y++) {
            for (int x = px; x < px + TILE; x++) {
                uint16_t v = world_buf[y * MAP_W + x];
                world_buf[y * MAP_W + x] = (uint16_t)((v >> 1) & 0x7BEF);
            }
        }
    }
}

static void draw_ground(int tx, int ty)
{
    int px = tx * TILE, py = ty * TILE;
    char c = map_at(tx, ty);
    int plot = plot_at(tx, ty);
    if (indoors()) {
        draw_inside(tx, ty);
    } else if (plot >= 0) {
        const farm_plot_t *p = &st.plots[plot];
        put_pix(px, py, !p->tilled ? FARM_PIX_FIELD : farm_plot_wet(&st, p) ? FARM_PIX_TILLED_WET : FARM_PIX_TILLED);
    } else if (strchr(SET_DIRT, c)) {
        put_auto(tx, ty, FARM_PIX_PATH_0, SET_DIRT, 8);
    } else if (c == 's') {
        put_auto(tx, ty, FARM_PIX_SAND_0, SET_SAND, 8);
    } else if (c == 'w' || c == '=') {
        put_auto(tx, ty, near_sand(tx, ty) ? FARM_PIX_SEA_0 : FARM_PIX_WATER_0, SET_WATER, 10);
        if (c == '=') {
            put_pix(px, py, FARM_PIX_BRIDGE);
        }
    } else if (c == 'r') {
        put_pix(px, py, FARM_PIX_COBBLE);
    } else if (c && strchr(ROAD_CHARS, c)) {
        static const farm_pix_id_t road[] = { FARM_PIX_ROAD, FARM_PIX_ROAD_DASH, FARM_PIX_ROAD_EDGE_L,
            FARM_PIX_ROAD_EDGE_R, FARM_PIX_ROAD_EDGE_T, FARM_PIX_ROAD_EDGE_B, FARM_PIX_ZEBRA_V, FARM_PIX_ZEBRA_H };
        put_pix(px, py, road[strchr(ROAD_CHARS, c) - ROAD_CHARS]);
    } else if (c == 'k' || (c && strchr(PROP_CHARS, c) && near_pavement(tx, ty))) {
        put_pix(px, py, FARM_PIX_PAVEMENT);
    } else if (c == 'f') {
        put_pix(px, py, FARM_PIX_FLOWERS);
    } else {
        put_pix(px, py, (tx * 5 + ty * 3) % 7 == 0 ? FARM_PIX_GRASS1 : FARM_PIX_GRASS0);
    }
}

// Small four-point star (white centre, pale yellow arms) drawn into the world
static void sparkle(int cx, int cy)
{
    static const int8_t pts[][3] = {        // dx, dy, 1 = centre colour
        { 0, 0, 1 }, { -1, 0, 1 }, { 0, -1, 1 }, { -1, -1, 1 },
        { -3, 0, 0 }, { -2, 0, 0 }, { 1, 0, 0 }, { 2, 0, 0 }, { -3, -1, 0 }, { -2, -1, 0 }, { 1, -1, 0 }, { 2, -1, 0 },
        { 0, -3, 0 }, { 0, -2, 0 }, { 0, 1, 0 }, { 0, 2, 0 }, { -1, -3, 0 }, { -1, -2, 0 }, { -1, 1, 0 }, { -1, 2, 0 },
    };
    for (size_t i = 0; i < sizeof(pts) / sizeof(pts[0]); i++) {
        int x = cx + pts[i][0], y = cy + pts[i][1];
        if (x >= 0 && y >= 0 && x < MAP_W && y < MAP_H) {
            world_buf[y * MAP_W + x] = pts[i][2] ? 0xFFFF : 0xFFB3;
        }
    }
}

static void draw_crop(int tx, int ty)
{
    int plot = plot_at(tx, ty);
    if (plot < 0) {
        return;
    }
    const farm_plot_t *p = &st.plots[plot];
    static const farm_pix_id_t young[FARM_CROP_COUNT] = {
        0, FARM_PIX_CHILI2, FARM_PIX_CORN2, FARM_PIX_TOMATO2, FARM_PIX_MELON2 };
    static const farm_pix_id_t ripe[FARM_CROP_COUNT] = {
        0, FARM_PIX_CHILI3, FARM_PIX_CORN3, FARM_PIX_TOMATO3, FARM_PIX_MELON3 };
    switch (farm_plot_stage(p)) {
    case FARM_STAGE_SEED:   put_pix(tx * TILE, ty * TILE, FARM_PIX_SEEDS); break;
    case FARM_STAGE_SPROUT: put_pix(tx * TILE, ty * TILE, FARM_PIX_SPROUT); break;
    case FARM_STAGE_YOUNG:  put_pix(tx * TILE, ty * TILE, young[p->crop]); break;
    case FARM_STAGE_RIPE:
        put_pix(tx * TILE, ty * TILE, ripe[p->crop]);
        sparkle(tx * TILE + 26, ty * TILE + 5);     // "ready to pick" star
        break;
    default: break;
    }
}

// Fence piece from the fences next to it
static farm_pix_id_t fence_pix(int tx, int ty)
{
    bool n = map_at(tx, ty - 1) == 'F', s = map_at(tx, ty + 1) == 'F';
    bool e = map_at(tx + 1, ty) == 'F', w = map_at(tx - 1, ty) == 'F';
    if (e && w) {
        return FARM_PIX_FENCE_H;
    }
    if ((e || w) && !(n || s)) {
        return e ? FARM_PIX_FENCE_HL : FARM_PIX_FENCE_HR;
    }
    if (n && s) {
        return FARM_PIX_FENCE_V;
    }
    if ((n || s) && !(e || w)) {
        return s ? FARM_PIX_FENCE_VT : FARM_PIX_FENCE_VB;
    }
    if (s) {
        return e ? FARM_PIX_FENCE_TL : FARM_PIX_FENCE_TR;
    }
    if (n) {
        return e ? FARM_PIX_FENCE_BL : FARM_PIX_FENCE_BR;
    }
    return FARM_PIX_FENCE_POST;
}

// Single-tile things drawn over the ground
static void draw_object(int tx, int ty)
{
    static const farm_pix_id_t trees[5] = {
        FARM_PIX_TREE_ROUND, FARM_PIX_TREE_ROUND, FARM_PIX_TREE_TALL, FARM_PIX_TREE_TALL, FARM_PIX_TREE_PINE };
    int px = tx * TILE, py = ty * TILE;
    farm_pix_id_t id = FARM_PIX_COUNT;
    switch (map_at(tx, ty)) {
    case 'T': id = trees[(tx * 7 + ty * 13) % 5]; break;
    case 'F': id = fence_pix(tx, ty); break;
    case 'b': id = FARM_PIX_BUSH; break;
    case 'R': id = FARM_PIX_ROCK; break;
    case 'O': id = FARM_PIX_ORE; break;
    case 'W': id = FARM_PIX_WELL; break;
    case 'h': id = FARM_PIX_HAY; break;
    case 'v': id = FARM_PIX_HIVE; break;
    case 'g': id = FARM_PIX_SIGNPOST; break;
    case 'm': id = FARM_PIX_MUSHROOM; break;
    case 'o': id = FARM_PIX_BARREL; break;
    case 'c': id = FARM_PIX_CART; break;
    case 'B': id = FARM_PIX_BIN; break;
    case 'l': put_pix(px, py - TILE, FARM_PIX_LAMP); break;       // the lamp head hangs over the tile above
    case 'n': id = FARM_PIX_BENCH; break;
    case 'y': id = FARM_PIX_HYDRANT; break;
    case 'u': id = FARM_PIX_TRASH; break;
    case 'x': id = FARM_PIX_POSTBOX; break;
    case 'e': id = FARM_PIX_HEDGE; break;
    case 'L': id = FARM_PIX_TRAFFIC; break;
    case 'G': id = FARM_PIX_ROADSIGN; break;
    case 'P': id = FARM_PIX_FRUIT_STALL; break;
    case 'V': id = FARM_PIX_VEG_STALL; break;
    case 'M': id = st.mail_unread ? FARM_PIX_MAILBOX_FLAG : FARM_PIX_MAILBOX; break;
    case 'C': {         // counter: end pieces where it stops
        bool l = map_at(tx - 1, ty) == 'C', r = map_at(tx + 1, ty) == 'C';
        id = !l ? FARM_PIX_COUNTER_L : !r ? FARM_PIX_COUNTER_R : FARM_PIX_COUNTER_M;
        break;
    }
    case 't': id = FARM_PIX_TABLE; break;
    case 'j': id = FARM_PIX_STOOL; break;
    case 'Z': id = FARM_PIX_PLANT; break;
    case 'Y': id = FARM_PIX_SACK; break;
    default: break;
    }
    if (id != FARM_PIX_COUNT) {
        put_pix(px, py, id);
    }
}

/*
 * Light filter. Each colour channel goes through a lookup table: out = in * mul + add (night is
 * darker and bluer, dusk warmer, rain greyer). The house windows glow at night.
 */
#define WIN_GLOW_R      30

static void light_tables(float k, bool rain)
{
    float warm = 4.0f * k * (1.0f - k);                    // strongest in the middle of dusk
    float mul[3] = { 1.0f - 0.58f * k + 0.08f * warm, 1.0f - 0.55f * k, 1.0f - 0.40f * k };
    float add[3] = { 10 * k + 40 * warm, 16 * k + 12 * warm, 56 * k };
    if (rain) {
        for (int c = 0; c < 3; c++) {
            mul[c] *= 0.80f;
            add[c] += c == 2 ? 30 : 16;
        }
    }
    for (int v = 0; v < 64; v++) {
        float g = LV_CLAMP(0, (v * 255 / 63) * mul[1] + add[1], 255);
        lut_g[v] = (uint16_t)(((int)g >> 2) << 5);
        if (v < 32) {
            float r = LV_CLAMP(0, (v * 255 / 31) * mul[0] + add[0], 255);
            float b = LV_CLAMP(0, (v * 255 / 31) * mul[2] + add[2], 255);
            lut_r[v] = (uint16_t)(((int)r >> 3) << 11);
            lut_b[v] = (uint16_t)((int)b >> 3);
        }
    }
}

static inline uint16_t add_light(uint16_t c, int f)      // f: 0..256 of warm lamp light
{
    int r = (c >> 11) + (31 * f >> 8), g = ((c >> 5) & 63) + (50 * f >> 8), b = (c & 31) + (14 * f >> 8);
    return (uint16_t)((LV_MIN(r, 31) << 11) | (LV_MIN(g, 63) << 5) | LV_MIN(b, 31));
}

// Clip a rectangle to the map. Returns false if nothing is left.
static bool clip_rect(int *x0, int *y0, int *w, int *h)
{
    int x1 = LV_MIN(*x0 + *w, MAP_W), y1 = LV_MIN(*y0 + *h, MAP_H);
    *x0 = LV_MAX(*x0, 0);
    *y0 = LV_MAX(*y0, 0);
    *w = x1 - *x0;
    *h = y1 - *y0;
    return *w > 0 && *h > 0;
}

// Copy a rectangle from the world into canvas_buf through the light filter (nothing is redrawn yet)
static void compose(int x0, int y0, int w, int h)
{
    if (!clip_rect(&x0, &y0, &w, &h)) {
        return;
    }
    for (int y = y0; y < y0 + h; y++) {
        const uint16_t *src = world_buf + y * MAP_W + x0;
        uint16_t *dst = canvas_buf + y * MAP_W + x0;
        for (int x = 0; x < w; x++) {
            uint16_t c = src[x];
            dst[x] = lut_r[c >> 11] | lut_g[(c >> 5) & 63] | lut_b[c & 31];
        }
    }
    if (light_k > 0.3f) {      // lit windows and their glow
        for (int i = 0; i < glow_n; i++) {
            int cx = glow_xy[i][0], cy = glow_xy[i][1];
            int gx0 = LV_MAX(x0, cx - WIN_GLOW_R), gx1 = LV_MIN(x0 + w, cx + WIN_GLOW_R);
            int gy0 = LV_MAX(y0, cy - WIN_GLOW_R), gy1 = LV_MIN(y0 + h, cy + WIN_GLOW_R);
            for (int y = gy0; y < gy1; y++) {
                for (int x = gx0; x < gx1; x++) {
                    int dx = x - cx, dy = y - cy;
                    uint16_t *d = canvas_buf + y * MAP_W + x;
                    if (abs(dx) < 6 && abs(dy) < 6) {
                        uint16_t c = world_buf[y * MAP_W + x];
                        // window glass (light blue in daylight) turns warm yellow
                        if ((c & 31) > 24 && ((c >> 11) & 31) > 18) {
                            *d = 0xFEAD;
                            continue;
                        }
                    }
                    int d2 = dx * dx + dy * dy;
                    if (d2 < WIN_GLOW_R * WIN_GLOW_R) {
                        int f = (int)(light_k * 150) * (WIN_GLOW_R * WIN_GLOW_R - d2) / (WIN_GLOW_R * WIN_GLOW_R);
                        *d = add_light(*d, f);
                    }
                }
            }
        }
    }
}

// One rain streak, blended into canvas_buf, only inside the clip rectangle
static void drop_draw(int x, int y, int cx0, int cy0, int cx1, int cy1)
{
    const int dr = 22, dg = 57, db = 31;            // 0xB3E5FC in RGB565 parts
    for (int r = 0; r < DROP_H; r++) {
        int yy = y + r;
        if (yy < cy0 || yy >= cy1) {
            continue;
        }
        int a = 70 + r * 14;                        // faint tail, brighter head (out of 256)
        for (int c = 0; c < DROP_W; c++) {
            int xx = x + c;
            if (xx < cx0 || xx >= cx1) {
                continue;
            }
            uint16_t *d = canvas_buf + yy * MAP_W + xx;
            int sr = *d >> 11, sg = (*d >> 5) & 63, sb = *d & 31;
            sr += (dr - sr) * a >> 8;
            sg += (dg - sg) * a >> 8;
            sb += (db - sb) * a >> 8;
            *d = (uint16_t)(sr << 11 | sg << 5 | sb);
        }
    }
}

static void actors_draw_in(int x0, int y0, int w, int h);

static void drops_draw_in(int x0, int y0, int w, int h)
{
    if (!rain_shown) {
        return;
    }
    for (int i = 0; i < RAIN_DROPS; i++) {
        drop_draw(drop_x[i], drop_y[i], x0, y0, x0 + w, y0 + h);
    }
}

// Copy a rectangle from the world to the screen through the light filter, and redraw it
static void present(int x0, int y0, int w, int h)
{
    compose(x0, y0, w, h);
    if (!clip_rect(&x0, &y0, &w, &h)) {
        return;
    }
    actors_draw_in(x0, y0, w, h);
    drops_draw_in(x0, y0, w, h);
    lv_area_t a;
    lv_obj_get_coords(canvas, &a);
    a.x1 += x0;
    a.y1 += y0;
    a.x2 = a.x1 + w - 1;
    a.y2 = a.y1 + h - 1;
    lv_obj_invalidate_area(canvas, &a);
}

// Is any LVGL object drawn over this part of the map? (absolute screen coordinates)
static bool ui_over(const lv_area_t *a)
{
    if (panel) {
        return true;
    }
    lv_obj_t *parents[3] = { map_box, lv_layer_top(), lv_layer_sys() };
    for (int p = 0; p < 3; p++) {
        uint32_t n = lv_obj_get_child_count(parents[p]);
        for (uint32_t i = 0; i < n; i++) {
            lv_obj_t *c = lv_obj_get_child(parents[p], i);
            if (c == canvas || c == joy_zone || lv_obj_has_flag(c, LV_OBJ_FLAG_HIDDEN)) {
                continue;
            }
            lv_area_t ca;
            lv_obj_get_coords(c, &ca);
            if (a->x1 <= ca.x2 && ca.x1 <= a->x2 && a->y1 <= ca.y2 && ca.y1 <= a->y2) {
                return true;
            }
        }
    }
    return false;
}

/*
 * Show a small changed part of canvas_buf right away by writing it straight to the panel.
 * LVGL would spend about 1.5 ms of fixed cost on every separate area, which made rain slow.
 * canvas_buf stays the truth, so any later LVGL redraw of the map shows the same pixels.
 * Parts under other objects (farmer, buttons, panels) are left to LVGL so those stay on top.
 */
static void push_rect(int x0, int y0, int w, int h)
{
    if (!clip_rect(&x0, &y0, &w, &h)) {
        return;
    }
    lv_area_t m;
    lv_obj_get_coords(canvas, &m);
    lv_area_t a = { m.x1 + x0, m.y1 + y0, m.x1 + x0 + w - 1, m.y1 + y0 + h - 1 };
    if (w * h > PUSH_MAX_PX || ui_over(&a)) {
        lv_obj_invalidate_area(canvas, &a);
        return;
    }
    for (int y = 0; y < h; y++) {
        memcpy(push_buf + y * w, canvas_buf + (y0 + y) * MAP_W + x0, w * sizeof(uint16_t));
    }
    esp_lcd_panel_draw_bitmap(bsp_display_get_panel(), a.x1, a.y1, a.x2 + 1, a.y2 + 1, push_buf);
}

static void redraw_tile(int tx, int ty)
{
    draw_ground(tx, ty);
    draw_crop(tx, ty);
    draw_object(tx, ty);
    present(tx * TILE, ty * TILE, TILE, TILE);
}

static bool band_show;                     // next area: shown in bands, not at once
static bool band_draw;                     // the bands still have to be drawn into the world first
static bool band_wait;                     // skip one tick before the first band

// Lit windows and street lamps of the area (night glow)
static void glow_list(void)
{
    const area_t *ar = world_area(area);
    glow_n = 0;
    for (int ty = 0; ty < MAP_ROWS; ty++) {         // street lamps: the bulb under the lamp head
        for (int tx = 0; tx < MAP_COLS && glow_n < GLOW_MAX; tx++) {
            if (map_at(tx, ty) == 'l') {
                glow_xy[glow_n][0] = (int16_t)(tx * TILE + 8);
                glow_xy[glow_n++][1] = (int16_t)(ty * TILE - TILE + 13);
            }
        }
    }
    for (int i = 0; i < ar->thing_count; i++) {
        const area_thing_t *t = &ar->things[i];
        const int8_t *win = farm_pix[t->pix].win;
        for (int k = 0; k < 4 && win[k] >= 0 && glow_n < GLOW_MAX; k += 2) {     // windows light up at night
            glow_xy[glow_n][0] = (int16_t)(t->tx * TILE + win[k] * 2);
            glow_xy[glow_n++][1] = (int16_t)(t->ty * TILE + win[k + 1] * 2);
        }
    }
}

// Draw one row of tiles into the world, with the parts of lamps and buildings that fall in it
static void draw_band(int ty)
{
    int py = ty * TILE;
    for (int tx = 0; tx < MAP_COLS; tx++) {
        draw_ground(tx, ty);
        draw_crop(tx, ty);
        if (map_at(tx, ty) == 'l') {
            put_part(tx * TILE, py, FARM_PIX_LAMP, 0, 16, 16, 16);     // pole (the head is in the row above)
        } else {
            draw_object(tx, ty);
        }
        if (map_at(tx, ty + 1) == 'l') {
            put_part(tx * TILE, py, FARM_PIX_LAMP, 0, 0, 16, 16);      // head of the lamp below
        }
    }
    const area_t *ar = world_area(area);
    for (int i = 0; i < ar->thing_count; i++) {
        const area_thing_t *t = &ar->things[i];
        const farm_pix_t *p = &farm_pix[t->pix];
        int sy = (ty - t->ty) * 16;
        if (sy < 0 || sy >= p->h) {
            continue;
        }
        put_part(t->tx * TILE, py, t->pix, 0, sy, p->w, LV_MIN(16, p->h - sy));
    }
}

static void draw_all(void)
{
    glow_list();
    if (band_show) {
        band_draw = true;                   // loop_cb draws and shows the new area, one row per tick
        light_row = 0;
    } else {
        band_draw = false;
        for (int ty = 0; ty < MAP_ROWS; ty++) {
            draw_band(ty);
        }
        present(0, 0, MAP_W, MAP_H);
    }
    actors_mark_drawn();
}

static uint8_t plot_visual(int i)
{
    const farm_plot_t *p = &st.plots[i];
    return (uint8_t)(p->tilled | (farm_plot_wet(&st, p) << 1) | (p->crop << 2) | ((farm_plot_stage(p) + 1) << 5));
}

static void refresh_plots(bool force)
{
    for (int i = 0; i < FARM_PLOTS; i++) {
        uint8_t v = plot_visual(i);
        if (force || v != plot_vis[i]) {
            plot_vis[i] = v;
            if (area != AREA_FARM) {
                continue;       // drawn when the farmer comes back
            }
            redraw_tile(FARM_FIELD_X + i % FARM_FIELD_W, FARM_FIELD_Y + i / FARM_FIELD_W);
        }
    }
}

/* ======================================================================== small effects */

static void float_done(lv_anim_t *a)
{
    lv_obj_delete((lv_obj_t *)a->var);
}

static void float_y(void *obj, int32_t v)
{
    lv_obj_set_y(obj, v);
}

static void float_opa(void *obj, int32_t v)
{
    lv_obj_set_style_opa(obj, (lv_opa_t)v, 0);
}

// Text that rises from a tile and fades out
static void float_text(int tx, int ty, const char *text, uint32_t color)
{
    lv_obj_t *lbl = lv_label_create(map_box);
    lv_label_set_text(lbl, text);
    lv_obj_set_style_text_font(lbl, &lv_font_montserrat_20, 0);
    lv_obj_set_style_text_color(lbl, lv_color_hex(color), 0);
    lv_obj_set_style_bg_color(lbl, lv_color_black(), 0);
    lv_obj_set_style_bg_opa(lbl, LV_OPA_60, 0);
    lv_obj_set_style_pad_hor(lbl, 6, 0);
    lv_obj_set_style_radius(lbl, 6, 0);
    lv_obj_update_layout(lbl);
    int w = lv_obj_get_width(lbl);
    int x = tx * TILE + TILE / 2 - w / 2;
    x = x < 6 ? 6 : (x + w > MAP_W - 6 ? MAP_W - 6 - w : x);
    int y = ty * TILE - 10;
    y = y < 2 ? 2 : y;
    lv_obj_set_pos(lbl, x, y);

    lv_anim_t a;
    lv_anim_init(&a);
    lv_anim_set_var(&a, lbl);
    lv_anim_set_exec_cb(&a, float_y);
    lv_anim_set_values(&a, y, y - 28);
    lv_anim_set_duration(&a, 1300);
    lv_anim_set_path_cb(&a, lv_anim_path_ease_out);
    lv_anim_set_completed_cb(&a, float_done);
    lv_anim_start(&a);

    lv_anim_t b;
    lv_anim_init(&b);
    lv_anim_set_var(&b, lbl);
    lv_anim_set_exec_cb(&b, float_opa);
    lv_anim_set_values(&b, LV_OPA_COVER, LV_OPA_TRANSP);
    lv_anim_set_delay(&b, 800);
    lv_anim_set_duration(&b, 500);
    lv_anim_start(&b);
}

static void say(const char *text)
{
    float_text(pl_tx, pl_ty, text, 0xFFFFFF);
}

/* ======================================================================== light and rain */

static void light_refresh(void)
{
    int hh, mm;
    float h = hour_now(&hh, &mm);
    // darkness: 0 by day, dusk 17-19.5, night until 4.5, dawn until 6
    float k;
    if (h >= 6.0f && h < 17.0f) {
        k = 0;
    } else if (h >= 17.0f && h < 19.5f) {
        k = (h - 17.0f) / 2.5f;
    } else if (h >= 4.5f && h < 6.0f) {
        k = 1.0f - (h - 4.5f) / 1.5f;
    } else {
        k = 1.0f;
    }
    bool rain = raining();
    if (indoors()) {                    // lamps on, roof over the head
        k = 0;
        rain = false;
    }
    int level = (int)(k * LIGHT_STEPS + 0.5f);
    int key = level * 2 + rain;
    if (key != light_key) {             // only when the light really changes: redraw the map
        bool first = light_key < 0;
        light_key = key;
        light_k = (float)level / LIGHT_STEPS;
        light_tables(light_k, rain);
        if (first && band_show) {
            light_row = 0;              // a new area appears top to bottom, one band per tick
        } else if (first) {
            present(0, 0, MAP_W, MAP_H);
            light_row = MAP_H;
        } else {
            light_row = 0;              // one band per tick: a whole map at once takes ~75 ms
        }
        lv_obj_set_style_image_recolor(player_img, lv_color_hex(0x0A1038), 0);
        lv_obj_set_style_image_recolor_opa(player_img, (lv_opa_t)(light_k * 120 + (rain ? 30 : 0)), 0);
    }

    if (rain != rain_shown) {
        if (!rain) {                    // wipe the drops off the map
            rain_shown = false;
            for (int i = 0; i < RAIN_DROPS; i++) {
                present(drop_x[i], drop_y[i], DROP_W, DROP_H);
            }
        } else {
            rain_shown = true;
            for (int i = 0; i < RAIN_DROPS; i++) {
                drop_x[i] = (int16_t)lv_rand(0, MAP_W);
                drop_y[i] = (int16_t)lv_rand(0, MAP_H);
            }
            for (int i = 0; i < RAIN_DROPS; i++) {
                present(drop_x[i], drop_y[i], DROP_W, DROP_H);
            }
        }
    }
}

static void rain_step(void)
{
    int16_t ox[RAIN_DROPS], oy[RAIN_DROPS];
    for (int i = 0; i < RAIN_DROPS; i++) {        // 1. wipe every drop
        ox[i] = drop_x[i];
        oy[i] = drop_y[i];
        compose(ox[i], oy[i], DROP_W, DROP_H);
        actors_draw_in(ox[i], oy[i], DROP_W, DROP_H);
    }
    for (int i = 0; i < RAIN_DROPS; i++) {        // 2. move
        drop_x[i] += DROP_DX;
        drop_y[i] += DROP_DY;
        if (drop_y[i] >= MAP_H) {
            drop_y[i] = (int16_t)-lv_rand(DROP_H, 80);
            drop_x[i] = (int16_t)lv_rand(0, MAP_W + 60);
        }
    }
    for (int i = 0; i < RAIN_DROPS; i++) {        // 3. draw every drop at its new place
        drop_draw(drop_x[i], drop_y[i], 0, 0, MAP_W, MAP_H);
    }
    lv_obj_update_layout(map_box);                // up-to-date positions for ui_over()
    for (int i = 0; i < RAIN_DROPS; i++) {        // 4. show old + new place as one rectangle
        if (drop_y[i] < oy[i]) {                  // wrapped to the top
            push_rect(ox[i], oy[i], DROP_W, DROP_H);
            push_rect(drop_x[i], drop_y[i], DROP_W, DROP_H);
        } else {
            push_rect(drop_x[i], oy[i], ox[i] - drop_x[i] + DROP_W, drop_y[i] - oy[i] + DROP_H);
        }
    }
}

/* ======================================================================== the farmer */

static const int dir_dx[4] = { 0, 0, 1, -1 }, dir_dy[4] = { 1, -1, 0, 0 };   // DOWN UP RIGHT LEFT

static act_t act_for(char c)
{
    switch (c) {
    case '#': return ACT_FIELD;
    case 'B': return ACT_BIN;
    case 'S': return ACT_STALL;
    case 'M': return ACT_MAIL;
    case 'H': return ACT_HOUSE;
    case 'w': return ACT_WATER;
    case 'K': return ACT_BUILDING;
    case 'C': return ACT_SHOP;
    default:  return ACT_NONE;
    }
}

static bool seeds_ready(void)
{
    if (st.seeds[seed_sel]) {
        return true;
    }
    for (int c = FARM_CROP_CHILI; c < FARM_CROP_COUNT; c++) {     // the chosen kind ran out: take another
        if (st.seeds[c]) {
            seed_sel = c;
            return true;
        }
    }
    return false;
}

// The tool "auto" uses on a plot: what the plot needs next (basket = nothing to do, just look)
static tool_t auto_tool(const farm_plot_t *p)
{
    if (p->crop && farm_plot_stage(p) == FARM_STAGE_RIPE) {
        return TOOL_BASKET;
    }
    if (!p->tilled) {
        return TOOL_HOE;
    }
    if (!p->crop && seeds_ready()) {
        return TOOL_SEEDS;
    }
    if (!farm_plot_wet(&st, p)) {
        return TOOL_CAN;
    }
    return TOOL_BASKET;
}

// Would the selected tool do something on this field plot?
static bool plot_useful(int tx, int ty)
{
    int i = plot_at(tx, ty);
    if (i < 0) {
        return false;
    }
    const farm_plot_t *p = &st.plots[i];
    if (p->crop && farm_plot_stage(p) == FARM_STAGE_RIPE) {
        return true;        // any tool picks a ripe crop
    }
    switch (tool) {
    case TOOL_AUTO:   return auto_tool(p) != TOOL_BASKET;
    case TOOL_HOE:    return !p->tilled;
    case TOOL_CAN:    return p->tilled && p->wet_until <= st.clock;
    case TOOL_SEEDS:  return p->tilled && !p->crop && st.seeds[seed_sel] > 0;
    case TOOL_BASKET: return p->crop && farm_plot_stage(p) == FARM_STAGE_RIPE;
    default:          return false;
    }
}

// What the A button works on: the tile in front, or the plot the farmer stands on
static act_t a_target(int *tx, int *ty)
{
    int fx = pl_tx + dir_dx[pl_dir], fy = pl_ty + dir_dy[pl_dir];
    if (actor_at(fx, fy) >= 0) {
        *tx = fx;
        *ty = fy;
        return ACT_TALK;
    }
    act_t act = act_for(map_at(fx, fy));
    bool here = map_at(pl_tx, pl_ty) == '#';
    if (act == ACT_FIELD && here && !plot_useful(fx, fy) && plot_useful(pl_tx, pl_ty)) {
        act = ACT_NONE;     // e.g. standing on a ripe crop with the basket: pick this one
    }
    if (act != ACT_NONE) {
        *tx = fx;
        *ty = fy;
        return act;
    }
    if (map_at(pl_tx, pl_ty) == '#') {
        *tx = pl_tx;
        *ty = pl_ty;
        return ACT_FIELD;
    }
    return ACT_NONE;
}

static const lv_image_dsc_t *tool_icon(tool_t t)
{
    switch (t) {
    case TOOL_HOE:    return &farm_img[st.upgrades[FARM_UPGRADE_HOE] ? FARM_IMG_HOE_GOLD : FARM_IMG_HOE];
    case TOOL_CAN:    return &farm_img[st.upgrades[FARM_UPGRADE_CAN] ? FARM_IMG_CAN_GOLD : FARM_IMG_CAN];
    case TOOL_SEEDS:  return &farm_img[FARM_IMG_SEED_CHILI + seed_sel - FARM_CROP_CHILI];
    case TOOL_BASKET: return &farm_img[FARM_IMG_BASKET];
    default:          return &farm_img[FARM_IMG_HAND];
    }
}

// The A button shows what it will do: the tool for the plot in front, a hand for other things
static void a_icon_refresh(void)
{
    if (!img_a) {
        return;
    }
    const lv_image_dsc_t *src = NULL;
    int tx, ty;
    act_t act = path_pos >= path_len ? a_target(&tx, &ty) : ACT_NONE;
    if (act == ACT_FIELD) {
        src = tool_icon(tool == TOOL_AUTO ? auto_tool(&st.plots[plot_at(tx, ty)]) : tool);
    } else if (act != ACT_NONE) {
        src = &farm_img[FARM_IMG_HAND];
    }
    if (src && lv_image_get_src(img_a) != src) {
        lv_image_set_src(img_a, src);
    }
    set_hidden(img_a, src == NULL);
    set_hidden(lbl_a, src != NULL);
}

static void player_place(void)
{
    lv_obj_set_pos(player_img, pl_x, pl_y - 8);
    lv_obj_set_pos(player_shadow, pl_x + 6, pl_y + 24);
    lv_image_set_src(player_img, &farm_img[FARM_IMG_PLAYER_DOWN0 + pl_dir * 2 + pl_frame]);
    // frame around the tile that A would use (only while standing still)
    int tx, ty;
    bool idle = path_pos >= path_len;
    a_icon_refresh();
    if (joystick_on && idle && a_target(&tx, &ty) != ACT_NONE) {
        if (lv_obj_get_x(cursor) != tx * TILE || lv_obj_get_y(cursor) != ty * TILE) {
            lv_obj_set_pos(cursor, tx * TILE, ty * TILE);
        }
        set_hidden(cursor, false);
    } else {
        set_hidden(cursor, true);
    }
}

static void face(int tx, int ty)
{
    int dx = tx - pl_tx, dy = ty - pl_ty;
    if (abs(dx) > abs(dy)) {
        pl_dir = dx > 0 ? DIR_RIGHT : DIR_LEFT;
    } else if (dy != 0) {
        pl_dir = dy > 0 ? DIR_DOWN : DIR_UP;
    }
    player_place();
}

/*
 * Shortest walk (breadth-first search) from the farmer to any goal tile.
 * goals[] marks the tiles that are acceptable end points. Returns false if none can be reached.
 */
static bool find_path(const bool *goals)
{
    static int16_t prev[MAP_COLS * MAP_ROWS];
    static uint8_t queue[MAP_COLS * MAP_ROWS];
    for (int i = 0; i < MAP_COLS * MAP_ROWS; i++) {
        prev[i] = -2;
    }
    int start = pl_ty * MAP_COLS + pl_tx, head = 0, tail = 0, found = -1;
    prev[start] = -1;
    queue[tail++] = start;
    static const int dx[4] = { 1, -1, 0, 0 }, dy[4] = { 0, 0, 1, -1 };
    while (head < tail) {
        int cur = queue[head++];
        if (goals[cur]) {
            found = cur;
            break;
        }
        int cx = cur % MAP_COLS, cy = cur / MAP_COLS;
        for (int d = 0; d < 4; d++) {
            int nx = cx + dx[d], ny = cy + dy[d];
            int n = ny * MAP_COLS + nx;
            if (walkable(nx, ny) && prev[n] == -2) {
                prev[n] = cur;
                queue[tail++] = n;
            }
        }
    }
    if (found < 0) {
        return false;
    }
    int len = 0;
    for (int c = found; c != start; c = prev[c]) {
        len++;
    }
    path_len = len;
    path_pos = 0;
    for (int c = found, i = len - 1; c != start; c = prev[c], i--) {
        path_x[i] = c % MAP_COLS;
        path_y[i] = c / MAP_COLS;
    }
    return true;
}

static void do_action(void);

// Walk to a tile next to (tx, ty) (or onto it if `onto`), then run the pending action
static void walk_to(int tx, int ty, bool onto, act_t act)
{
    static bool goals[MAP_COLS * MAP_ROWS];
    memset(goals, 0, sizeof(goals));
    pending = act;
    pend_tx = tx;
    pend_ty = ty;
    if (onto) {
        goals[ty * MAP_COLS + tx] = true;
    } else {
        // every walkable tile next to the target object (objects can cover several tiles)
        char obj = map_at(tx, ty);
        bool multi = obj == 'H' || obj == 'S' || obj == 'w' || obj == 'K' || obj == 'X' || obj == 'C';
        for (int y = 0; y < MAP_ROWS; y++) {
            for (int x = 0; x < MAP_COLS; x++) {
                bool part = (x == tx && y == ty) || (multi && map_at(x, y) == obj && abs(x - tx) <= 3 && abs(y - ty) <= 3);
                if (!part) {
                    continue;
                }
                static const int dx[4] = { 1, -1, 0, 0 }, dy[4] = { 0, 0, 1, -1 };
                for (int d = 0; d < 4; d++) {
                    if (walkable(x + dx[d], y + dy[d])) {
                        goals[(y + dy[d]) * MAP_COLS + x + dx[d]] = true;
                    }
                }
            }
        }
        // a field plot can also be worked from the plot the farmer stands on
        if (act == ACT_FIELD) {
            goals[ty * MAP_COLS + tx] = true;
        }
    }
    if (goals[pl_ty * MAP_COLS + pl_tx]) {
        path_len = 0;
        do_action();
        return;
    }
    if (!find_path(goals)) {
        pending = ACT_NONE;
        say("Can't get there");
    }
}

static void walk_step(void)
{
    if (path_pos >= path_len) {
        return;
    }
    int gx = path_x[path_pos] * TILE, gy = path_y[path_pos] * TILE;
    int dx = gx - pl_x, dy = gy - pl_y;
    if (dx > 0) {
        pl_dir = DIR_RIGHT;
    } else if (dx < 0) {
        pl_dir = DIR_LEFT;
    } else if (dy > 0) {
        pl_dir = DIR_DOWN;
    } else if (dy < 0) {
        pl_dir = DIR_UP;
    }
    pl_x += dx > 0 ? LV_MIN(dx, WALK_PX) : LV_MAX(dx, -WALK_PX);
    pl_y += dy > 0 ? LV_MIN(dy, WALK_PX) : LV_MAX(dy, -WALK_PX);
    if (++pl_anim >= 4) {
        pl_anim = 0;
        pl_frame ^= 1;
    }
    if (pl_x == gx && pl_y == gy) {
        pl_tx = path_x[path_pos];
        pl_ty = path_y[path_pos];
        path_pos++;
        if (map_at(pl_tx, pl_ty) == 'D') {      // out of the shop
            area_enter(ret_area, ret_tx, ret_ty, DIR_DOWN);
            return;
        }
        if (path_pos >= path_len) {
            pl_frame = 0;
            player_place();
            do_action();
            return;
        }
    }
    player_place();
}

/* ======================================================================== moving between areas */

static bool feet_free(int x, int y);
static void light_refresh(void);

// The building (or other big picture) covering a tile, or NULL
static const area_thing_t *thing_at(int tx, int ty)
{
    const area_t *ar = world_area(area);
    for (int i = 0; i < ar->thing_count; i++) {
        const area_thing_t *t = &ar->things[i];
        if (tx >= t->tx && tx < t->tx + t->w && ty >= t->ty && ty < t->ty + t->h) {
            return t;
        }
    }
    return NULL;
}

static const char *thing_name_at(int tx, int ty)
{
    const area_thing_t *t = thing_at(tx, ty);
    return t ? t->name : NULL;
}

// Big label with the area name that fades out (shown when entering an area)
static void area_banner(void)
{
    lv_obj_t *lbl = lv_label_create(map_box);
    lv_label_set_text(lbl, world_area(area)->name);
    lv_obj_set_style_text_font(lbl, &lv_font_montserrat_24, 0);
    lv_obj_set_style_text_color(lbl, lv_color_white(), 0);
    lv_obj_set_style_bg_color(lbl, lv_color_black(), 0);
    lv_obj_set_style_bg_opa(lbl, LV_OPA_50, 0);
    lv_obj_set_style_pad_hor(lbl, 14, 0);
    lv_obj_set_style_pad_ver(lbl, 4, 0);
    lv_obj_set_style_radius(lbl, 8, 0);
    lv_obj_align(lbl, LV_ALIGN_TOP_MID, 0, 40);
    lv_obj_remove_flag(lbl, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_delete_delayed(lbl, 1400);
}

// Can the farmer leave this area on `side` from where he stands?
static bool at_exit(int side)
{
    const area_t *ar = world_area(area);
    if (ar->exit[side] < 0) {
        return false;
    }
    int fx = (pl_x + 16) / TILE, fy = (pl_y + 25) / TILE;
    switch (side) {
    case EXIT_LEFT:  return pl_x <= -2 && walkable(0, fy);
    case EXIT_RIGHT: return pl_x >= MAP_W - 30 && walkable(MAP_COLS - 1, fy);
    case EXIT_DOWN:  return pl_y >= MAP_H - 32 && walkable(fx, MAP_ROWS - 1);
    case EXIT_UP: {   // the top row is never walked on: leave from row 1 below a road gap
        char c = map_at(fx, 0);
        return pl_y <= TILE - 18 && c && strchr(".pfsrk" ROAD_CHARS, c);
    }
    default:         return false;
    }
}

// Draw the area the farmer has just arrived in
static void area_show(void)
{
    dialog_close();
    tool_row_close();
    actors_load();
    light_key = -1;         // new light tables before drawing
    band_show = true;
    light_refresh();
    draw_all();
    for (int i = 0; i < FARM_PLOTS; i++) {
        plot_vis[i] = plot_visual(i);   // the bands draw the field as it is
    }
    band_show = false;
    player_place();
    area_banner();
    band_wait = true;       // this tick already did the area change: the bands start with the next one
}

// Go into a shop or back out of it: arrive on tile (tx, ty) facing dir
static void area_enter(int to, int tx, int ty, int dir)
{
    area = to;
    path_len = path_pos = 0;
    pending = ACT_NONE;
    pl_tx = tx;
    pl_ty = ty;
    pl_x = tx * TILE;
    pl_y = ty * TILE;
    pl_fx = pl_fy = 0;
    pl_dir = (dir_t)dir;
    pl_frame = 0;
    joy_block = joy_vx != 0 || joy_vy != 0;
    area_show();
}

// Through the door of the building on (tx, ty), if it has an inside
static bool enter_building(int tx, int ty)
{
    const area_thing_t *t = thing_at(tx, ty);
    if (!t || !t->inside) {
        return false;
    }
    // come back out in front of the door (middle of the front), or where the farmer stood
    ret_area = area;
    ret_tx = t->door ? t->tx + t->door - 1 : t->tx + t->w / 2;
    ret_ty = t->ty + t->h;
    if (!walkable(ret_tx, ret_ty)) {
        ret_tx = pl_tx;
        ret_ty = pl_ty;
    }
    area_enter(t->inside, 7, 9, DIR_UP);
    return true;
}

// Go to the neighbouring area, arriving at the matching edge
static void area_go(int side)
{
    int to = world_area(area)->exit[side];
    if (to < 0) {
        return;
    }
    area = to;
    path_len = path_pos = 0;
    pending = ACT_NONE;
    switch (side) {
    case EXIT_LEFT:  pl_x = MAP_W - 32; break;
    case EXIT_RIGHT: pl_x = 0; break;
    case EXIT_DOWN:  pl_y = TILE - 18; break;
    case EXIT_UP:    pl_y = MAP_H - 32; break;
    default: break;
    }
    // if the matching spot is blocked, slide along the edge to the nearest free one
    if (!feet_free(pl_x, pl_y)) {
        bool horiz = side == EXIT_LEFT || side == EXIT_RIGHT;
        for (int d = TILE; d < MAP_W; d += TILE) {
            int a = horiz ? pl_y - d : pl_x - d, b = horiz ? pl_y + d : pl_x + d;
            if (horiz ? feet_free(pl_x, a) : feet_free(a, pl_y)) {
                *(horiz ? &pl_y : &pl_x) = a;
                break;
            }
            if (horiz ? feet_free(pl_x, b) : feet_free(b, pl_y)) {
                *(horiz ? &pl_y : &pl_x) = b;
                break;
            }
        }
    }
    pl_fx = pl_fy = 0;
    pl_tx = (pl_x + 16) / TILE;
    pl_ty = (pl_y + 25) / TILE;
    area_show();
}

/* ======================================================================== joystick and A button */

// Can the farmer's feet (a 16x14 box at the bottom of the 32x32 sprite at x, y) stand here?
static bool feet_free(int x, int y)
{
    int x0 = x + 8, x1 = x + 23, y0 = y + 18, y1 = y + 31;
    if (x < -2 || y < 0 || x > MAP_W - 30 || y1 >= MAP_H) {     // keep the sprite on the map
        return false;
    }
    return walkable(x0 / TILE, y0 / TILE) && walkable(x1 / TILE, y0 / TILE) &&
           walkable(x0 / TILE, y1 / TILE) && walkable(x1 / TILE, y1 / TILE);
}

// Move along one axis by d px. When blocked, slide toward the free lane so the farmer slips
// round corners and through one-tile gaps instead of sticking on an edge.
static bool move_axis(bool horiz, float d)
{
    float *rem = horiz ? &pl_fx : &pl_fy;
    *rem += d;
    int step = (int)*rem;           // whole pixels to move now
    if (step == 0) {
        return false;
    }
    *rem -= step;
    int sgn = step > 0 ? 1 : -1;
    bool moved = false;
    for (int i = 0; i != step; i += sgn) {
        int nx = pl_x + (horiz ? sgn : 0), ny = pl_y + (horiz ? 0 : sgn);
        if (feet_free(nx, ny)) {
            pl_x = nx;
            pl_y = ny;
            moved = true;
            continue;
        }
        // blocked: line up with the lane (tile column or row) the feet are mostly in
        int lane = horiz ? ((pl_y + 25) / TILE) * TILE : ((pl_x + 16) / TILE) * TILE;
        int cur = horiz ? pl_y : pl_x;
        if (lane != cur && feet_free(horiz ? pl_x + sgn : lane, horiz ? lane : pl_y + sgn)) {
            int nudge = lane > cur ? 1 : -1;
            for (int k = abs(step) - i * sgn; k > 0 && cur != lane; k--, cur += nudge) {
                if (!feet_free(horiz ? pl_x : pl_x + nudge, horiz ? pl_y + nudge : pl_y)) {
                    break;
                }
                if (horiz) {
                    pl_y += nudge;
                } else {
                    pl_x += nudge;
                }
                moved = true;
            }
        }
        *rem = 0;
        break;
    }
    return moved;
}

// One loop tick of joystick movement: smooth, eight directions, speed follows the stick
static void joy_move(void)
{
    int64_t now = esp_timer_get_time();
    float dt = move_us ? (now - move_us) / 1e6f : LOOP_MS / 1000.0f;
    move_us = now;
    dt = dt > 0.05f ? 0.05f : dt;
    float len = sqrtf(joy_vx * joy_vx + joy_vy * joy_vy);
    if (len <= 0 || joy_block) {
        return;
    }
    // facing: the stronger axis, with some stickiness so diagonals do not flicker
    float ax = fabsf(joy_vx), ay = fabsf(joy_vy);
    bool keep = (pl_dir == DIR_RIGHT && joy_vx > 0 && ax >= ay * 0.7f) ||
                (pl_dir == DIR_LEFT && joy_vx < 0 && ax >= ay * 0.7f) ||
                (pl_dir == DIR_DOWN && joy_vy > 0 && ay >= ax * 0.7f) ||
                (pl_dir == DIR_UP && joy_vy < 0 && ay >= ax * 0.7f);
    if (!keep) {
        pl_dir = ax > ay ? (joy_vx > 0 ? DIR_RIGHT : DIR_LEFT) : (joy_vy > 0 ? DIR_DOWN : DIR_UP);
    }
    if (now < joy_turn_us) {        // a quick flick only turns, so you can face a tile without stepping
        player_place();
        return;
    }
    float speed = RUN_SPEED * (0.35f + 0.65f * len) * dt;
    int ox = pl_x, oy = pl_y;
    move_axis(true, joy_vx / len * speed);
    move_axis(false, joy_vy / len * speed);
    int moved = abs(pl_x - ox) + abs(pl_y - oy);
    // pushing against an edge with a neighbour: walk into the next area
    int side = pl_dir == DIR_LEFT ? EXIT_LEFT : pl_dir == DIR_RIGHT ? EXIT_RIGHT : pl_dir == DIR_UP ? EXIT_UP : EXIT_DOWN;
    if (at_exit(side)) {
        area_go(side);
        return;
    }
    if (moved) {
        pl_walked += moved;
        if (pl_walked >= 14) {
            pl_walked = 0;
            pl_frame ^= 1;
        }
        pl_tx = (pl_x + 16) / TILE;
        pl_ty = (pl_y + 25) / TILE;
        if (map_at(pl_tx, pl_ty) == 'D') {      // out of the shop
            area_enter(ret_area, ret_tx, ret_ty, DIR_DOWN);
            return;
        }
    } else {
        pl_frame = 0;
    }
    player_place();
}

static void joy_set(float vx, float vy)
{
    bool was = joy_vx != 0 || joy_vy != 0;
    joy_vx = vx;
    joy_vy = vy;
    bool on = vx != 0 || vy != 0;
    if (on && !was) {
        move_us = 0;
        pl_fx = pl_fy = 0;
        if (path_pos < path_len) {      // the stick takes over from a tap walk
            path_len = path_pos = 0;
            pending = ACT_NONE;
        }
    } else if (!on && was) {
        joy_block = false;
        pl_frame = 0;
        player_place();
    }
}

static void joy_ring_at(int cx, int cy)
{
    ring_x = LV_CLAMP(JOY_SIZE / 2, cx, MAP_W - JOY_SIZE / 2);
    ring_y = LV_CLAMP(JOY_SIZE / 2, cy, MAP_H - JOY_SIZE / 2);
    lv_obj_set_pos(joy_base, ring_x - JOY_SIZE / 2, ring_y - JOY_SIZE / 2);
}

// Faint while resting (it sits over part of the field), clear while in use
static void joy_look(bool active)
{
    lv_obj_set_style_bg_opa(joy_base, active ? LV_OPA_20 : LV_OPA_10, 0);
    lv_obj_set_style_border_opa(joy_base, active ? LV_OPA_50 : LV_OPA_30, 0);
    lv_obj_set_style_bg_opa(joy_knob, active ? LV_OPA_60 : LV_OPA_30, 0);
}

static void joy_ring_home(void)
{
    joy_ring_at(JOY_SIZE / 2 + 8, MAP_H - JOY_SIZE / 2 - 8);
    lv_obj_center(joy_knob);
    joy_look(false);
}

static void tap_tile(int tx, int ty);

/*
 * Floating stick. The centre is exactly where the thumb lands (also near the edges), so a press
 * never moves the farmer by itself. A touch that does not move is a normal map tap.
 */
static void joy_event(lv_event_t *e)
{
    lv_event_code_t code = lv_event_get_code(e);
    lv_point_t pt;
    lv_indev_get_point(lv_indev_active(), &pt);
    lv_area_t m;
    lv_obj_get_coords(map_box, &m);
    int x = pt.x - m.x1, y = pt.y - m.y1;

    if (code == LV_EVENT_PRESSED) {
        tool_row_close();
        dialog_close();
        joy_cx = x;
        joy_cy = y;
        joy_active = false;
        joy_ring_at(x, y);
        lv_obj_center(joy_knob);
        return;
    }
    if (code == LV_EVENT_RELEASED || code == LV_EVENT_PRESS_LOST) {
        bool tap = code == LV_EVENT_RELEASED && !joy_active;
        joy_set(0, 0);
        joy_active = false;
        joy_ring_home();
        if (tap && !panel) {
            tap_tile(joy_cx / TILE, joy_cy / TILE);
        }
        return;
    }
    // pressing
    int kx = x - joy_cx, ky = y - joy_cy;
    float len = sqrtf((float)(kx * kx + ky * ky));
    if (!joy_active) {
        if (len < JOY_START) {      // a resting thumb drifts a few px: still a tap
            return;
        }
        joy_active = true;
        joy_look(true);
        joy_turn_us = esp_timer_get_time() + 90000;
    }
    if (len > JOY_RANGE) {
        // thumb went past the ring: drag the centre along so turning back reacts at once
        float over = len - JOY_RANGE;
        joy_cx += (int)(kx / len * over);
        joy_cy += (int)(ky / len * over);
        joy_ring_at(joy_cx, joy_cy);
        kx = x - joy_cx;
        ky = y - joy_cy;
        len = sqrtf((float)(kx * kx + ky * ky));
    }
    // knob under the thumb, kept inside the drawn ring
    int dx = x - ring_x, dy = y - ring_y;
    float dl = sqrtf((float)(dx * dx + dy * dy));
    if (dl > JOY_RANGE) {
        dx = (int)(dx * JOY_RANGE / dl);
        dy = (int)(dy * JOY_RANGE / dl);
    }
    lv_obj_align(joy_knob, LV_ALIGN_CENTER, dx, dy);
    if (len < JOY_DEAD) {
        joy_set(0, 0);
    } else {
        float f = LV_MIN(len, JOY_RANGE) / JOY_RANGE / len;
        joy_set(kx * f, ky * f);
    }
}

static void dialog_next(void);

static void a_clicked(lv_event_t *e)
{
    if (dlg) {
        dialog_next();
        return;
    }
    if (path_pos < path_len) {
        return;     // finish the step first
    }
    act_t act = a_target(&pend_tx, &pend_ty);
    if (act == ACT_NONE) {
        say("Nothing here");
        return;
    }
    if (act == ACT_TALK) {
        talk_actor = actor_at(pend_tx, pend_ty);
    }
    pending = act;
    do_action();
    player_place();
}

static void controls_create(void)
{
    joy_zone = lv_obj_create(map_box);      // invisible touch area for the stick
    lv_obj_remove_style_all(joy_zone);
    lv_obj_set_size(joy_zone, JOY_ZONE, JOY_ZONE);
    lv_obj_set_pos(joy_zone, 0, MAP_H - JOY_ZONE);
    lv_obj_remove_flag(joy_zone, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_remove_flag(joy_zone, LV_OBJ_FLAG_GESTURE_BUBBLE);
    lv_obj_add_flag(joy_zone, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(joy_zone, joy_event, LV_EVENT_PRESSED, NULL);
    lv_obj_add_event_cb(joy_zone, joy_event, LV_EVENT_PRESSING, NULL);
    lv_obj_add_event_cb(joy_zone, joy_event, LV_EVENT_RELEASED, NULL);
    lv_obj_add_event_cb(joy_zone, joy_event, LV_EVENT_PRESS_LOST, NULL);

    joy_base = lv_obj_create(map_box);
    lv_obj_remove_style_all(joy_base);
    lv_obj_set_size(joy_base, JOY_SIZE, JOY_SIZE);
    lv_obj_set_style_radius(joy_base, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_color(joy_base, lv_color_white(), 0);
    lv_obj_set_style_bg_opa(joy_base, LV_OPA_20, 0);
    lv_obj_set_style_border_color(joy_base, lv_color_white(), 0);
    lv_obj_set_style_border_opa(joy_base, LV_OPA_50, 0);
    lv_obj_set_style_border_width(joy_base, 2, 0);
    lv_obj_remove_flag(joy_base, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_remove_flag(joy_base, LV_OBJ_FLAG_CLICKABLE);

    joy_knob = lv_obj_create(joy_base);
    lv_obj_remove_style_all(joy_knob);
    lv_obj_set_size(joy_knob, JOY_KNOB, JOY_KNOB);
    lv_obj_set_style_radius(joy_knob, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_color(joy_knob, lv_color_white(), 0);
    lv_obj_set_style_bg_opa(joy_knob, LV_OPA_60, 0);
    lv_obj_remove_flag(joy_knob, LV_OBJ_FLAG_CLICKABLE);
    joy_ring_home();

    btn_a = lv_button_create(map_box);
    lv_obj_set_size(btn_a, BTN_A_SIZE, BTN_A_SIZE);
    lv_obj_set_pos(btn_a, MAP_W - BTN_A_SIZE - 10, MAP_H - BTN_A_SIZE - 10);
    lv_obj_set_style_radius(btn_a, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_color(btn_a, lv_color_hex(0xF9A825), 0);
    lv_obj_set_style_bg_opa(btn_a, LV_OPA_70, 0);
    lv_obj_set_style_border_color(btn_a, lv_color_white(), 0);
    lv_obj_set_style_border_opa(btn_a, LV_OPA_70, 0);
    lv_obj_set_style_border_width(btn_a, 2, 0);
    lv_obj_set_style_shadow_width(btn_a, 0, 0);
    lv_obj_add_event_cb(btn_a, a_clicked, LV_EVENT_CLICKED, NULL);
    img_a = lv_image_create(btn_a);         // shows what A will do
    lv_obj_center(img_a);
    lbl_a = lv_label_create(btn_a);
    lv_label_set_text(lbl_a, "A");
    lv_obj_set_style_text_font(lbl_a, &lv_font_montserrat_24, 0);
    lv_obj_center(lbl_a);
    bag_create();
}

static void controls_show(void)
{
    if (joystick_on) {
        lv_obj_remove_flag(joy_zone, LV_OBJ_FLAG_HIDDEN);
        lv_obj_remove_flag(joy_base, LV_OBJ_FLAG_HIDDEN);
        lv_obj_remove_flag(btn_a, LV_OBJ_FLAG_HIDDEN);
    } else {
        lv_obj_add_flag(joy_zone, LV_OBJ_FLAG_HIDDEN);
        lv_obj_add_flag(joy_base, LV_OBJ_FLAG_HIDDEN);
        lv_obj_add_flag(btn_a, LV_OBJ_FLAG_HIDDEN);
        joy_set(0, 0);
    }
    // the bag sits above the A button, or in the corner when there is no A button
    lv_obj_set_pos(btn_bag, MAP_W - BAG_SIZE - (joystick_on ? 22 : 10),
                   MAP_H - BAG_SIZE - (joystick_on ? BTN_A_SIZE + 22 : 10));
    tool_row_close();
    player_place();
}


/* ======================================================================== people, animals and cars */

/*
 * Actors are drawn into canvas_buf like the rain (through the light tables, so they get dark at
 * night) and their small dirty rectangles go straight to the panel: an LVGL object each would
 * cost ~1.5 ms per frame per actor.
 */

static farm_pix_id_t actor_pix(const actor_t *a)
{
    if (a->kind == AK_CAR) {
        return a->pix;
    }
    if (a->kind == AK_ANIMAL) {
        return (farm_pix_id_t)(farm_animal_pix[a->def->look] + (a->frame & 1));
    }
    const farm_look_info_t *l = &farm_looks[a->def->look];
    if (!l->walks) {
        return (farm_pix_id_t)l->first;
    }
    int d = a->dir == DIR_DOWN ? 0 : a->dir == DIR_UP ? 1 : 2;
    return (farm_pix_id_t)(l->first + d * 3 + a->frame);
}

static void actor_box(const actor_t *a, int *x, int *y, int *w, int *h)
{
    const farm_pix_t *p = &farm_pix[a->pix];
    *w = p->w * 2;
    *h = p->h * 2;
    if (a->kind == AK_CAR) {
        *x = a->x;
        *y = a->y;
    } else {
        *x = a->x + (TILE - *w) / 2;
        *y = a->y + TILE - 2 - *h;
    }
}

// Draw a picture 2x into canvas_buf through the light tables, clipped to a rectangle
static void put_sprite(int px, int py, farm_pix_id_t id, bool flip, int cx0, int cy0, int cx1, int cy1)
{
    const farm_pix_t *p = &farm_pix[id];
    for (int y = 0; y < p->h; y++) {
        for (int dyy = 0; dyy < 2; dyy++) {
            int dy = py + y * 2 + dyy;
            if (dy < cy0 || dy >= cy1) {
                continue;
            }
            const uint16_t *row = p->px + y * p->w;
            uint16_t *line = canvas_buf + dy * MAP_W;
            for (int x = 0; x < p->w; x++) {
                uint16_t v = row[flip ? p->w - 1 - x : x];
                if (v == FARM_KEY) {
                    continue;
                }
                uint16_t c = lut_r[v >> 11] | lut_g[(v >> 5) & 63] | lut_b[v & 31];
                int dx = px + x * 2;
                if (dx >= cx0 && dx < cx1) {
                    line[dx] = c;
                }
                if (dx + 1 >= cx0 && dx + 1 < cx1) {
                    line[dx + 1] = c;
                }
            }
        }
    }
}

// Draw every actor that touches this rectangle, back to front
static void actors_draw_in(int x0, int y0, int w, int h)
{
    if (!clip_rect(&x0, &y0, &w, &h)) {
        return;
    }
    int order[ACTOR_MAX], bottom[ACTOR_MAX], n = 0;
    for (int i = 0; i < actor_n; i++) {
        actor_t *a = &actors[i];
        if (a->kind == AK_CAR && !a->on) {
            continue;
        }
        int bx, by, bw, bh;
        actor_box(a, &bx, &by, &bw, &bh);
        if (bx >= x0 + w || by >= y0 + h || bx + bw <= x0 || by + bh <= y0) {
            continue;
        }
        int k = n++;
        while (k > 0 && bottom[k - 1] > by + bh) {      // insertion sort by the bottom edge
            order[k] = order[k - 1];
            bottom[k] = bottom[k - 1];
            k--;
        }
        order[k] = i;
        bottom[k] = by + bh;
    }
    for (int k = 0; k < n; k++) {
        actor_t *a = &actors[order[k]];
        int bx, by, bw, bh;
        actor_box(a, &bx, &by, &bw, &bh);
        put_sprite(bx, by, a->pix, a->flip, x0, y0, x0 + w, y0 + h);
    }
}

// Show an actor that moved or changed: old place + new place as one rectangle, straight to the panel
static void actor_show(actor_t *a)
{
    int x, y, w, h;
    bool visible = a->kind != AK_CAR || a->on;
    if (visible) {
        actor_box(a, &x, &y, &w, &h);
    } else {
        x = y = w = h = 0;
    }
    int ux = x, uy = y, uw = w, uh = h;
    if (a->sw) {
        if (!visible) {
            ux = a->sx, uy = a->sy, uw = a->sw, uh = a->sh;
        } else {
            int x1 = LV_MAX(x + w, a->sx + a->sw), y1 = LV_MAX(y + h, a->sy + a->sh);
            ux = LV_MIN(x, a->sx);
            uy = LV_MIN(y, a->sy);
            uw = x1 - ux;
            uh = y1 - uy;
        }
    }
    a->sx = (int16_t)x, a->sy = (int16_t)y, a->sw = (int16_t)w, a->sh = (int16_t)h;
    if (!clip_rect(&ux, &uy, &uw, &uh)) {
        return;
    }
    compose(ux, uy, uw, uh);
    actors_draw_in(ux, uy, uw, uh);
    drops_draw_in(ux, uy, uw, uh);
    push_rect(ux, uy, uw, uh);
}

static int actor_tile_x(const actor_t *a)
{
    return (a->x + TILE / 2) / TILE;
}

static int actor_tile_y(const actor_t *a)
{
    return (a->y + TILE / 2) / TILE;
}

// Person or animal standing on (or stepping onto) a tile, -1 = none
static int actor_at(int tx, int ty)
{
    for (int i = 0; i < actor_n; i++) {
        const actor_t *a = &actors[i];
        if (a->kind != AK_CAR && ((actor_tile_x(a) == tx && actor_tile_y(a) == ty) || (a->gx == tx && a->gy == ty))) {
            return i;
        }
    }
    return -1;
}

static bool actor_can_go(const actor_t *a, int tx, int ty)
{
    char c = map_at(tx, ty);
    bool duck = a->kind == AK_ANIMAL && a->def->look == FARM_ANIMAL_DUCK;
    if (duck ? c != 'w' : (!walkable(tx, ty) || c == '#')) {
        return false;
    }
    if (abs(tx - a->def->tx) > a->def->range || abs(ty - a->def->ty) > a->def->range) {
        return false;
    }
    if (tx == pl_tx && ty == pl_ty) {
        return false;
    }
    for (int i = 0; i < actor_n; i++) {
        if (&actors[i] != a && actors[i].kind != AK_CAR && actors[i].gx == tx && actors[i].gy == ty) {
            return false;
        }
    }
    return true;
}

static void walker_step(actor_t *a)
{
    if (a->steps) {
        a->x += a->vx;
        a->y += a->vy;
        a->steps--;
        if (++a->walked >= 8) {             // next walking frame every 8 px
            a->walked = 0;
            a->frame = a->kind == AK_ANIMAL ? a->frame ^ 1 : (a->frame == 1 ? 2 : 1);
        }
        if (!a->steps) {
            a->frame = 0;
            a->wait = a->wait == TALKING ? TALKING : (uint16_t)lv_rand(40, 220);
        }
        a->dirty = true;
        return;
    }
    if (a->wait) {
        if (a->wait != TALKING) {
            a->wait--;
        }
        if (a->kind == AK_ANIMAL && a->def->look == FARM_ANIMAL_DUCK && a->wait % 24 == 0) {
            a->frame ^= 1;                  // ducks bob on the water
            a->dirty = true;
        }
        return;
    }
    if (a->def->range == 0) {               // stays put, looks around now and then
        static const uint8_t looks[] = { DIR_DOWN, DIR_DOWN, DIR_LEFT, DIR_RIGHT };
        a->dir = looks[lv_rand(0, 3)];
        a->flip = a->dir == DIR_RIGHT;
        a->wait = (uint16_t)lv_rand(150, 400);
        a->dirty = true;
        return;
    }
    int d0 = (int)lv_rand(0, 3);
    for (int k = 0; k < 4; k++) {
        int d = (d0 + k) & 3;
        int nx = a->gx + dir_dx[d], ny = a->gy + dir_dy[d];
        if (actor_can_go(a, nx, ny)) {
            a->gx = (int8_t)nx;
            a->gy = (int8_t)ny;
            a->vx = (int8_t)dir_dx[d];
            a->vy = (int8_t)dir_dy[d];
            a->steps = TILE;
            a->dir = (uint8_t)d;
            if (d == DIR_LEFT || d == DIR_RIGHT) {
                a->flip = d == DIR_RIGHT;
            }
            a->frame = a->kind == AK_ANIMAL ? 1 : 1;
            a->dirty = true;
            return;
        }
    }
    a->wait = 60;
}

// Something in front of a car (farmer, person, animal) within a short distance?
static bool car_blocked(const actor_t *car, int w, int h)
{
    bool down = car->lane == 0;
    int front = down ? car->y + h : car->y;
    int fx0 = pl_x + 8, fx1 = pl_x + 24, fy0 = pl_y + 16, fy1 = pl_y + 32;     // the farmer's feet
    for (int i = -1; i < actor_n; i++) {
        if (i >= 0) {
            const actor_t *o = &actors[i];
            if (o->kind == AK_CAR) {
                continue;
            }
            fx0 = o->x + 6, fx1 = o->x + 26, fy0 = o->y + 12, fy1 = o->y + 32;
        }
        if (fx1 <= car->x - 2 || fx0 >= car->x + w + 2) {
            continue;
        }
        if (down ? (fy1 > front - 6 && fy0 < front + 26) : (fy0 < front + 6 && fy1 > front - 26)) {
            return true;
        }
    }
    return false;
}

static void car_step(actor_t *a)
{
    const area_t *ar = world_area(area);
    if (!a->on) {
        if (a->wait && --a->wait) {
            return;
        }
        bool down = a->lane == 0;                   // wide pictures drive down, narrow ones up
        static const farm_pix_id_t downs[] = { FARM_PIX_TAXI_DOWN, FARM_PIX_CAR_DOWN };
        static const farm_pix_id_t ups[] = { FARM_PIX_TAXI_UP, FARM_PIX_CAR_UP };
        a->pix = (down ? downs : ups)[lv_rand(0, 1)];
        int w = farm_pix[a->pix].w * 2, h = farm_pix[a->pix].h * 2;
        a->x = (int16_t)(ar->car_lane[a->lane] - w / 2);
        a->y = (int16_t)(down ? -h : MAP_H);
        a->on = true;
        a->dirty = true;
        return;
    }
    int w = farm_pix[a->pix].w * 2, h = farm_pix[a->pix].h * 2;
    if (car_blocked(a, w, h)) {
        return;                                     // waits for whoever is in the way
    }
    a->y += a->lane == 0 ? CAR_SPEED : -CAR_SPEED;
    if (a->y > MAP_H || a->y + h < 0) {             // drove off: another one comes later
        a->on = false;
        a->wait = (uint16_t)lv_rand(60, 400);
    }
    a->dirty = true;
}

static void actors_tick(void)
{
    bool any = false;
    for (int i = 0; i < actor_n; i++) {
        actor_t *a = &actors[i];
        if (a->kind == AK_CAR) {
            car_step(a);
        } else {
            walker_step(a);
        }
        if (a->dirty) {
            a->pix = actor_pix(a);
            any = true;
        }
    }
    if (!any) {
        return;
    }
    if (!rain_shown) {
        lv_obj_update_layout(map_box);              // up-to-date positions for ui_over() (rain does it too)
    }
    for (int i = 0; i < actor_n; i++) {
        if (actors[i].dirty) {
            actors[i].dirty = false;
            actor_show(&actors[i]);
        }
    }
}

// The people, animals and car lanes of the area on screen (call before drawing it)
static void actors_load(void)
{
    const area_t *ar = world_area(area);
    actor_n = 0;
    talk_actor = -1;
    for (int i = 0; i < ar->npc_count && actor_n < ACTOR_MAX; i++) {
        const area_npc_t *n = &ar->npcs[i];
        actor_t *a = &actors[actor_n++];
        memset(a, 0, sizeof(*a));
        a->def = n;
        a->kind = n->kind == NPC_ANIMAL ? AK_ANIMAL : AK_PERSON;
        a->gx = (int8_t)n->tx;
        a->gy = (int8_t)n->ty;
        a->x = (int16_t)(n->tx * TILE);
        a->y = (int16_t)(n->ty * TILE);
        a->dir = DIR_DOWN;
        a->flip = (n->tx + n->ty) & 1;
        a->wait = (uint16_t)lv_rand(10, 150);
        a->pix = actor_pix(a);
    }
    for (int l = 0; l < 2 && actor_n < ACTOR_MAX; l++) {
        if (ar->car_lane[l]) {
            actor_t *a = &actors[actor_n++];
            memset(a, 0, sizeof(*a));
            a->kind = AK_CAR;
            a->lane = (uint8_t)l;
            a->pix = FARM_PIX_TAXI_DOWN;
            a->wait = (uint16_t)lv_rand(20, 200);
        }
    }
}

// After a full redraw: remember where every actor is on screen
static void actors_mark_drawn(void)
{
    for (int i = 0; i < actor_n; i++) {
        actor_t *a = &actors[i];
        if (a->kind == AK_CAR && !a->on) {
            a->sw = 0;
            continue;
        }
        int x, y, w, h;
        actor_box(a, &x, &y, &w, &h);
        a->sx = (int16_t)x, a->sy = (int16_t)y, a->sw = (int16_t)w, a->sh = (int16_t)h;
    }
}

/* ---- dialog box with a portrait */

static void dialog_close(void)
{
    if (dlg) {
        lv_obj_delete_async(dlg);
        dlg = NULL;
    }
    if (dlg_pic) {
        lv_obj_delete_async(dlg_pic);
        dlg_pic = NULL;
    }
    dlg_shop = 0;
    dlg_game = 0;
    if (btn_bag) {
        set_hidden(btn_bag, false);
        set_hidden(btn_a, !joystick_on);
    }
    if (talk_actor >= 0 && talk_actor < actor_n && actors[talk_actor].wait == TALKING) {
        actors[talk_actor].wait = 90;               // stays a moment, then walks on
    }
    talk_actor = -1;
}

// Tap on the dialog (or A): a shopkeeper's dialog goes on to the shop, others just close
static void dialog_next(void)
{
    int shop = dlg_shop, game = dlg_game;
    dialog_close();
    if (shop) {
        open_shop(shop);
    } else if (game) {
        open_offer(game);
    }
}

static void dialog_clicked(lv_event_t *e)
{
    dialog_next();
}

// Big portrait (64x72 pixel art) enlarged into an ARGB8888 buffer once per dialog
static bool vn_portrait(farm_pix_id_t id)
{
    const farm_pix_t *p = &farm_pix[id];
    int w = p->w * VN_SCALE, h = p->h * VN_SCALE;
    if (!vn_px) {
        vn_px = heap_caps_malloc(64 * VN_SCALE * 72 * VN_SCALE * 4, MALLOC_CAP_SPIRAM);
        if (!vn_px) {
            return false;
        }
    }
    if (p->w > 64 || p->h > 72) {
        return false;
    }
    for (int y = 0; y < h; y++) {
        const uint16_t *src = p->px + (y / VN_SCALE) * p->w;
        uint8_t *d = vn_px + y * w * 4;
        for (int x = 0; x < w; x++, d += 4) {
            uint16_t v = src[x / VN_SCALE];
            if (v == FARM_KEY) {
                d[0] = d[1] = d[2] = d[3] = 0;
            } else {
                d[0] = (uint8_t)((v & 31) << 3);
                d[1] = (uint8_t)(((v >> 5) & 63) << 2);
                d[2] = (uint8_t)((v >> 11) << 3);
                d[3] = 255;
            }
        }
    }
    vn_dsc = (lv_image_dsc_t){ .header = { .magic = LV_IMAGE_HEADER_MAGIC, .cf = LV_COLOR_FORMAT_ARGB8888,
        .w = (uint32_t)w, .h = (uint32_t)h, .stride = (uint32_t)w * 4 }, .data_size = (uint32_t)(w * h * 4), .data = vn_px };
    return true;
}

// Line number `k` (wrapping) of a '|' separated list
static void nth_line(const char *lines, int k, char *out, size_t size)
{
    int count = 1;
    for (const char *c = lines; *c; c++) {
        count += *c == '|';
    }
    k %= count;
    const char *start = lines;
    while (k-- > 0) {
        start = strchr(start, '|') + 1;
    }
    const char *end = strchr(start, '|');
    size_t len = end ? (size_t)(end - start) : strlen(start);
    len = LV_MIN(len, size - 1);
    memcpy(out, start, len);
    out[len] = 0;
}

// Small portrait: the front picture of a look, 16x16 ARGB8888 (shown enlarged without smoothing)
static void small_portrait(int look)
{
    const farm_pix_t *p = &farm_pix[farm_looks[look].first];
    for (int i = 0; i < 16 * 16; i++) {
        uint16_t v = i < p->w * p->h ? p->px[i] : FARM_KEY;
        uint8_t *d = portrait_px + i * 4;
        if (v == FARM_KEY) {
            d[0] = d[1] = d[2] = d[3] = 0;
        } else {
            d[0] = (uint8_t)((v & 31) << 3);
            d[1] = (uint8_t)(((v >> 5) & 63) << 2);
            d[2] = (uint8_t)((v >> 11) << 3);
            d[3] = 255;
        }
    }
    portrait_dsc = (lv_image_dsc_t){ .header = { .magic = LV_IMAGE_HEADER_MAGIC, .cf = LV_COLOR_FORMAT_ARGB8888,
        .w = 16, .h = 16, .stride = 16 * 4 }, .data_size = sizeof(portrait_px), .data = portrait_px };
}

static void dialog_open(actor_t *a)
{
    dialog_close();
    bool vn = a->def->portrait && vn_portrait((farm_pix_id_t)a->def->portrait);
    small_portrait(a->def->look);

    set_hidden(btn_bag, true);
    set_hidden(btn_a, true);
    tool_row_close();
    dlg = lv_obj_create(map_box);
    lv_obj_remove_style_all(dlg);
    lv_obj_set_size(dlg, MAP_W - 16, 112);
    lv_obj_set_pos(dlg, 8, MAP_H - 120);
    lv_obj_set_style_bg_color(dlg, lv_color_hex(COL_PANEL), 0);
    lv_obj_set_style_bg_opa(dlg, LV_OPA_COVER, 0);
    lv_obj_set_style_border_color(dlg, lv_color_hex(COL_GOLD), 0);
    lv_obj_set_style_border_width(dlg, 2, 0);
    lv_obj_set_style_radius(dlg, 12, 0);
    lv_obj_remove_flag(dlg, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(dlg, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(dlg, dialog_clicked, LV_EVENT_CLICKED, NULL);

    int text_x = 112;
    if (vn) {
        // visual novel style: the portrait stands on the left, over the box
        text_x = 64 * VN_SCALE - 2;
        dlg_pic = lv_image_create(map_box);
        lv_image_set_src(dlg_pic, &vn_dsc);
        lv_obj_set_pos(dlg_pic, 0, MAP_H - (int)vn_dsc.header.h);
        lv_obj_remove_flag(dlg_pic, LV_OBJ_FLAG_CLICKABLE);
    } else {
        lv_obj_t *frame = plain_obj(dlg, 10, 12, 88, 88);
        lv_obj_set_style_bg_color(frame, lv_color_hex(0x8ECF7A), 0);
        lv_obj_set_style_bg_opa(frame, LV_OPA_COVER, 0);
        lv_obj_set_style_radius(frame, 10, 0);
        lv_obj_t *img = lv_image_create(frame);
        lv_image_set_src(img, &portrait_dsc);
        lv_image_set_antialias(img, false);
        lv_image_set_scale(img, 5 * 256);
        lv_obj_center(img);
    }

    lv_obj_t *name = lv_label_create(dlg);
    lv_label_set_text(name, a->def->name);
    lv_obj_set_style_text_font(name, &lv_font_montserrat_20, 0);
    lv_obj_set_style_text_color(name, lv_color_hex(COL_GOLD), 0);
    lv_obj_set_pos(name, text_x, 8);
    char line[160];
    nth_line(a->def->lines, a->talks++, line, sizeof(line));
    lv_obj_t *text = lv_label_create(dlg);
    lv_obj_set_width(text, MAP_W - 16 - text_x - 12);
    lv_label_set_long_mode(text, LV_LABEL_LONG_MODE_WRAP);
    lv_label_set_text(text, line);
    lv_obj_set_pos(text, text_x, 36);
    if (a->def->shop || a->def->game) {     // shopkeepers and players: a hint that more comes next
        dlg_shop = a->def->shop;
        dlg_game = a->def->game;
        lv_obj_t *more = lv_label_create(dlg);
        lv_label_set_text(more, LV_SYMBOL_RIGHT);
        lv_obj_set_style_text_color(more, lv_color_hex(COL_GOLD), 0);
        lv_obj_align(more, LV_ALIGN_BOTTOM_RIGHT, -10, -6);
    }
}

// Talk to a person, pet an animal
static void talk_to(int idx)
{
    actor_t *a = &actors[idx];
    int ax = actor_tile_x(a), ay = actor_tile_y(a);
    if (abs(ax - pl_tx) + abs(ay - pl_ty) > (a->kind == AK_PERSON && a->def->shop ? 4 : 2)) {
        return;
    }
    face(ax, ay);
    if (a->kind == AK_ANIMAL) {
        static const char *const sounds[FARM_ANIMAL_COUNT] = { "Cluck!", "Moo~", "Meow", "Quack!" };
        float_text(ax, ay, sounds[a->def->look], 0xFFFFFF);
        return;
    }
    // turn to the farmer and wait while the dialog is open
    int dx = pl_tx - ax, dy = pl_ty - ay;
    a->dir = abs(dx) > abs(dy) ? (dx > 0 ? DIR_RIGHT : DIR_LEFT) : (dy < 0 ? DIR_UP : DIR_DOWN);
    a->flip = a->dir == DIR_RIGHT;
    a->wait = TALKING;
    a->pix = actor_pix(a);
    lv_obj_update_layout(map_box);
    actor_show(a);
    talk_actor = idx;
    dialog_open(a);
}

/* ======================================================================== actions */

static void use_tool_on_field(int tx, int ty)
{
    int plot = farm_plot_at(tx, ty);
    farm_plot_t *p = &st.plots[plot];
    face(tx, ty);

    // Anything ripe is harvested, whatever the tool
    farm_crop_t got = farm_harvest(&st, plot);
    if (got != FARM_CROP_NONE) {
        char t[32];
        snprintf(t, sizeof(t), "+1 %s", farm_crop_info(got)->name);
        float_text(tx, ty, t, COL_GOLD);
        dirty = true;
        refresh_plots(false);
        tools_refresh();
        return;
    }

    tool_t t = tool == TOOL_AUTO ? auto_tool(p) : tool;
    if (tool == TOOL_AUTO && t == TOOL_BASKET && p->tilled && !p->crop) {
        say("No seeds: visit the stall");
        return;
    }
    if (t == TOOL_SEEDS) {
        seeds_ready();
    }
    int hoe_cost = st.upgrades[FARM_UPGRADE_HOE] ? 4 : 2, can_cost = st.upgrades[FARM_UPGRADE_CAN] ? 2 : 1;
    switch (t) {
    case TOOL_HOE:
        if (p->tilled) {
            say(p->crop ? "Something grows here" : "Already dug");
        } else if (st.stamina < hoe_cost) {
            say("Too tired! Eat or drink jamu");
        } else if (farm_dig(&st, plot)) {
            farm_tire(&st, hoe_cost);
            float_text(tx, ty, "Dug!", 0xFFFFFF);
            hud_refresh();
        }
        break;
    case TOOL_CAN:
        if (!p->tilled) {
            say("Dig it first");
        } else if (farm_plot_wet(&st, p) && !st.upgrades[FARM_UPGRADE_CAN]) {
            say("Still wet");
        } else if (st.stamina < can_cost) {
            say("Too tired! Eat or drink jamu");
        } else if (farm_water(&st, plot)) {
            farm_tire(&st, can_cost);
            float_text(tx, ty, "Watered", 0x81D4FA);
            hud_refresh();
        } else {
            say("Still wet");
        }
        break;
    case TOOL_SEEDS:
        if (!p->tilled) {
            say("Dig it first");
        } else if (p->crop) {
            say("Something grows here");
        } else if (st.seeds[seed_sel] == 0) {
            say("No seeds: visit the stall");
        } else if (farm_plant(&st, plot, seed_sel)) {
            float_text(tx, ty, "Planted", 0xC5E1A5);
            if (!farm_plot_wet(&st, p)) {
                say("Now water it!");
            }
        }
        break;
    case TOOL_BASKET:
    default:
        if (p->crop) {
            char t[48];
            snprintf(t, sizeof(t), "%s %d%%%s", farm_crop_info(p->crop)->name, farm_plot_percent(p),
                     farm_plot_wet(&st, p) ? "" : ", thirsty");
            float_text(tx, ty, t, 0xFFFFFF);
        } else {
            say("Nothing to pick");
        }
        break;
    }
    dirty = true;
    refresh_plots(false);
    tools_refresh();
}

static void do_action(void)
{
    act_t act = pending;
    pending = ACT_NONE;
    switch (act) {
    case ACT_FIELD:
        use_tool_on_field(pend_tx, pend_ty);
        break;
    case ACT_BIN: {
        face(pend_tx, pend_ty);
        uint32_t got = farm_sell_all(&st);
        if (got) {
            char t[24];
            snprintf(t, sizeof(t), "+%lu coins", (unsigned long)got);
            float_text(pend_tx, pend_ty, t, COL_GOLD);
            dirty = true;
            save();
            hud_refresh();
            tools_refresh();
        } else {
            say("Basket is empty");
        }
        break;
    }
    case ACT_STALL:
        face(pend_tx, pend_ty);
        open_shop(FARM_SHOP_STALL);
        break;
    case ACT_SHOP: {            // the counter: talk to whoever keeps the shop
        face(pend_tx, pend_ty);
        for (int i = 0; i < actor_n; i++) {
            if (actors[i].kind == AK_PERSON && actors[i].def->shop) {
                talk_to(i);
                break;
            }
        }
        break;
    }
    case ACT_MAIL:
        face(pend_tx, pend_ty);
        open_mail();
        break;
    case ACT_HOUSE:
        face(pend_tx, pend_ty);
        open_settings();
        break;
    case ACT_WATER:
        face(pend_tx, pend_ty);
        say("Fish? Maybe next season");
        break;
    case ACT_BUILDING: {
        face(pend_tx, pend_ty);
        if (enter_building(pend_tx, pend_ty)) {
            break;
        }
        const char *n = thing_name_at(pend_tx, pend_ty);
        char t[48];
        if (n && strncmp(n, "Masjid", 6) == 0) {
            snprintf(t, sizeof(t), "%s: a quiet, peaceful place", n);
        } else if (n && strncmp(n, "House", 5) == 0) {
            snprintf(t, sizeof(t), "%s: save up for it!", n);
        } else {
            snprintf(t, sizeof(t), "%s: opening soon", n ? n : "Closed");
        }
        say(t);
        break;
    }
    case ACT_EXIT:
        area_go(pend_exit);
        break;
    case ACT_TALK:
        if (talk_actor >= 0) {
            talk_to(talk_actor);
        }
        break;
    default:
        break;
    }
}

static void tap_tile(int tx, int ty)
{
    const area_t *ar = world_area(area);
    int side = -1;      // tapping a walkable edge tile with a neighbour behind it: go there
    if (tx == 0 && ar->exit[EXIT_LEFT] >= 0 && walkable(tx, ty)) {
        side = EXIT_LEFT;
    } else if (tx == MAP_COLS - 1 && ar->exit[EXIT_RIGHT] >= 0 && walkable(tx, ty)) {
        side = EXIT_RIGHT;
    } else if (ty == MAP_ROWS - 1 && ar->exit[EXIT_DOWN] >= 0 && walkable(tx, ty)) {
        side = EXIT_DOWN;
    } else if (ty == 0 && ar->exit[EXIT_UP] >= 0 && map_at(tx, 0) && strchr(".pfsrk" ROAD_CHARS, map_at(tx, 0))) {
        side = EXIT_UP;
    }
    if (ty == 0 && act_for(map_at(tx, ty)) == ACT_NONE) {
        ty = 1;         // the top row cannot be walked on: go to the tile below it
    }
    if (path_pos < path_len) {
        // already walking: change of plan, continue from the nearest tile
        pl_tx = (pl_x + TILE / 2) / TILE;
        pl_ty = (pl_y + TILE / 2) / TILE;
        pl_x = pl_tx * TILE;
        pl_y = pl_ty * TILE;
        path_len = path_pos = 0;
        pending = ACT_NONE;
        player_place();
    }
    if (side >= 0) {
        pend_exit = side;
        walk_to(tx, ty, true, ACT_EXIT);
        return;
    }
    int who = actor_at(tx, ty);
    if (who >= 0 && actors[who].kind == AK_PERSON && actors[who].def->shop) {
        walk_to(tx, ty + 1, false, ACT_SHOP);   // behind the counter: walk up to the counter
        return;
    }
    if (who >= 0) {
        talk_actor = who;
        if (actors[who].wait != TALKING && actors[who].kind == AK_PERSON) {
            actors[who].wait = LV_MAX(actors[who].wait, 400);     // waits for the farmer (finishes its step)
        }
        walk_to(actor_tile_x(&actors[who]), actor_tile_y(&actors[who]), false, ACT_TALK);
        return;
    }
    switch (map_at(tx, ty)) {
    case '#': walk_to(tx, ty, false, ACT_FIELD); break;
    case 'K': walk_to(tx, ty, false, ACT_BUILDING); break;
    case 'C': walk_to(tx, ty, false, ACT_SHOP); break;
    case 'B': walk_to(tx, ty, false, ACT_BIN); break;
    case 'S': walk_to(tx, ty, false, ACT_STALL); break;
    case 'M': walk_to(tx, ty, false, ACT_MAIL); break;
    case 'H': walk_to(tx, ty, false, ACT_HOUSE); break;
    case 'w': walk_to(tx, ty, false, ACT_WATER); break;
    default:
        if (walkable(tx, ty)) {
            walk_to(tx, ty, true, ACT_NONE);
        }
        break;      // trees, rocks, fences...
    }
}

static void canvas_clicked(lv_event_t *e)
{
    if (panel) {
        return;
    }
    if (tool_row) {         // a tap next to the open tool row just closes it
        tool_row_close();
        return;
    }
    if (dlg) {
        dialog_next();
        return;
    }
    lv_point_t pt;
    lv_indev_get_point(lv_indev_active(), &pt);
    lv_area_t a;
    lv_obj_get_coords(canvas, &a);
    int tx = (pt.x - a.x1) / TILE, ty = (pt.y - a.y1) / TILE;
    if (tx >= 0 && ty >= 0 && tx < MAP_COLS && ty < MAP_ROWS) {
        tap_tile(tx, ty);
    }
}

/* ======================================================================== top bar and tool bar */

static void set_hidden(lv_obj_t *obj, bool hidden)
{
    if (lv_obj_has_flag(obj, LV_OBJ_FLAG_HIDDEN) != hidden) {
        if (hidden) {
            lv_obj_add_flag(obj, LV_OBJ_FLAG_HIDDEN);
        } else {
            lv_obj_remove_flag(obj, LV_OBJ_FLAG_HIDDEN);
        }
    }
}

static void set_text_if_changed(lv_obj_t *lbl, const char *text)
{
    if (strcmp(lv_label_get_text(lbl), text) != 0) {
        lv_label_set_text(lbl, text);
    }
}

static void hud_refresh(void)
{
    char t[32];
    snprintf(t, sizeof(t), "%lu", (unsigned long)st.coins);
    set_text_if_changed(lbl_coins, t);
    int hh, mm;
    hour_now(&hh, &mm);
    snprintf(t, sizeof(t), "Day %d %02d:%02d", farm_day(&st), hh, mm);
    set_text_if_changed(lbl_time, t);
    int sw = st.stamina * 44 / FARM_STAMINA_MAX;
    if (lv_obj_get_width(sta_fill) != sw) {
        lv_obj_set_width(sta_fill, LV_MAX(sw, 1));
        lv_obj_set_style_bg_color(sta_fill, lv_color_hex(st.stamina > 50 ? 0x8BC34A : st.stamina > 20 ? 0xFFCA28 : 0xEF5350), 0);
    }

    const lv_image_dsc_t *icon = NULL;
    weather_t w;
    if (st.rain == FARM_RAIN_ON) {
        icon = &weather_icon_rain;
    } else if (st.rain == FARM_RAIN_OFF) {
        icon = &weather_icon_clear;
    } else if (weather_svc_get(&w)) {
        static const lv_image_dsc_t *const icons[] = {
            [WEATHER_ICON_CLEAR] = &weather_icon_clear, [WEATHER_ICON_PARTLY] = &weather_icon_partly,
            [WEATHER_ICON_CLOUDY] = &weather_icon_cloudy, [WEATHER_ICON_FOG] = &weather_icon_fog,
            [WEATHER_ICON_RAIN] = &weather_icon_rain, [WEATHER_ICON_THUNDER] = &weather_icon_thunder,
            [WEATHER_ICON_SNOW] = &weather_icon_snow,
        };
        icon = icons[weather_svc_icon(w.code)];
    }
    int lh, lm;
    float h = hour_now(&lh, &lm);
    bool night = h >= 18.5f || h < 5.5f;
    bool show_moon = night && (icon == &weather_icon_clear || icon == &weather_icon_partly);
    if (icon && !show_moon) {
        if (lv_image_get_src(img_weather) != icon) {
            lv_image_set_src(img_weather, icon);
        }
    }
    set_hidden(img_weather, icon == NULL || show_moon);
    set_hidden(moon, !show_moon);
    set_hidden(btn_mail, !st.mail_unread);
}

// Bag badge, tool row and A button after a change of tool, seeds or basket
static void tools_refresh(void)
{
    if (img_bag_tool) {
        lv_image_set_src(img_bag_tool, tool_icon(tool));
    }
    if (tool_row) {
        for (int i = 0; i < TOOL_COUNT; i++) {
            bool on = i == (int)tool;
            lv_image_set_src(tool_img[i], tool_icon((tool_t)i));
            lv_obj_set_style_border_width(tool_btn[i], on ? 3 : 0, 0);
            lv_obj_set_style_bg_color(tool_btn[i], lv_color_hex(on ? 0x4A3F5C : 0x2A2433), 0);
        }
        lv_label_set_text_fmt(tool_lbl[TOOL_SEEDS], "%u", st.seeds[seed_sel]);
        lv_label_set_text_fmt(tool_lbl[TOOL_BASKET], "%d", farm_basket_count(&st));
    }
    a_icon_refresh();
}

static void tool_row_close(void)
{
    if (tool_row) {
        lv_obj_delete_async(tool_row);
        tool_row = NULL;
        memset(tool_btn, 0, sizeof(tool_btn));
    }
}

static void tool_clicked(lv_event_t *e)
{
    tool_t t = (tool_t)(uintptr_t)lv_event_get_user_data(e);
    if (t == TOOL_SEEDS && (tool == TOOL_SEEDS || st.seeds[seed_sel] == 0)) {
        tool = TOOL_SEEDS;
        tool_row_close();
        tools_refresh();
        open_seed_picker();
        return;
    }
    tool = t;
    tool_row_close();
    tools_refresh();
}

static void row_food_clicked(lv_event_t *e)
{
    tool_row_close();
    open_food();
}

static bool has_food(void)
{
    for (int f = 0; f < FARM_FOOD_COUNT; f++) {
        if (st.food[f]) {
            return true;
        }
    }
    return false;
}

static void row_shop_clicked(lv_event_t *e)
{
    tool_row_close();
    open_shop(FARM_SHOP_STALL);
}

static lv_obj_t *row_button(lv_obj_t *row, const lv_image_dsc_t *icon, lv_event_cb_t cb, uintptr_t data, lv_obj_t **img_out)
{
    lv_obj_t *b = lv_button_create(row);
    lv_obj_set_size(b, 56, 56);
    lv_obj_set_style_radius(b, 12, 0);
    lv_obj_set_style_shadow_width(b, 0, 0);
    lv_obj_set_style_pad_all(b, 0, 0);
    lv_obj_set_style_bg_color(b, lv_color_hex(0x2A2433), 0);
    lv_obj_set_style_border_color(b, lv_color_hex(COL_GOLD), 0);
    lv_obj_add_event_cb(b, cb, LV_EVENT_CLICKED, (void *)data);
    lv_obj_t *img = lv_image_create(b);
    lv_image_set_src(img, icon);
    lv_obj_center(img);
    if (img_out) {
        *img_out = img;
    }
    return b;
}

// The bag opens a row of tools next to it; picking one (or tapping the map) closes it again
static void bag_clicked(lv_event_t *e)
{
    if (dlg) {
        return;
    }
    if (tool_row) {
        tool_row_close();
        return;
    }
    tool_row = lv_obj_create(map_box);
    lv_obj_remove_style_all(tool_row);
    lv_obj_set_size(tool_row, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
    lv_obj_set_style_bg_color(tool_row, lv_color_hex(COL_PANEL), 0);
    lv_obj_set_style_bg_opa(tool_row, LV_OPA_90, 0);
    lv_obj_set_style_radius(tool_row, 16, 0);
    lv_obj_set_style_pad_all(tool_row, 6, 0);
    lv_obj_set_style_pad_column(tool_row, 6, 0);
    lv_obj_set_flex_flow(tool_row, LV_FLEX_FLOW_ROW);
    lv_obj_remove_flag(tool_row, LV_OBJ_FLAG_SCROLLABLE);
    for (int i = 0; i < TOOL_COUNT; i++) {
        tool_btn[i] = row_button(tool_row, tool_icon((tool_t)i), tool_clicked, (uintptr_t)i, &tool_img[i]);
        tool_lbl[i] = lv_label_create(tool_btn[i]);
        lv_obj_set_style_text_font(tool_lbl[i], &lv_font_montserrat_14, 0);
        lv_obj_align(tool_lbl[i], LV_ALIGN_BOTTOM_RIGHT, -4, -1);
        lv_label_set_text(tool_lbl[i], i == TOOL_AUTO ? "auto" : "");
    }
    if (has_food()) {
        row_button(tool_row, &farm_img[FARM_IMG_FOOD_ROTI], row_food_clicked, 0, NULL);
    }
    row_button(tool_row, &farm_img[FARM_IMG_SHOP], row_shop_clicked, 0, NULL);
    lv_obj_update_layout(tool_row);
    int w = lv_obj_get_width(tool_row), h = lv_obj_get_height(tool_row);
    int x = lv_obj_get_x(btn_bag) - w - 8, y = lv_obj_get_y(btn_bag) + (BAG_SIZE - h) / 2;
    if (x < 4) {
        x = LV_MAX(4, MAP_W - w - 4);
        y = lv_obj_get_y(btn_bag) - h - 8;
    }
    lv_obj_set_pos(tool_row, x, y);
    tools_refresh();
}

static void bag_create(void)
{
    btn_bag = lv_button_create(map_box);
    lv_obj_set_size(btn_bag, BAG_SIZE, BAG_SIZE);
    lv_obj_set_style_radius(btn_bag, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_color(btn_bag, lv_color_hex(0x8D6E63), 0);
    lv_obj_set_style_bg_opa(btn_bag, LV_OPA_70, 0);
    lv_obj_set_style_border_color(btn_bag, lv_color_white(), 0);
    lv_obj_set_style_border_opa(btn_bag, LV_OPA_70, 0);
    lv_obj_set_style_border_width(btn_bag, 2, 0);
    lv_obj_set_style_shadow_width(btn_bag, 0, 0);
    lv_obj_set_style_pad_all(btn_bag, 0, 0);
    lv_obj_add_event_cb(btn_bag, bag_clicked, LV_EVENT_CLICKED, NULL);
    lv_obj_t *bag = lv_image_create(btn_bag);
    lv_image_set_src(bag, &farm_img[FARM_IMG_BAG]);
    lv_obj_align(bag, LV_ALIGN_CENTER, -4, -4);
    img_bag_tool = lv_image_create(btn_bag);       // small picture of the tool in use
    lv_image_set_scale(img_bag_tool, 160);
    lv_obj_align(img_bag_tool, LV_ALIGN_BOTTOM_RIGHT, 2, 4);
}

static void back_clicked(lv_event_t *e)
{
    if (exit_cb) {
        exit_cb();
    }
}

static void mail_clicked(lv_event_t *e)
{
    open_mail();
}

static void gear_clicked(lv_event_t *e)
{
    open_settings();
}

static lv_obj_t *icon_button(lv_obj_t *parent, int x, int w, const char *symbol, lv_event_cb_t cb)
{
    lv_obj_t *b = lv_button_create(parent);
    lv_obj_set_size(b, w, 28);
    lv_obj_set_pos(b, x, 2);
    lv_obj_set_ext_click_area(b, 6);
    lv_obj_set_style_bg_color(b, lv_color_hex(0x3A3247), 0);
    lv_obj_set_style_shadow_width(b, 0, 0);
    lv_obj_set_style_radius(b, 10, 0);
    lv_obj_add_event_cb(b, cb, LV_EVENT_CLICKED, NULL);
    if (symbol) {
        lv_obj_t *l = lv_label_create(b);
        lv_label_set_text(l, symbol);
        lv_obj_center(l);
    }
    return b;
}

static void hud_create(void)
{
    lv_obj_t *bar = lv_obj_create(root);
    lv_obj_remove_style_all(bar);
    lv_obj_set_size(bar, UI_SCREEN_W, HUD_H);
    lv_obj_set_style_bg_color(bar, lv_color_hex(COL_PANEL), 0);
    lv_obj_set_style_bg_opa(bar, LV_OPA_COVER, 0);
    lv_obj_remove_flag(bar, LV_OBJ_FLAG_SCROLLABLE);

    icon_button(bar, 4, 48, LV_SYMBOL_LEFT, back_clicked);

    lv_obj_t *coin = lv_image_create(bar);
    lv_image_set_src(coin, &farm_img[FARM_IMG_COIN]);
    lv_obj_set_pos(coin, 60, 0);
    lbl_coins = lv_label_create(bar);
    lv_obj_set_pos(lbl_coins, 94, 6);
    lv_obj_set_style_text_color(lbl_coins, lv_color_hex(COL_GOLD), 0);

    lv_obj_t *bolt = lv_image_create(bar);       // stamina: bolt and a small bar
    lv_image_set_src(bolt, &farm_img[FARM_IMG_STAMINA]);
    lv_obj_set_pos(bolt, 134, 0);
    lv_obj_t *sta_bg = plain_obj(bar, 162, 11, 48, 10);
    lv_obj_set_style_bg_color(sta_bg, lv_color_hex(0x15111B), 0);
    lv_obj_set_style_bg_opa(sta_bg, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(sta_bg, 4, 0);
    sta_fill = plain_obj(sta_bg, 2, 2, 44, 6);
    lv_obj_set_style_bg_color(sta_fill, lv_color_hex(0x8BC34A), 0);
    lv_obj_set_style_bg_opa(sta_fill, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(sta_fill, 3, 0);

    lbl_time = lv_label_create(bar);
    lv_obj_set_pos(lbl_time, 216, 6);

    img_weather = lv_image_create(bar);
    lv_obj_set_size(img_weather, 30, 30);
    lv_image_set_inner_align(img_weather, LV_IMAGE_ALIGN_CONTAIN);
    lv_obj_set_pos(img_weather, 350, 1);
    moon = lv_obj_create(bar);              // crescent: a yellow disc with a bite of bar colour
    lv_obj_remove_style_all(moon);
    lv_obj_set_size(moon, 24, 24);
    lv_obj_set_pos(moon, 353, 4);
    lv_obj_set_style_radius(moon, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_color(moon, lv_color_hex(0xFFE082), 0);
    lv_obj_set_style_bg_opa(moon, LV_OPA_COVER, 0);
    lv_obj_remove_flag(moon, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_t *bite = lv_obj_create(moon);
    lv_obj_remove_style_all(bite);
    lv_obj_set_size(bite, 20, 20);
    lv_obj_set_pos(bite, 9, -4);
    lv_obj_set_style_radius(bite, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_color(bite, lv_color_hex(COL_PANEL), 0);
    lv_obj_set_style_bg_opa(bite, LV_OPA_COVER, 0);
    lv_obj_add_flag(moon, LV_OBJ_FLAG_HIDDEN);

    btn_mail = icon_button(bar, 378, 46, NULL, mail_clicked);
    lv_obj_t *mail = lv_image_create(btn_mail);
    lv_image_set_src(mail, &farm_img[FARM_IMG_MAIL]);
    lv_obj_center(mail);
    lv_obj_set_style_bg_color(btn_mail, lv_color_hex(0x8E3B46), 0);

    icon_button(bar, 428, 48, LV_SYMBOL_SETTINGS, gear_clicked);
}

/* ======================================================================== panels (shop, settings...) */

static void panel_close_clicked(lv_event_t *e)
{
    panel_close();
}

static void panel_close(void)
{
    tool_row_close();
    dialog_close();
    if (farm_mg_active()) {
        farm_mg_closing();
    }
    if (panel) {
        lv_obj_delete_async(panel);
        panel = NULL;
        panel_title = NULL;
        shop_msg = NULL;
        memset(shop_seed_btn, 0, sizeof(shop_seed_btn));
        memset(shop_up_btn, 0, sizeof(shop_up_btn));
        memset(shop_food_btn, 0, sizeof(shop_food_btn));
    }
}

// Dimmed backdrop over the game with a card in the middle. Returns the card's content area.
static lv_obj_t *panel_open(const char *title, int height)
{
    panel_close();
    panel = lv_obj_create(root);
    lv_obj_remove_style_all(panel);
    lv_obj_set_size(panel, UI_SCREEN_W, UI_SCREEN_H - UI_STATUSBAR_H);
    lv_obj_set_style_bg_color(panel, lv_color_black(), 0);
    lv_obj_set_style_bg_opa(panel, LV_OPA_50, 0);
    lv_obj_add_flag(panel, LV_OBJ_FLAG_CLICKABLE);      // swallow taps on the game behind
    lv_obj_remove_flag(panel, LV_OBJ_FLAG_SCROLLABLE);

    lv_obj_t *card = lv_obj_create(panel);
    lv_obj_set_size(card, 448, height);
    lv_obj_center(card);
    lv_obj_set_style_bg_color(card, lv_color_hex(0x2E2838), 0);
    lv_obj_set_style_border_color(card, lv_color_hex(0x8D6E63), 0);
    lv_obj_set_style_border_width(card, 3, 0);
    lv_obj_set_style_radius(card, 16, 0);
    lv_obj_set_style_pad_all(card, 12, 0);
    lv_obj_remove_flag(card, LV_OBJ_FLAG_SCROLLABLE);

    panel_title = lv_label_create(card);
    lv_label_set_text(panel_title, title);
    lv_obj_set_style_text_font(panel_title, &lv_font_montserrat_24, 0);
    lv_obj_set_style_text_color(panel_title, lv_color_hex(COL_GOLD), 0);
    lv_obj_align(panel_title, LV_ALIGN_TOP_LEFT, 0, 0);

    lv_obj_t *x = lv_button_create(card);
    lv_obj_set_size(x, 44, 36);
    lv_obj_align(x, LV_ALIGN_TOP_RIGHT, 0, -4);
    lv_obj_set_style_bg_color(x, lv_color_hex(0x4A3F5C), 0);
    lv_obj_set_style_shadow_width(x, 0, 0);
    lv_obj_add_event_cb(x, panel_close_clicked, LV_EVENT_CLICKED, NULL);
    lv_obj_t *xl = lv_label_create(x);
    lv_label_set_text(xl, LV_SYMBOL_CLOSE);
    lv_obj_center(xl);

    lv_obj_t *content = lv_obj_create(card);
    lv_obj_remove_style_all(content);
    lv_obj_set_size(content, lv_pct(100), height - 24 - 12 * 2 - 16);
    lv_obj_align(content, LV_ALIGN_TOP_LEFT, 0, 40);
    lv_obj_set_flex_flow(content, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(content, 8, 0);
    lv_obj_set_scroll_dir(content, LV_DIR_VER);
    return content;
}

static lv_obj_t *panel_row(lv_obj_t *parent, int height)
{
    lv_obj_t *row = lv_obj_create(parent);
    lv_obj_remove_style_all(row);
    lv_obj_set_size(row, lv_pct(100), height);
    lv_obj_set_style_bg_color(row, lv_color_hex(0x3A3247), 0);
    lv_obj_set_style_bg_opa(row, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(row, 10, 0);
    lv_obj_remove_flag(row, LV_OBJ_FLAG_SCROLLABLE);
    return row;
}

static lv_obj_t *small_button(lv_obj_t *parent, const char *text, uint32_t color, lv_event_cb_t cb, uintptr_t data)
{
    lv_obj_t *b = lv_button_create(parent);
    lv_obj_set_height(b, 40);
    lv_obj_set_style_bg_color(b, lv_color_hex(color), 0);
    lv_obj_set_style_shadow_width(b, 0, 0);
    lv_obj_set_style_radius(b, 10, 0);
    lv_obj_set_style_pad_hor(b, 12, 0);
    lv_obj_add_event_cb(b, cb, LV_EVENT_CLICKED, (void *)data);
    lv_obj_t *l = lv_label_create(b);
    lv_label_set_text(l, text);
    lv_obj_center(l);
    return b;
}

/* ---- mini games with the villagers ---- */

static int game_prize_day(int opp)
{
    return st.game_won[(opp - 1) * 2] | st.game_won[(opp - 1) * 2 + 1] << 8;
}

static int mg_finished(int opp, int result)
{
    const farm_mg_opp_t *o = farm_mg_opp(opp);
    int day = farm_day(&st);
    if (result <= 0 || !o || game_prize_day(opp) == day) {
        return 0;
    }
    st.game_won[(opp - 1) * 2] = (uint8_t)day;
    st.game_won[(opp - 1) * 2 + 1] = (uint8_t)(day >> 8);
    st.coins += o->reward;
    dirty = true;
    hud_refresh();
    return o->reward;
}

static void mg_leave(void)
{
    panel_close();
}

static const farm_mg_cb_t mg_cbs = { mg_finished, mg_leave };

// The game screen takes the panel's place (so the farm pauses under it like under any panel)
static void start_minigame(int game)
{
    panel_close();
    panel = farm_mg_open(root, game, &farm_img[FARM_IMG_PLAYER_DOWN0], &portrait_dsc, &mg_cbs);
    if (!panel) {
        ui_toast_show("Not enough memory for the game");
    }
}

static void play_clicked(lv_event_t *e)
{
    start_minigame((int)(uintptr_t)lv_event_get_user_data(e));
}

static void open_offer(int game)
{
    const farm_mg_opp_t *o = farm_mg_opp(game);
    if (!o) {
        return;
    }
    static const char *const asks[3] = { "A round of tic-tac-toe?", "Ular tangga? Winner reaches 100 first!",
                                         "Catur? I'll go easy on you... maybe." };
    lv_obj_t *c = panel_open(o->name, 196);
    lv_obj_t *t = lv_label_create(c);
    lv_obj_set_width(t, lv_pct(100));
    lv_label_set_long_mode(t, LV_LABEL_LONG_MODE_WRAP);
    lv_obj_set_style_text_font(t, &lv_font_montserrat_20, 0);
    lv_label_set_text_fmt(t, "\"%s\"", asks[o->kind]);
    lv_obj_t *p = lv_label_create(c);
    lv_obj_set_style_text_color(p, lv_color_hex(COL_GOLD), 0);
    if (game_prize_day(game) == farm_day(&st)) {
        lv_label_set_text(p, "Already won today: just for fun.");
    } else {
        lv_label_set_text_fmt(p, "First win today: +%d coins", o->reward);
    }
    lv_obj_t *row = lv_obj_create(c);
    lv_obj_remove_style_all(row);
    lv_obj_set_size(row, lv_pct(100), 44);
    lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
    lv_obj_set_style_pad_column(row, 12, 0);
    lv_obj_remove_flag(row, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_t *b = small_button(row, "Play!", 0x2E7D32, play_clicked, (uintptr_t)game);
    lv_obj_set_flex_grow(b, 1);
    b = small_button(row, "Not now", 0x4A3F5C, panel_close_clicked, 0);
    lv_obj_set_flex_grow(b, 1);
}

/* ---- shop ---- */

static const char *const shop_names[FARM_SHOP_COUNT] = {
    [FARM_SHOP_STALL] = "Stall", [FARM_SHOP_TANI] = "Toko Tani", [FARM_SHOP_BESI] = "Toko Besi",
    [FARM_SHOP_WARUNG] = "Warung", [FARM_SHOP_APOTEK] = "Apotek", [FARM_SHOP_MINI] = "Minimarket",
};

static void shop_title_refresh(void)
{
    if (panel_title) {
        lv_label_set_text_fmt(panel_title, "%s    %lu coins", shop_names[shop_id], (unsigned long)st.coins);
    }
}

// Feedback in the stall's title line (always visible, unlike a toast or a line under the list)
static void shop_say(const char *text, uint32_t color)
{
    if (shop_msg && panel_title) {
        lv_label_set_text_fmt(panel_title, "%s  (%lu c)", text, (unsigned long)st.coins);
        lv_obj_set_style_text_color(panel_title, lv_color_hex(color), 0);
    }
}

// Green buttons for what you can afford, grey for what you cannot
static void shop_buttons_refresh(void)
{
    for (int crop = FARM_CROP_CHILI; crop < FARM_CROP_COUNT; crop++) {
        for (int k = 0; k < 2; k++) {
            lv_obj_t *b = shop_seed_btn[crop][k];
            if (b) {
                bool ok = st.coins >= (uint32_t)farm_crop_info(crop)->seed_price * (k ? 5 : 1);
                lv_obj_set_style_bg_color(b, lv_color_hex(ok ? 0x2E7D32 : 0x55505E), 0);
            }
        }
    }
    for (int up = 0; up < FARM_UPGRADE_COUNT; up++) {
        lv_obj_t *b = shop_up_btn[up];
        if (b && !st.upgrades[up]) {
            bool ok = st.coins >= farm_upgrade_price(up);
            lv_obj_set_style_bg_color(b, lv_color_hex(ok ? 0x2E7D32 : 0x55505E), 0);
        }
    }
    for (int f = 0; f < FARM_FOOD_COUNT; f++) {
        lv_obj_t *b = shop_food_btn[f];
        if (b) {
            bool ok = st.coins >= farm_food_info(f)->price;
            lv_obj_set_style_bg_color(b, lv_color_hex(ok ? 0x2E7D32 : 0x55505E), 0);
        }
    }
}

static const char *food_verb(farm_food_t f)
{
    return f == FARM_FOOD_TEH || f == FARM_FOOD_KOPI || f == FARM_FOOD_JAMU || f == FARM_FOOD_JAMU_SUPER ? "Drink" : "Eat";
}

static void food_label(lv_obj_t *l, farm_food_t f)
{
    const farm_food_info_t *fi = farm_food_info(f);
    if (fi->carry) {
        lv_label_set_text_fmt(l, "%s  %uc\n#9E9AA8 +%u stamina, in bag: %u#", fi->name, fi->price, fi->stamina, st.food[f]);
    } else {
        lv_label_set_text_fmt(l, "%s  %uc\n#9E9AA8 +%u stamina, eaten here#", fi->name, fi->price, fi->stamina);
    }
}

static void buy_food_clicked(lv_event_t *e)
{
    farm_food_t f = (farm_food_t)(uintptr_t)lv_event_get_user_data(e);
    const farm_food_info_t *fi = farm_food_info(f);
    switch (farm_buy_food(&st, f)) {
    case FARM_BUY_OK: {
        dirty = true;
        char t[48];
        if (fi->carry) {
            snprintf(t, sizeof(t), "+1 %s", fi->name);
        } else {
            snprintf(t, sizeof(t), "%s Stamina %u", f == FARM_FOOD_TEH ? "Ahh!" : "Yum!", st.stamina);
        }
        shop_say(t, 0x9CCC65);
        lv_obj_t *row = lv_obj_get_parent(lv_event_get_target_obj(e));
        food_label(lv_obj_get_child(row, 1), f);
        break;
    }
    case FARM_BUY_NO_COINS:
        shop_say("Not enough coins", 0xEF9A9A);
        break;
    default:
        shop_say(fi->carry ? "Your bag is full" : "You're full!", 0xEF9A9A);
        break;
    }
    shop_buttons_refresh();
    hud_refresh();
}

static void buy_seeds_clicked(lv_event_t *e)
{
    uintptr_t d = (uintptr_t)lv_event_get_user_data(e);
    farm_crop_t crop = (farm_crop_t)(d & 0xFF);
    int count = (int)(d >> 8);
    if (farm_buy_seeds(&st, crop, count)) {
        seed_sel = crop;
        dirty = true;
        char t[48];
        snprintf(t, sizeof(t), "+%d %s", count, farm_crop_info(crop)->name);
        shop_say(t, 0x9CCC65);
    } else {
        shop_say("Not enough coins", 0xEF9A9A);
    }
    shop_buttons_refresh();
    hud_refresh();
    tools_refresh();
}

static void buy_upgrade_clicked(lv_event_t *e)
{
    farm_upgrade_t up = (farm_upgrade_t)(uintptr_t)lv_event_get_user_data(e);
    if (farm_buy_upgrade(&st, up)) {
        dirty = true;
        save();
        shop_say(up == FARM_UPGRADE_HOE ? "Big hoe!" : "Big can!", 0x9CCC65);
        lv_obj_t *btn = lv_event_get_target_obj(e);
        lv_obj_add_state(btn, LV_STATE_DISABLED);
        lv_obj_set_style_bg_color(btn, lv_color_hex(0x8D6E63), 0);
        lv_label_set_text(lv_obj_get_child(btn, 0), "Owned");
    } else {
        shop_say(st.upgrades[up] ? "Owned already" : "Not enough coins", 0xEF9A9A);
    }
    shop_buttons_refresh();
    hud_refresh();
    tools_refresh();
}

static void shop_food_row(lv_obj_t *c, farm_food_t f)
{
    lv_obj_t *row = panel_row(c, 64);
    lv_obj_t *img = lv_image_create(row);
    lv_image_set_src(img, &farm_img[FARM_IMG_FOOD_TEH + f]);
    lv_obj_align(img, LV_ALIGN_LEFT_MID, 8, 0);
    lv_obj_t *l = lv_label_create(row);
    lv_label_set_recolor(l, true);
    lv_obj_set_style_text_font(l, &lv_font_montserrat_14, 0);
    food_label(l, f);
    lv_obj_align(l, LV_ALIGN_LEFT_MID, 50, 0);
    lv_obj_t *b = small_button(row, farm_food_info(f)->carry ? "Buy" : food_verb(f), 0x2E7D32, buy_food_clicked, f);
    lv_obj_align(b, LV_ALIGN_RIGHT_MID, -8, 0);
    shop_food_btn[f] = b;
}

static void open_shop(int shop)
{
    shop_id = shop;
    lv_obj_t *c = panel_open(shop_names[shop], 400);
    memset(shop_seed_btn, 0, sizeof(shop_seed_btn));
    memset(shop_up_btn, 0, sizeof(shop_up_btn));
    memset(shop_food_btn, 0, sizeof(shop_food_btn));
    shop_title_refresh();
    const char *hint_text = "";
    switch (shop) {
    case FARM_SHOP_WARUNG:
        shop_food_row(c, FARM_FOOD_TEH);
        shop_food_row(c, FARM_FOOD_NASI);
        shop_food_row(c, FARM_FOOD_SOTO);
        hint_text = "Meals are eaten here and give stamina back.";
        break;
    case FARM_SHOP_APOTEK:
        shop_food_row(c, FARM_FOOD_JAMU);
        shop_food_row(c, FARM_FOOD_JAMU_SUPER);
        hint_text = "Jamu goes in your bag: drink it from the bag when tired.";
        break;
    case FARM_SHOP_MINI:
        shop_food_row(c, FARM_FOOD_ROTI);
        shop_food_row(c, FARM_FOOD_KOPI);
        hint_text = "Snacks go in your bag for a quick break in the field.";
        break;
    default:
        break;
    }
    for (int crop = FARM_CROP_CHILI; crop < FARM_CROP_COUNT; crop++) {
        if (shop != FARM_SHOP_TANI && !(shop == FARM_SHOP_STALL && crop <= FARM_CROP_CORN)) {
            continue;           // the farm stall has the basic seeds, Toko Tani all of them
        }
        const farm_crop_info_t *ci = farm_crop_info(crop);
        lv_obj_t *row = panel_row(c, 64);
        lv_obj_t *img = lv_image_create(row);
        lv_image_set_src(img, &farm_img[FARM_IMG_SEED_CHILI + crop - FARM_CROP_CHILI]);
        lv_obj_align(img, LV_ALIGN_LEFT_MID, 8, 0);
        lv_obj_t *l = lv_label_create(row);
        lv_label_set_text_fmt(l, "%s  %uc\n#9E9AA8 %d day%s, sells %uc#", ci->name, ci->seed_price, ci->days,
                              ci->days > 1 ? "s" : "", ci->sell_price);
        lv_label_set_recolor(l, true);
        lv_obj_set_style_text_font(l, &lv_font_montserrat_14, 0);
        lv_obj_align(l, LV_ALIGN_LEFT_MID, 50, 0);
        lv_obj_t *b5 = small_button(row, "+5", 0x2E7D32, buy_seeds_clicked, crop | (5 << 8));
        lv_obj_align(b5, LV_ALIGN_RIGHT_MID, -8, 0);
        lv_obj_t *b1 = small_button(row, "+1", 0x388E3C, buy_seeds_clicked, crop | (1 << 8));
        lv_obj_align(b1, LV_ALIGN_RIGHT_MID, -72, 0);
        shop_seed_btn[crop][0] = b1;
        shop_seed_btn[crop][1] = b5;
    }
    for (int up = 0; up < FARM_UPGRADE_COUNT && shop == FARM_SHOP_BESI; up++) {
        lv_obj_t *row = panel_row(c, 64);
        lv_obj_t *img = lv_image_create(row);
        lv_image_set_src(img, &farm_img[up == FARM_UPGRADE_HOE ? FARM_IMG_HOE_GOLD : FARM_IMG_CAN_GOLD]);
        lv_obj_align(img, LV_ALIGN_LEFT_MID, 8, 0);
        lv_obj_t *l = lv_label_create(row);
        lv_label_set_text_fmt(l, "%s  %uc\n#9E9AA8 %s#", farm_upgrade_name(up), farm_upgrade_price(up),
                              up == FARM_UPGRADE_HOE ? "digs 3x3 plots at once" : "waters 3x3 plots at once");
        lv_label_set_recolor(l, true);
        lv_obj_set_style_text_font(l, &lv_font_montserrat_14, 0);
        lv_obj_align(l, LV_ALIGN_LEFT_MID, 50, 0);
        lv_obj_t *b = small_button(row, st.upgrades[up] ? "Owned" : "Buy", 0x8D6E63, buy_upgrade_clicked, up);
        lv_obj_align(b, LV_ALIGN_RIGHT_MID, -8, 0);
        if (st.upgrades[up]) {
            lv_obj_add_state(b, LV_STATE_DISABLED);
        }
        shop_up_btn[up] = b;
    }
    if (shop == FARM_SHOP_STALL) {
        hint_text = "More seeds at Toko Tani (alun-alun), bigger tools at Toko Besi (town). "
                    "Sell your harvest at the wooden box.";
    } else if (shop == FARM_SHOP_TANI) {
        hint_text = "Sell your harvest at the wooden box on the farm.";
    } else if (shop == FARM_SHOP_BESI) {
        hint_text = "Big tools work 3x3 plots but cost more stamina per swing.";
    }
    lv_obj_t *hint = lv_label_create(c);
    shop_msg = hint;
    shop_buttons_refresh();
    lv_obj_set_width(hint, lv_pct(100));
    lv_label_set_long_mode(hint, LV_LABEL_LONG_MODE_WRAP);
    lv_label_set_text(hint, hint_text);
    lv_obj_set_style_text_font(hint, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(hint, lv_color_hex(UI_COLOR_TEXT_DIM), 0);
}

/* ---- food from the bag ---- */

static void eat_clicked(lv_event_t *e)
{
    farm_food_t f = (farm_food_t)(uintptr_t)lv_event_get_user_data(e);
    if (st.stamina >= FARM_STAMINA_MAX) {
        if (panel_title) {
            lv_label_set_text(panel_title, "You're full already!");
            lv_obj_set_style_text_color(panel_title, lv_color_hex(0xEF9A9A), 0);
        }
        return;
    }
    if (farm_eat(&st, f)) {
        dirty = true;
        panel_close();
        char t[40];
        snprintf(t, sizeof(t), "+%u stamina", farm_food_info(f)->stamina);
        float_text(pl_tx, pl_ty, t, 0xFFD54F);
        hud_refresh();
    }
}

static void open_food(void)
{
    lv_obj_t *c = panel_open("Snacks", 400);
    for (int f = 0; f < FARM_FOOD_COUNT; f++) {
        if (!st.food[f]) {
            continue;
        }
        const farm_food_info_t *fi = farm_food_info(f);
        lv_obj_t *row = panel_row(c, 64);
        lv_obj_t *img = lv_image_create(row);
        lv_image_set_src(img, &farm_img[FARM_IMG_FOOD_TEH + f]);
        lv_obj_align(img, LV_ALIGN_LEFT_MID, 8, 0);
        lv_obj_t *l = lv_label_create(row);
        lv_label_set_recolor(l, true);
        lv_obj_set_style_text_font(l, &lv_font_montserrat_14, 0);
        lv_label_set_text_fmt(l, "%s  x%u\n#9E9AA8 +%u stamina#", fi->name, st.food[f], fi->stamina);
        lv_obj_align(l, LV_ALIGN_LEFT_MID, 50, 0);
        lv_obj_t *b = small_button(row, food_verb(f), 0x2E7D32, eat_clicked, f);
        lv_obj_align(b, LV_ALIGN_RIGHT_MID, -8, 0);
    }
    lv_obj_t *hint = lv_label_create(c);
    lv_label_set_text_fmt(hint, "Stamina %u / %u. A new day fills it up.", st.stamina, FARM_STAMINA_MAX);
    lv_obj_set_style_text_font(hint, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(hint, lv_color_hex(UI_COLOR_TEXT_DIM), 0);
}

/* ---- seed picker ---- */

static void seed_pick_clicked(lv_event_t *e)
{
    seed_sel = (farm_crop_t)(uintptr_t)lv_event_get_user_data(e);
    tool = TOOL_SEEDS;
    tools_refresh();
    panel_close();
}

static void open_seed_picker(void)
{
    lv_obj_t *c = panel_open("Seeds", 330);
    lv_obj_set_flex_flow(c, LV_FLEX_FLOW_ROW_WRAP);
    lv_obj_set_style_pad_column(c, 8, 0);
    for (int crop = FARM_CROP_CHILI; crop < FARM_CROP_COUNT; crop++) {
        lv_obj_t *b = lv_button_create(c);
        lv_obj_set_size(b, 200, 96);
        lv_obj_set_style_shadow_width(b, 0, 0);
        lv_obj_set_style_radius(b, 12, 0);
        lv_obj_set_style_bg_color(b, lv_color_hex(crop == (int)seed_sel ? 0x4A3F5C : 0x3A3247), 0);
        lv_obj_set_style_border_color(b, lv_color_hex(COL_GOLD), 0);
        lv_obj_set_style_border_width(b, crop == (int)seed_sel ? 3 : 0, 0);
        lv_obj_add_event_cb(b, seed_pick_clicked, LV_EVENT_CLICKED, (void *)(uintptr_t)crop);
        lv_obj_t *img = lv_image_create(b);
        lv_image_set_src(img, &farm_img[FARM_IMG_SEED_CHILI + crop - FARM_CROP_CHILI]);
        lv_obj_align(img, LV_ALIGN_LEFT_MID, 0, 0);
        lv_obj_t *l = lv_label_create(b);
        lv_label_set_text_fmt(l, "%s\nx%u", farm_crop_info(crop)->name, st.seeds[crop]);
        lv_obj_set_style_text_font(l, &lv_font_montserrat_20, 0);
        lv_obj_align(l, LV_ALIGN_LEFT_MID, 44, 0);
    }
}

/* ---- mail ---- */

static void open_mail(void)
{
    lv_obj_t *c = panel_open("Letter", 300);
    lv_obj_t *l = lv_label_create(c);
    lv_obj_set_width(l, lv_pct(100));
    lv_label_set_long_mode(l, LV_LABEL_LONG_MODE_WRAP);
    lv_label_set_text(l, st.letter[0] ? st.letter : "No letters yet.");
    lv_obj_t *hint = lv_label_create(c);
    lv_obj_set_width(hint, lv_pct(100));
    lv_label_set_long_mode(hint, LV_LABEL_LONG_MODE_WRAP);
    lv_label_set_text(hint, "Send a letter from your phone over Bluetooth (Message) and it lands in this mailbox.");
    lv_obj_set_style_text_font(hint, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(hint, lv_color_hex(UI_COLOR_TEXT_DIM), 0);
    if (st.mail_unread) {
        st.mail_unread = 0;
        dirty = true;
        redraw_tile(5, 2);
        hud_refresh();
    }
}

/* ---- help ---- */

static void open_help(void)
{
    lv_obj_t *c = panel_open("Tani Santuy", 400);
    lv_obj_t *l = lv_label_create(c);
    lv_obj_set_width(l, lv_pct(100));
    lv_label_set_long_mode(l, LV_LABEL_LONG_MODE_WRAP);
    lv_label_set_recolor(l, true);
    lv_label_set_text(l,
                      "Walk with the stick and press #FFD54F A# on the framed tile, or just tap a tile. "
                      "A quick flick of the stick turns without a step.\n"
                      "#FFD54F A# picks the right tool by itself: it digs the brown field, plants, "
                      "waters (crops only grow on wet soil) and picks ripe crops. The icon on A shows what it will do.\n"
                      "The #FFD54F bag# holds the tools if you want to choose one, and the shop.\n"
                      "Sell at the wooden box, buy seeds at the stall. Tap the house, stall or box to use them.\n"
                      "Digging and watering cost #FFD54F stamina# (the bar at the top). Eat at the warung, "
                      "or buy jamu and snacks in town. Tap a shop to go in.\n\n"
                      "Real rain waters your field. A day lasts 4 minutes; real time mode is in "
                      "the house.");
    st.tutorial_done = 1;
    dirty = true;
}

/* ---- settings ---- */

static bool reset_armed;

static void mode_clicked(lv_event_t *e)
{
    uint8_t mode = (uint8_t)(uintptr_t)lv_event_get_user_data(e);
    struct tm now;
    if (st.mode == FARM_MODE_REAL && mode == FARM_MODE_FAST && time_svc_now(&now)) {
        // the screen showed the real clock: move the game clock forward to the same time of day
        uint32_t real = (uint32_t)(now.tm_hour * 3600 + now.tm_min * 60);
        uint32_t game = st.clock % FARM_DAY_SECS;
        farm_advance(&st, (real + FARM_DAY_SECS - game) % FARM_DAY_SECS, raining());
        refresh_plots(false);
    }
    st.mode = mode;
    dirty = true;
    save();
    hud_refresh();
    light_refresh();
    open_settings();
}

static void rain_clicked(lv_event_t *e)
{
    st.rain = (uint8_t)(uintptr_t)lv_event_get_user_data(e);
    dirty = true;
    hud_refresh();
    light_refresh();
    refresh_plots(false);
    open_settings();
}

static void help_clicked(lv_event_t *e)
{
    open_help();
}

static void joy_clicked(lv_event_t *e)
{
    joystick_on = (bool)(uintptr_t)lv_event_get_user_data(e);
    nvs_handle_t h;
    if (nvs_open(NVS_NS, NVS_READWRITE, &h) == ESP_OK) {
        nvs_set_u8(h, NVS_KEY_JOY, joystick_on);
        nvs_commit(h);
        nvs_close(h);
    }
    controls_show();
    open_settings();
}

static void reset_clicked(lv_event_t *e)
{
    if (!reset_armed) {
        reset_armed = true;
        lv_label_set_text(lv_obj_get_child(lv_event_get_target_obj(e), 0), "Tap again to start over");
        return;
    }
    reset_armed = false;
    farm_new(&st);
    seed_sel = FARM_CROP_CHILI;
    save();
    panel_close();
    refresh_plots(true);
    redraw_tile(5, 2);
    hud_refresh();
    tools_refresh();
    light_refresh();
    say("A fresh start!");
}

static lv_obj_t *choice_row(lv_obj_t *parent, const char *label)
{
    lv_obj_t *l = lv_label_create(parent);
    lv_label_set_text(l, label);
    lv_obj_set_style_text_font(l, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(l, lv_color_hex(UI_COLOR_TEXT_DIM), 0);
    lv_obj_t *row = lv_obj_create(parent);
    lv_obj_remove_style_all(row);
    lv_obj_set_size(row, lv_pct(100), LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
    lv_obj_set_style_pad_column(row, 8, 0);
    return row;
}

static void choice(lv_obj_t *row, const char *text, bool on, lv_event_cb_t cb, uintptr_t data)
{
    lv_obj_t *b = small_button(row, text, on ? 0x2E7D32 : 0x4A3F5C, cb, data);
    lv_obj_set_flex_grow(b, 1);
    if (on) {
        lv_obj_set_style_border_color(b, lv_color_hex(COL_GOLD), 0);
        lv_obj_set_style_border_width(b, 2, 0);
    }
}

static void open_settings(void)
{
    reset_armed = false;
    lv_obj_t *c = panel_open("Home", 420);
    lv_obj_t *row = choice_row(c, "Time");
    choice(row, "Fast (4 min/day)", st.mode == FARM_MODE_FAST, mode_clicked, FARM_MODE_FAST);
    choice(row, "Real time", st.mode == FARM_MODE_REAL, mode_clicked, FARM_MODE_REAL);
    row = choice_row(c, "Controls (tapping the map always works)");
    choice(row, "Joystick + A", joystick_on, joy_clicked, 1);
    choice(row, "Tap only", !joystick_on, joy_clicked, 0);
    row = choice_row(c, "Rain");
    choice(row, "Live weather", st.rain == FARM_RAIN_LIVE, rain_clicked, FARM_RAIN_LIVE);
    choice(row, "Off", st.rain == FARM_RAIN_OFF, rain_clicked, FARM_RAIN_OFF);
    choice(row, "On", st.rain == FARM_RAIN_ON, rain_clicked, FARM_RAIN_ON);

    lv_obj_t *info = lv_label_create(c);
    lv_obj_set_width(info, lv_pct(100));
    lv_label_set_long_mode(info, LV_LABEL_LONG_MODE_WRAP);
    lv_obj_set_style_text_font(info, &lv_font_montserrat_14, 0);
    weather_location_t loc;
    weather_svc_get_location(&loc);
    lv_label_set_text_fmt(info, "Day %d - harvested %lu - earned %lu coins\nLive weather: %s", farm_day(&st),
                          (unsigned long)st.harvested, (unsigned long)st.earned, loc.name[0] ? loc.name : "not set");

    row = choice_row(c, "");
    choice(row, "How to play", false, help_clicked, 0);
    lv_obj_t *b = small_button(row, "New farm", 0x8E3B46, reset_clicked, 0);
    lv_obj_set_flex_grow(b, 1);
}

/* ======================================================================== time */

static void time_step(void)
{
    int64_t now = esp_timer_get_time();
    if ((panel || dlg) && st.mode == FARM_MODE_FAST) {   // reading a panel or talking does not cost game time
        last_us = now;
        return;
    }
    acc_us += now - last_us;
    last_us = now;
    uint32_t secs = (uint32_t)(acc_us / 1000000);
    if (!secs) {
        return;
    }
    acc_us -= (int64_t)secs * 1000000;
    farm_advance(&st, st.mode == FARM_MODE_FAST ? secs * FARM_FAST_FACTOR : secs, raining());
    dirty = true;
}

// Real-time mode: let the crops grow for the time the game was closed (from the RTC)
static void catch_up(void)
{
    int64_t now;
    if (st.mode != FARM_MODE_REAL || st.saved_epoch <= 0 || !rtc_epoch(&now)) {
        return;
    }
    int64_t away = now - st.saved_epoch;
    if (away <= 60 || away > 60LL * FARM_DAY_SECS) {
        return;
    }
    farm_advance(&st, (uint32_t)away, false);
    char t[48];
    snprintf(t, sizeof(t), "Away %lldh %lldm: crops kept growing", away / 3600, (away / 60) % 60);
    ui_toast_show(t);
    dirty = true;
}

static void weather_check(void)
{
    if (st.rain != FARM_RAIN_LIVE) {
        return;
    }
    weather_t w;
    int64_t now = esp_timer_get_time();
    bool stale = !weather_svc_get(&w) || now - w.fetched_us > WEATHER_MAX_AGE_US;
    if (!stale || (weather_asked_us && now - weather_asked_us < 60LL * 1000000)) {
        return;
    }
    wifi_svc_status_t ws;
    wifi_svc_get_status(&ws);
    if (ws.state == WIFI_SVC_CONNECTED && weather_svc_refresh() == ESP_OK) {
        weather_asked_us = now;
    }
}

/* ======================================================================== console (tools/board.py) */

static void selftest(void)
{
    static farm_state_t t;
    int fails = 0;
#define CHECK(cond) do { if (!(cond)) { printf("FAIL line %d: %s\n", __LINE__, #cond); fails++; } } while (0)
    farm_new(&t);
    CHECK(t.coins == 30 && t.seeds[FARM_CROP_CHILI] == 6 && farm_day(&t) == 1 && farm_minute_of_day(&t) == 360);
    CHECK(farm_plot_at(2, 5) == 0 && farm_plot_at(9, 8) == 31 && farm_plot_at(10, 5) == -1 && farm_plot_at(1, 5) == -1);
    CHECK(farm_dig(&t, 0) == 1 && farm_dig(&t, 0) == 0);
    CHECK(farm_plant(&t, 1, FARM_CROP_CHILI) == 0);                         // not dug
    CHECK(farm_plant(&t, 0, FARM_CROP_CHILI) == 1 && t.seeds[FARM_CROP_CHILI] == 5);
    CHECK(farm_plant(&t, 0, FARM_CROP_CHILI) == 0);                         // occupied
    farm_advance(&t, FARM_DAY_SECS, false);                                 // dry: no growth
    CHECK(t.plots[0].growth == 0 && farm_plot_stage(&t.plots[0]) == FARM_STAGE_SEED);
    CHECK(farm_water(&t, 0) == 1 && farm_plot_wet(&t, &t.plots[0]));
    farm_advance(&t, FARM_DAY_SECS / 2, false);
    CHECK(farm_plot_stage(&t.plots[0]) == FARM_STAGE_YOUNG && farm_plot_percent(&t.plots[0]) == 50);
    CHECK(farm_harvest(&t, 0) == FARM_CROP_NONE);                           // not ripe yet
    farm_advance(&t, FARM_DAY_SECS, false);                                 // wet for 12 more hours only
    CHECK(farm_plot_stage(&t.plots[0]) == FARM_STAGE_RIPE && !farm_plot_wet(&t, &t.plots[0]));
    CHECK(farm_harvest(&t, 0) == FARM_CROP_CHILI && t.produce[FARM_CROP_CHILI] == 1 && t.plots[0].tilled);
    CHECK(farm_sell_all(&t) == 25 && t.coins == 55 && farm_basket_count(&t) == 0);
    CHECK(farm_plant(&t, 0, FARM_CROP_CHILI) == 1);
    farm_advance(&t, FARM_DAY_SECS, true);                                  // rain waters and grows
    CHECK(farm_plot_stage(&t.plots[0]) == FARM_STAGE_RIPE && farm_plot_wet(&t, &t.plots[0]));
    CHECK(farm_buy_seeds(&t, FARM_CROP_CORN, 1) && t.coins == 35 && t.seeds[FARM_CROP_CORN] == 1);
    CHECK(!farm_buy_seeds(&t, FARM_CROP_MELON, 1));                         // 60 > 35
    CHECK(!farm_buy_upgrade(&t, FARM_UPGRADE_HOE));
    t.upgrades[FARM_UPGRADE_HOE] = 1;
    CHECK(farm_dig(&t, 9) == 8);                                            // 3x3, plot 0 was dug
    t.upgrades[FARM_UPGRADE_CAN] = 1;
    CHECK(farm_water(&t, 9) == 8);                                          // 3x3, plot 0 still wet from rain
    CHECK(farm_water(&t, 31) == 0);                                         // nothing dug in that corner
    // stamina and food
    t.stamina = 10;
    CHECK(farm_tire(&t, 4) && t.stamina == 6 && !farm_tire(&t, 7) && t.stamina == 6);
    t.coins = 100;
    CHECK(farm_buy_food(&t, FARM_FOOD_NASI) == FARM_BUY_OK && t.stamina == 46 && t.coins == 85);
    CHECK(farm_buy_food(&t, FARM_FOOD_JAMU) == FARM_BUY_OK && t.food[FARM_FOOD_JAMU] == 1 && t.stamina == 46);
    CHECK(farm_eat(&t, FARM_FOOD_JAMU) && t.stamina == 96 && t.food[FARM_FOOD_JAMU] == 0);
    CHECK(!farm_eat(&t, FARM_FOOD_JAMU));                                   // none left
    CHECK(farm_buy_food(&t, FARM_FOOD_SOTO) == FARM_BUY_OK && t.stamina == FARM_STAMINA_MAX);
    CHECK(farm_buy_food(&t, FARM_FOOD_TEH) == FARM_BUY_FULL);               // not hungry
    t.coins = 1;
    CHECK(farm_buy_food(&t, FARM_FOOD_ROTI) == FARM_BUY_NO_COINS);
    t.stamina = 3;
    farm_advance(&t, FARM_DAY_SECS, false);                                 // a new day
    CHECK(t.stamina == FARM_STAMINA_MAX);
    // an old (version 1) save gets the new fields
    t.version = 1;
    t.stamina = 0;
    CHECK(farm_upgrade_save(&t, FARM_V1_SIZE_MIN) && t.version == FARM_SAVE_VERSION && t.stamina == FARM_STAMINA_MAX);
    CHECK(!farm_upgrade_save(&t, 10));
    fails += farm_mg_selftest();
#undef CHECK
    printf("selftest: %s (%d failed)\n", fails ? "FAILED" : "passed", fails);
}

static void joy_release_cb(lv_timer_t *t)
{
    joy_set(0, 0);
}

static void console_cmd(const char *args)
{
    char sub[16] = "";
    int n = 0;
    sscanf(args, "%15s %n", sub, &n);
    const char *rest = args + n;
    if (strcmp(sub, "selftest") == 0) {
        selftest();
        return;
    }
    if (strcmp(sub, "npcs") == 0) {           // who is in this area and where
        for (int i = 0; i < actor_n; i++) {
            const actor_t *a = &actors[i];
            if (a->kind == AK_CAR) {
                printf("car lane %d %s y %d\n", a->lane, a->on ? "driving" : "waiting", a->y);
            } else {
                printf("%s tile %d,%d%s\n", a->kind == AK_ANIMAL ? "animal" : a->def->name,
                       actor_tile_x(a), actor_tile_y(a), a->wait == TALKING ? " (talking)" : "");
            }
        }
        printf("ok\n");
        return;
    }
    if (strcmp(sub, "fps") == 0) {            // game loop rate: every tick moves rain and the farmer
        int ms = atoi(rest);
        ms = ms > 0 ? ms : 2000;
        bsp_display_lock(0);
        st_ticks = 0;
        st_busy_us = 0;
        st_busy_max_us = 0;
        st_gap_max_us = 0;
        st_last_tick_us = 0;
        bsp_display_unlock();
        vTaskDelay(pdMS_TO_TICKS(ms));
        bsp_display_lock(0);
        uint32_t n = st_ticks, mx = st_busy_max_us, gap = st_gap_max_us;
        uint64_t busy = st_busy_us;
        bsp_display_unlock();
        printf("game loop %.1f ticks/s, tick work avg %.2f ms max %.2f ms, longest gap between ticks %.1f ms\n",
               n * 1000.0 / ms, n ? busy / 1000.0 / n : 0.0, mx / 1000.0, gap / 1000.0);
        return;
    }
    bsp_display_lock(0);
    if (!root) {
        bsp_display_unlock();
        printf("open the game first (Games > Tani Santuy)\n");
        return;
    }
    if (strcmp(sub, "skip") == 0) {           // skip N game minutes
        int m = atoi(rest);
        farm_advance(&st, (uint32_t)(m > 0 ? m : 60) * 60, raining());
        dirty = true;
        refresh_plots(false);
        hud_refresh();
        light_refresh();
    } else if (strcmp(sub, "coins") == 0) {
        st.coins = (uint32_t)atoi(rest);
        dirty = true;
        hud_refresh();
    } else if (strcmp(sub, "stamina") == 0) {
        st.stamina = (uint8_t)LV_CLAMP(0, atoi(rest), FARM_STAMINA_MAX);
        dirty = true;
        hud_refresh();
    } else if (strcmp(sub, "tap") == 0) {     // tap a map tile: tap COL ROW
        int x = 0, y = 0;
        sscanf(rest, "%d %d", &x, &y);
        if (panel) {
            panel_close();
        }
        if (dlg) {
            dialog_next();
        } else {
            tap_tile(x, y);
        }
    } else if (strcmp(sub, "shop") == 0) {    // go into a shop: shop mini|besi|apotek|warung|tani
        static const char *const names[] = { "mini", "besi", "apotek", "warung", "tani" };
        for (int i = 0; i < 5; i++) {
            if (strcmp(rest, names[i]) == 0) {
                ret_area = i < 3 ? AREA_TOWN : AREA_ALUN;
                ret_tx = i == 0 ? 3 : i == 1 ? 12 : i == 2 ? 2 : i == 3 ? 6 : 10;
                ret_ty = i == 2 ? 10 : 3;
                panel_close();
                area_enter(AREA_IN_MINI + i, 7, 9, DIR_UP);
            }
        }
    } else if (strcmp(sub, "mg") == 0) {      // start a mini game: mg OPPONENT (1..7)
        int opp = atoi(rest), look = 0;
        for (int i = 0; i < AREA_COUNT; i++) {
            const area_t *ar = world_area(i);
            for (int k = 0; k < ar->npc_count; k++) {
                if (ar->npcs[k].game == opp) {
                    look = ar->npcs[k].look;
                }
            }
        }
        small_portrait(look);
        start_minigame(opp);
        farm_mg_print();
    } else if (strcmp(sub, "mgtap") == 0) {   // tap the mini game board: mgtap X Y (board pixels)
        int x = 0, y = 0;
        sscanf(rest, "%d %d", &x, &y);
        farm_mg_tap(x, y);
        farm_mg_print();
    } else if (strcmp(sub, "mgpress") == 0) { // mgpress roll|again|leave
        farm_mg_press(rest);
        farm_mg_print();
    } else if (strcmp(sub, "mgstate") == 0) {
        farm_mg_print();
    } else if (strcmp(sub, "close") == 0) {   // close a panel or dialog
        panel_close();
    } else if (strcmp(sub, "rain") == 0) {
        st.rain = strcmp(rest, "on") == 0 ? FARM_RAIN_ON : strcmp(rest, "off") == 0 ? FARM_RAIN_OFF : FARM_RAIN_LIVE;
        dirty = true;
        hud_refresh();
        light_refresh();
    } else if (strcmp(sub, "mode") == 0) {
        st.mode = strcmp(rest, "real") == 0 ? FARM_MODE_REAL : FARM_MODE_FAST;
        dirty = true;
        hud_refresh();
        light_refresh();
    } else if (strcmp(sub, "go") == 0) {      // walk off an edge: go left|right|up|down
        int side = strcmp(rest, "left") == 0 ? EXIT_LEFT : strcmp(rest, "right") == 0 ? EXIT_RIGHT
                   : strcmp(rest, "up") == 0 ? EXIT_UP : EXIT_DOWN;
        if (world_area(area)->exit[side] >= 0) {
            area_go(side);
        } else {
            printf("no exit that way\n");
        }
    } else if (strcmp(sub, "hour") == 0) {    // set the game clock to this hour today
        st.clock = (st.clock / FARM_DAY_SECS) * FARM_DAY_SECS + (uint32_t)atoi(rest) % 24 * 3600;
        dirty = true;
        refresh_plots(false);
        hud_refresh();
        light_refresh();
    } else if (strcmp(sub, "joy") == 0) {     // push the stick: joy X Y MS (X, Y in -100..100)
        int jx = 0, jy = 0, ms = 1000;
        sscanf(rest, "%d %d %d", &jx, &jy, &ms);
        float len = sqrtf((float)(jx * jx + jy * jy));
        float f = len > 100 ? 1.0f / len : 0.01f;
        joy_set(jx * f, jy * f);
        lv_timer_t *t = lv_timer_create(joy_release_cb, ms, NULL);
        lv_timer_set_repeat_count(t, 1);
    } else if (strcmp(sub, "a") == 0) {       // press A
        a_clicked(NULL);
    } else if (strcmp(sub, "reset") == 0) {
        farm_new(&st);
        st.tutorial_done = 1;
        dirty = true;
        refresh_plots(true);
        redraw_tile(5, 2);
        hud_refresh();
        tools_refresh();
        light_refresh();
    } else if (strcmp(sub, "state") != 0) {
        printf("farm commands: state, skip MIN, coins N, stamina N, rain live|on|off, mode fast|real, hour H, "
               "go left|right|up|down, tap COL ROW, shop mini|besi|apotek|warung|tani, close, joy X Y MS, a, npcs, fps MS, reset, selftest, "
               "mg OPP, mgtap X Y, mgpress roll|again|leave, mgstate\n");
    }
    int hh, mm;
    hour_now(&hh, &mm);
    printf("day %d %02d:%02d mode %s rain %s(now %s) coins %lu seeds %u/%u/%u/%u basket %u/%u/%u/%u tool %d "
           "player %d,%d area %s upgrades %d/%d mail %d stamina %u food %u/%u/%u/%u panel %s dialog %s\n",
           farm_day(&st), hh, mm, st.mode ? "real" : "fast", st.rain == 0 ? "live" : st.rain == 1 ? "off" : "on",
           raining() ? "yes" : "no", (unsigned long)st.coins, st.seeds[1], st.seeds[2], st.seeds[3], st.seeds[4],
           st.produce[1], st.produce[2], st.produce[3], st.produce[4], tool, pl_tx, pl_ty, world_area(area)->name,
           st.upgrades[0], st.upgrades[1], st.mail_unread, st.stamina, st.food[FARM_FOOD_ROTI], st.food[FARM_FOOD_KOPI],
           st.food[FARM_FOOD_JAMU], st.food[FARM_FOOD_JAMU_SUPER], panel_title ? lv_label_get_text(panel_title) : "-",
           dlg ? (dlg_shop ? "shopkeeper" : "open") : "-");
    printf("field (.=grass d=dug w=wet, crop letter c/o/t/m, upper case = ripe, digit = percent/10):\n");
    for (int y = 0; y < FARM_FIELD_H; y++) {
        char line[FARM_FIELD_W * 3 + 1];
        for (int x = 0; x < FARM_FIELD_W; x++) {
            const farm_plot_t *p = &st.plots[y * FARM_FIELD_W + x];
            char a = !p->tilled ? '.' : farm_plot_wet(&st, p) ? 'w' : 'd';
            char b = ' ', c = ' ';
            if (p->crop) {
                b = " cotm"[p->crop];
                if (farm_plot_stage(p) == FARM_STAGE_RIPE) {
                    b = (char)(b - 32);
                }
                int pc = farm_plot_percent(p) / 10;
                c = (char)('0' + (pc > 9 ? 9 : pc));
            }
            line[x * 3] = a;
            line[x * 3 + 1] = b;
            line[x * 3 + 2] = c;
        }
        line[FARM_FIELD_W * 3] = 0;
        printf("  %s\n", line);
    }
    bsp_display_unlock();
}

/* ======================================================================== game callbacks */

static void loop_cb(lv_timer_t *t)
{
    int64_t t0 = esp_timer_get_time();
    if (st_last_tick_us) {
        uint32_t gap = (uint32_t)(t0 - st_last_tick_us);
        st_gap_max_us = LV_MAX(st_gap_max_us, gap);
    }
    st_last_tick_us = t0;
    if (path_pos < path_len) {
        walk_step();
    } else if ((joy_vx != 0 || joy_vy != 0) && !panel) {
        joy_move();
    }
    if (rain_shown && !panel) {     // a panel covers the map: no need to animate under it
        rain_step();
    }
    if (!panel && !band_draw) {
        actors_tick();
        static uint8_t frame_tick;
        if (++frame_tick >= 10 && path_pos >= path_len && joy_vx == 0 && joy_vy == 0 && !dlg) {
            frame_tick = 0;
            int tx, ty;
            bool show = joystick_on && a_target(&tx, &ty) != ACT_NONE;
            if (show != !lv_obj_has_flag(cursor, LV_OBJ_FLAG_HIDDEN) ||
                (show && (lv_obj_get_x(cursor) != tx * TILE || lv_obj_get_y(cursor) != ty * TILE))) {
                player_place();
            }
        }
    }
    if (band_wait) {
        band_wait = false;
    } else if (light_row < MAP_H) {
        if (band_draw) {
            draw_band(light_row / TILE);
        }
        present(0, light_row, MAP_W, LIGHT_BAND);
        light_row += LIGHT_BAND;
        band_draw = band_draw && light_row < MAP_H;
    }
    uint32_t busy = (uint32_t)(esp_timer_get_time() - t0);
    st_ticks++;
    st_busy_us += busy;
    st_busy_max_us = LV_MAX(st_busy_max_us, busy);
}

static lv_obj_t *plain_obj(lv_obj_t *parent, int x, int y, int w, int h)
{
    lv_obj_t *o = lv_obj_create(parent);
    lv_obj_remove_style_all(o);
    lv_obj_set_pos(o, x, y);
    lv_obj_set_size(o, w, h);
    lv_obj_remove_flag(o, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_remove_flag(o, LV_OBJ_FLAG_SCROLLABLE);
    return o;
}

static void farm_create(lv_obj_t *parent, game_exit_cb_t on_exit)
{
    exit_cb = on_exit;
    root = parent;
    panel = NULL;
    path_len = path_pos = 0;
    pending = ACT_NONE;
    rain_shown = false;
    weather_asked_us = 0;

    canvas_buf = heap_caps_malloc(MAP_W * MAP_H * sizeof(uint16_t), MALLOC_CAP_SPIRAM);
    world_buf = heap_caps_malloc(MAP_W * MAP_H * sizeof(uint16_t), MALLOC_CAP_SPIRAM);
    if (!canvas_buf || !world_buf) {
        free(canvas_buf);
        free(world_buf);
        canvas_buf = world_buf = NULL;
        lv_obj_t *l = lv_label_create(root);
        lv_label_set_text(l, "Not enough memory for the game");
        lv_obj_center(l);
        return;
    }
    load();
    catch_up();
    nvs_handle_t h;
    uint8_t joy = 1;
    if (nvs_open(NVS_NS, NVS_READONLY, &h) == ESP_OK) {
        nvs_get_u8(h, NVS_KEY_JOY, &joy);
        nvs_close(h);
    }
    joystick_on = joy != 0;
    joy_vx = joy_vy = 0;
    img_a = NULL;
    lbl_a = NULL;
    tool_row = NULL;
    img_bag_tool = NULL;
    tool = TOOL_AUTO;
    if (st.seeds[seed_sel] == 0) {
        for (int c = FARM_CROP_CHILI; c < FARM_CROP_COUNT; c++) {
            if (st.seeds[c]) {
                seed_sel = c;
                break;
            }
        }
    }

    hud_create();

    map_box = plain_obj(root, 0, HUD_H, MAP_W, MAP_H);
    canvas = lv_canvas_create(map_box);
    lv_canvas_set_buffer(canvas, canvas_buf, MAP_W, MAP_H, LV_COLOR_FORMAT_RGB565);
    lv_obj_set_pos(canvas, 0, 0);
    lv_obj_add_flag(canvas, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(canvas, canvas_clicked, LV_EVENT_CLICKED, NULL);

    cursor = plain_obj(map_box, 0, 0, TILE, TILE);
    lv_obj_set_style_border_color(cursor, lv_color_white(), 0);
    lv_obj_set_style_border_width(cursor, 2, 0);
    lv_obj_set_style_border_opa(cursor, LV_OPA_80, 0);
    lv_obj_set_style_radius(cursor, 4, 0);
    lv_obj_add_flag(cursor, LV_OBJ_FLAG_HIDDEN);
    player_shadow = plain_obj(map_box, 0, 0, 20, 7);
    lv_obj_set_style_bg_color(player_shadow, lv_color_black(), 0);
    lv_obj_set_style_bg_opa(player_shadow, LV_OPA_30, 0);
    lv_obj_set_style_radius(player_shadow, LV_RADIUS_CIRCLE, 0);
    player_img = lv_image_create(map_box);
    lv_obj_remove_flag(player_img, LV_OBJ_FLAG_CLICKABLE);
    area = AREA_FARM;
    pl_tx = 3;
    pl_ty = 3;
    pl_x = pl_tx * TILE;
    pl_y = pl_ty * TILE;
    pl_dir = DIR_DOWN;
    pl_frame = 0;

    controls_create();
    dlg = NULL;
    dlg_pic = NULL;
    dlg_shop = 0;
    actors_load();
    light_key = -1;
    light_refresh();        // sets the light tables, draws nothing yet (world is empty)
    draw_all();
    refresh_plots(true);
    controls_show();
    hud_refresh();
    tools_refresh();

    last_us = esp_timer_get_time();
    acc_us = 0;
    save_countdown = SAVE_EVERY_S;
    loop_timer = lv_timer_create(loop_cb, LOOP_MS, NULL);
    weather_check();
    dev_console_register("farm", console_cmd);

    if (!st.tutorial_done) {
        open_help();
    }
    ESP_LOGI(TAG, "started: day %d, %lu coins", farm_day(&st), (unsigned long)st.coins);
}

static void farm_destroy(void)
{
    dev_console_unregister("farm");
    if (loop_timer) {
        lv_timer_delete(loop_timer);
        loop_timer = NULL;
    }
    if (canvas_buf) {
        time_step();
        save();
    }
    farm_mg_closing();
    farm_mg_release();
    // LVGL objects are deleted with their parent by the games menu / state machine
    root = NULL;
    dlg = NULL;
    dlg_pic = NULL;
    btn_bag = NULL;
    if (vn_px) {
        lv_async_call(free, vn_px);         // may still be drawn until the image object is gone
        vn_px = NULL;
    }
    panel = NULL;
    canvas = NULL;
    if (canvas_buf) {
        // the canvas object may still be drawn until it is deleted: free on the next LVGL cycle
        lv_async_call(free, canvas_buf);
        lv_async_call(free, world_buf);
        canvas_buf = NULL;
        world_buf = NULL;
    }
}

static void farm_tick(void)
{
    if (!canvas_buf) {
        return;
    }
    time_step();
    refresh_plots(false);
    hud_refresh();
    light_refresh();
    weather_check();
    if (--save_countdown <= 0) {
        save_countdown = SAVE_EVERY_S;
        if (dirty) {
            save();
        }
    }
}

static void farm_event(app_event_t event, int arg)
{
    if (!canvas_buf) {
        return;
    }
    switch (event) {
    case APP_EVT_WEATHER_UPDATED:
        hud_refresh();
        light_refresh();
        break;
    case APP_EVT_WIFI_UP:
        weather_check();
        break;
    case APP_EVT_BT_MESSAGE:
        if (bt_svc_get_message(st.letter, sizeof(st.letter))) {
            st.mail_unread = 1;
            dirty = true;
            redraw_tile(5, 2);
            hud_refresh();
            float_text(5, 2, "You've got mail!", COL_GOLD);
        }
        break;
    default:
        break;
    }
}

const game_desc_t farm_game = {
    .name = "Tani Santuy",
    .desc = "Relaxed farming. Dig, plant, water, sell. Real rain waters your field.",
    .icon = &farm_img[FARM_IMG_APP_ICON],
    .color = 0x7CB342,
    .create = farm_create,
    .destroy = farm_destroy,
    .on_tick = farm_tick,
    .on_event = farm_event,
};
