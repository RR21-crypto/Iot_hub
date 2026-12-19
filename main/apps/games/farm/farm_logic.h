/*
 * Tani Santuy: the rules of the farm, without any drawing (no LVGL here).
 *
 * The field is a block of plots. A plot is dug with the hoe, gets a seed, and the crop grows only
 * while the soil is wet (watering can or rain). When it is fully grown it is harvested into the
 * basket and sold at the shipping box for coins, which buy more seeds and bigger tools.
 *
 * Time is "game seconds" (state.clock). The game turns real seconds into game seconds:
 *   FARM_MODE_FAST  1 game day = FARM_FAST_DAY_SECS real seconds, paused while the game is closed
 *   FARM_MODE_REAL  1 game second = 1 real second, crops also grow while the board is off (RTC)
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define FARM_DAY_SECS           86400u
#define FARM_FAST_DAY_SECS      240u                    // fast mode: one day every 4 minutes
#define FARM_FAST_FACTOR        (FARM_DAY_SECS / FARM_FAST_DAY_SECS)
#define FARM_WATER_SECS         FARM_DAY_SECS           // watered soil stays wet for one game day
#define FARM_START_CLOCK        (6u * 3600u)            // a new farm starts on day 1 at 06:00

#define FARM_FIELD_X            2                       // field position on the map (tiles)
#define FARM_FIELD_Y            5
#define FARM_FIELD_W            8
#define FARM_FIELD_H            4
#define FARM_PLOTS              (FARM_FIELD_W * FARM_FIELD_H)

#define FARM_SAVE_VERSION       2                       // 1 -> 2: stamina and carried food appended
#define FARM_STAMINA_MAX        100
#define FARM_LETTER_LEN         100

typedef enum {
    FARM_CROP_NONE,
    FARM_CROP_CHILI,
    FARM_CROP_CORN,
    FARM_CROP_TOMATO,
    FARM_CROP_MELON,
    FARM_CROP_COUNT,
} farm_crop_t;

typedef enum {
    FARM_MODE_FAST,
    FARM_MODE_REAL,
} farm_mode_t;

typedef enum {
    FARM_RAIN_LIVE,     // rain when the Weather service says it rains here
    FARM_RAIN_OFF,
    FARM_RAIN_ON,
} farm_rain_t;

typedef enum {
    FARM_UPGRADE_HOE,   // digs 3x3
    FARM_UPGRADE_CAN,   // waters 3x3
    FARM_UPGRADE_COUNT,
} farm_upgrade_t;

// Food and drink: meals are eaten at the warung, the rest is carried in the bag
typedef enum {
    FARM_FOOD_TEH,
    FARM_FOOD_NASI,
    FARM_FOOD_SOTO,
    FARM_FOOD_ROTI,
    FARM_FOOD_KOPI,
    FARM_FOOD_JAMU,
    FARM_FOOD_JAMU_SUPER,
    FARM_FOOD_COUNT,
} farm_food_t;

typedef struct {
    const char *name;
    uint16_t price;
    uint8_t stamina;        // given back when eaten
    uint8_t carry;          // 1 = goes into the bag, 0 = eaten on the spot
} farm_food_info_t;

// Shops: what a counter (or the farm stall) sells
typedef enum {
    FARM_SHOP_NONE,
    FARM_SHOP_STALL,        // farm stall: basic seeds
    FARM_SHOP_TANI,         // Toko Tani: every seed
    FARM_SHOP_BESI,         // Toko Besi: tool upgrades
    FARM_SHOP_WARUNG,       // meals
    FARM_SHOP_APOTEK,       // jamu
    FARM_SHOP_MINI,         // bread and coffee
    FARM_SHOP_COUNT,
} farm_shop_t;

typedef enum {
    FARM_BUY_OK,
    FARM_BUY_NO_COINS,
    FARM_BUY_FULL,          // meal while not hungry, or the bag holds 99 already
} farm_buy_t;

typedef enum {
    FARM_STAGE_EMPTY = -1,
    FARM_STAGE_SEED,
    FARM_STAGE_SPROUT,
    FARM_STAGE_YOUNG,
    FARM_STAGE_RIPE,
} farm_stage_t;

typedef struct {
    const char *name;
    uint16_t seed_price;
    uint16_t sell_price;
    uint8_t days;           // watered days to grow
} farm_crop_info_t;

typedef struct {
    uint8_t tilled;
    uint8_t crop;           // farm_crop_t
    uint32_t growth;        // game seconds grown (only while wet)
    uint32_t wet_until;     // soil is wet while clock < wet_until
} farm_plot_t;

typedef struct {
    uint16_t version;
    uint8_t mode;           // farm_mode_t
    uint8_t rain;           // farm_rain_t
    uint32_t clock;         // game seconds since the farm was started (day 1 = 0..86399)
    int64_t saved_epoch;    // local time (RTC, seconds) of the last save, 0 = unknown
    uint32_t coins;
    uint16_t seeds[FARM_CROP_COUNT];
    uint16_t produce[FARM_CROP_COUNT];
    uint8_t upgrades[FARM_UPGRADE_COUNT];
    uint8_t mail_unread;
    uint8_t tutorial_done;
    uint32_t harvested;     // statistics
    uint32_t earned;
    char letter[FARM_LETTER_LEN + 1];
    farm_plot_t plots[FARM_PLOTS];
    // version 2
    uint8_t stamina;        // 0..FARM_STAMINA_MAX, full again every new day
    uint8_t food[FARM_FOOD_COUNT];      // carried food
    uint8_t game_won[16];   // mini games: day of the last prize per opponent (16 bit, low byte first)
    uint8_t spare[24];      // room for later fields without another save version
} farm_state_t;

// Offset where version 2 fields start (a version 1 save ends there, plus padding)
#define FARM_V1_SIZE_MIN        offsetof(farm_state_t, stamina)

const farm_crop_info_t *farm_crop_info(farm_crop_t crop);

uint16_t farm_upgrade_price(farm_upgrade_t up);

const char *farm_upgrade_name(farm_upgrade_t up);

/**
 * @brief A new farm: some coins, chili seeds, nothing dug
 */
void farm_new(farm_state_t *s);

/**
 * @brief Let time pass: crops on wet soil grow, rain wets every dug plot
 */
void farm_advance(farm_state_t *s, uint32_t game_secs, bool raining);

/**
 * @return plot index for a map tile, or -1 if the tile is not part of the field
 */
int farm_plot_at(int tx, int ty);

farm_stage_t farm_plot_stage(const farm_plot_t *p);

bool farm_plot_wet(const farm_state_t *s, const farm_plot_t *p);

/**
 * @return growth in percent (0..100) of the crop on this plot
 */
int farm_plot_percent(const farm_plot_t *p);

/* Actions. `plot` is an index from farm_plot_at(). Each returns how many plots changed (0 = nothing). */
int farm_dig(farm_state_t *s, int plot);
int farm_water(farm_state_t *s, int plot);
int farm_plant(farm_state_t *s, int plot, farm_crop_t crop);

/**
 * @return the crop that was harvested, or FARM_CROP_NONE if nothing was ripe
 */
farm_crop_t farm_harvest(farm_state_t *s, int plot);

/**
 * @return coins earned by selling everything in the basket
 */
uint32_t farm_sell_all(farm_state_t *s);

bool farm_buy_seeds(farm_state_t *s, farm_crop_t crop, int count);

bool farm_buy_upgrade(farm_state_t *s, farm_upgrade_t up);

int farm_basket_count(const farm_state_t *s);

const farm_food_info_t *farm_food_info(farm_food_t food);

/**
 * @brief Buy food: a meal is eaten at once (stamina), anything else goes into the bag
 */
farm_buy_t farm_buy_food(farm_state_t *s, farm_food_t food);

/**
 * @brief Eat something from the bag. Returns false if there is none or stamina is full.
 */
bool farm_eat(farm_state_t *s, farm_food_t food);

/**
 * @brief Spend stamina on work. Returns false (and spends nothing) if there is not enough.
 */
bool farm_tire(farm_state_t *s, int cost);

/**
 * @brief Bring an old save up to this version (fills new fields). len = bytes that were read.
 * @return false if the data cannot be used
 */
bool farm_upgrade_save(farm_state_t *s, size_t len);

int farm_day(const farm_state_t *s);

/**
 * @brief Time of day of the game clock in minutes (0..1439)
 */
int farm_minute_of_day(const farm_state_t *s);
