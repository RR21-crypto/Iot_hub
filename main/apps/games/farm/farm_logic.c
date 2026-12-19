/*
 * Tani Santuy: rules of the farm. See farm_logic.h.
 */
#include <stdio.h>
#include <string.h>
#include "farm_logic.h"

static const farm_crop_info_t crops[FARM_CROP_COUNT] = {
    [FARM_CROP_NONE]   = { "-",          0,   0, 0 },
    [FARM_CROP_CHILI]  = { "Chili",     10,  25, 1 },
    [FARM_CROP_CORN]   = { "Corn",      20,  55, 2 },
    [FARM_CROP_TOMATO] = { "Tomato",    30,  90, 3 },
    [FARM_CROP_MELON]  = { "Watermelon", 60, 210, 5 },
};

static const farm_food_info_t foods[FARM_FOOD_COUNT] = {
    [FARM_FOOD_TEH]        = { "Teh manis",          5,  15, 0 },
    [FARM_FOOD_NASI]       = { "Nasi pecel",        15,  40, 0 },
    [FARM_FOOD_SOTO]       = { "Soto ayam",         30,  75, 0 },
    [FARM_FOOD_ROTI]       = { "Roti",              10,  25, 1 },
    [FARM_FOOD_KOPI]       = { "Kopi susu",         15,  35, 1 },
    [FARM_FOOD_JAMU]       = { "Jamu kunyit",       25,  50, 1 },
    [FARM_FOOD_JAMU_SUPER] = { "Jamu beras kencur", 45, 100, 1 },
};

static const uint16_t upgrade_prices[FARM_UPGRADE_COUNT] = { 200, 300 };
static const char *const upgrade_names[FARM_UPGRADE_COUNT] = { "Big hoe", "Big can" };

const farm_crop_info_t *farm_crop_info(farm_crop_t crop)
{
    return &crops[crop < FARM_CROP_COUNT ? crop : FARM_CROP_NONE];
}

uint16_t farm_upgrade_price(farm_upgrade_t up)
{
    return upgrade_prices[up];
}

const char *farm_upgrade_name(farm_upgrade_t up)
{
    return upgrade_names[up];
}

static uint32_t grow_secs(farm_crop_t crop)
{
    return (uint32_t)crops[crop].days * FARM_DAY_SECS;
}

void farm_new(farm_state_t *s)
{
    memset(s, 0, sizeof(*s));
    s->version = FARM_SAVE_VERSION;
    s->mode = FARM_MODE_FAST;
    s->rain = FARM_RAIN_LIVE;
    s->clock = FARM_START_CLOCK;
    s->coins = 30;
    s->seeds[FARM_CROP_CHILI] = 6;
    s->stamina = FARM_STAMINA_MAX;
    s->mail_unread = 1;
    snprintf(s->letter, sizeof(s->letter), "%s",
             "Welcome to your farm! Dig, plant, water, then sell at the box. Real rain waters the field.");
}

void farm_advance(farm_state_t *s, uint32_t dt, bool raining)
{
    if ((s->clock + dt) / FARM_DAY_SECS != s->clock / FARM_DAY_SECS) {
        s->stamina = FARM_STAMINA_MAX;      // a new day: rested
    }
    for (int i = 0; i < FARM_PLOTS; i++) {
        farm_plot_t *p = &s->plots[i];
        if (!p->tilled) {
            continue;
        }
        if (raining) {
            p->wet_until = s->clock + dt + FARM_WATER_SECS;
        }
        if (p->crop == FARM_CROP_NONE) {
            continue;
        }
        uint32_t wet = 0;
        if (raining) {
            wet = dt;
        } else if (p->wet_until > s->clock) {
            wet = p->wet_until - s->clock;
            wet = wet < dt ? wet : dt;
        }
        uint32_t full = grow_secs(p->crop);
        p->growth = (p->growth + wet > full) ? full : p->growth + wet;
    }
    s->clock += dt;
}

int farm_plot_at(int tx, int ty)
{
    int x = tx - FARM_FIELD_X;
    int y = ty - FARM_FIELD_Y;
    if (x < 0 || y < 0 || x >= FARM_FIELD_W || y >= FARM_FIELD_H) {
        return -1;
    }
    return y * FARM_FIELD_W + x;
}

farm_stage_t farm_plot_stage(const farm_plot_t *p)
{
    if (p->crop == FARM_CROP_NONE) {
        return FARM_STAGE_EMPTY;
    }
    uint32_t full = grow_secs(p->crop);
    if (p->growth >= full) {
        return FARM_STAGE_RIPE;
    }
    if (p->growth * 2 >= full) {
        return FARM_STAGE_YOUNG;
    }
    if (p->growth * 5 >= full) {
        return FARM_STAGE_SPROUT;
    }
    return FARM_STAGE_SEED;
}

bool farm_plot_wet(const farm_state_t *s, const farm_plot_t *p)
{
    return p->tilled && p->wet_until > s->clock;
}

int farm_plot_percent(const farm_plot_t *p)
{
    if (p->crop == FARM_CROP_NONE) {
        return 0;
    }
    return (int)((uint64_t)p->growth * 100 / grow_secs(p->crop));
}

// Call fn for the plot and, with the upgrade, its 8 neighbours. Returns the sum of fn's results.
static int for_area(farm_state_t *s, int plot, bool big, int (*fn)(farm_state_t *, farm_plot_t *))
{
    if (plot < 0 || plot >= FARM_PLOTS) {
        return 0;
    }
    int px = plot % FARM_FIELD_W, py = plot / FARM_FIELD_W;
    int r = big ? 1 : 0, n = 0;
    for (int y = py - r; y <= py + r; y++) {
        for (int x = px - r; x <= px + r; x++) {
            if (x >= 0 && y >= 0 && x < FARM_FIELD_W && y < FARM_FIELD_H) {
                n += fn(s, &s->plots[y * FARM_FIELD_W + x]);
            }
        }
    }
    return n;
}

static int dig_one(farm_state_t *s, farm_plot_t *p)
{
    if (p->tilled) {
        return 0;
    }
    p->tilled = 1;
    p->wet_until = 0;
    return 1;
}

static int water_one(farm_state_t *s, farm_plot_t *p)
{
    if (!p->tilled) {
        return 0;
    }
    if (p->wet_until > s->clock) {
        return 0;       // still wet: watering again changes nothing (and costs nothing)
    }
    p->wet_until = s->clock + FARM_WATER_SECS;
    return 1;
}

int farm_dig(farm_state_t *s, int plot)
{
    return for_area(s, plot, s->upgrades[FARM_UPGRADE_HOE], dig_one);
}

int farm_water(farm_state_t *s, int plot)
{
    return for_area(s, plot, s->upgrades[FARM_UPGRADE_CAN], water_one);
}

int farm_plant(farm_state_t *s, int plot, farm_crop_t crop)
{
    if (plot < 0 || plot >= FARM_PLOTS || crop <= FARM_CROP_NONE || crop >= FARM_CROP_COUNT) {
        return 0;
    }
    farm_plot_t *p = &s->plots[plot];
    if (!p->tilled || p->crop != FARM_CROP_NONE || s->seeds[crop] == 0) {
        return 0;
    }
    s->seeds[crop]--;
    p->crop = crop;
    p->growth = 0;
    return 1;
}

farm_crop_t farm_harvest(farm_state_t *s, int plot)
{
    if (plot < 0 || plot >= FARM_PLOTS) {
        return FARM_CROP_NONE;
    }
    farm_plot_t *p = &s->plots[plot];
    if (farm_plot_stage(p) != FARM_STAGE_RIPE) {
        return FARM_CROP_NONE;
    }
    farm_crop_t crop = p->crop;
    if (s->produce[crop] < UINT16_MAX) {
        s->produce[crop]++;
    }
    s->harvested++;
    p->crop = FARM_CROP_NONE;
    p->growth = 0;
    return crop;
}

uint32_t farm_sell_all(farm_state_t *s)
{
    uint32_t total = 0;
    for (int c = 1; c < FARM_CROP_COUNT; c++) {
        total += (uint32_t)s->produce[c] * crops[c].sell_price;
        s->produce[c] = 0;
    }
    s->coins += total;
    s->earned += total;
    return total;
}

bool farm_buy_seeds(farm_state_t *s, farm_crop_t crop, int count)
{
    if (crop <= FARM_CROP_NONE || crop >= FARM_CROP_COUNT || count <= 0) {
        return false;
    }
    uint32_t cost = (uint32_t)crops[crop].seed_price * count;
    if (s->coins < cost || s->seeds[crop] + count > UINT16_MAX) {
        return false;
    }
    s->coins -= cost;
    s->seeds[crop] += count;
    return true;
}

bool farm_buy_upgrade(farm_state_t *s, farm_upgrade_t up)
{
    if (up >= FARM_UPGRADE_COUNT || s->upgrades[up] || s->coins < upgrade_prices[up]) {
        return false;
    }
    s->coins -= upgrade_prices[up];
    s->upgrades[up] = 1;
    return true;
}

int farm_basket_count(const farm_state_t *s)
{
    int n = 0;
    for (int c = 1; c < FARM_CROP_COUNT; c++) {
        n += s->produce[c];
    }
    return n;
}

int farm_day(const farm_state_t *s)
{
    return (int)(s->clock / FARM_DAY_SECS) + 1;
}

int farm_minute_of_day(const farm_state_t *s)
{
    return (int)((s->clock % FARM_DAY_SECS) / 60);
}

const farm_food_info_t *farm_food_info(farm_food_t food)
{
    return &foods[food < FARM_FOOD_COUNT ? food : 0];
}

static void add_stamina(farm_state_t *s, int n)
{
    s->stamina = (uint8_t)(s->stamina + n > FARM_STAMINA_MAX ? FARM_STAMINA_MAX : s->stamina + n);
}

farm_buy_t farm_buy_food(farm_state_t *s, farm_food_t food)
{
    if (food >= FARM_FOOD_COUNT) {
        return FARM_BUY_FULL;
    }
    const farm_food_info_t *f = &foods[food];
    if (s->coins < f->price) {
        return FARM_BUY_NO_COINS;
    }
    if (f->carry ? s->food[food] >= 99 : s->stamina >= FARM_STAMINA_MAX) {
        return FARM_BUY_FULL;
    }
    s->coins -= f->price;
    if (f->carry) {
        s->food[food]++;
    } else {
        add_stamina(s, f->stamina);
    }
    return FARM_BUY_OK;
}

bool farm_eat(farm_state_t *s, farm_food_t food)
{
    if (food >= FARM_FOOD_COUNT || s->food[food] == 0 || s->stamina >= FARM_STAMINA_MAX) {
        return false;
    }
    s->food[food]--;
    add_stamina(s, foods[food].stamina);
    return true;
}

bool farm_tire(farm_state_t *s, int cost)
{
    if (s->stamina < cost) {
        return false;
    }
    s->stamina = (uint8_t)(s->stamina - cost);
    return true;
}

bool farm_upgrade_save(farm_state_t *s, size_t len)
{
    if (s->version == FARM_SAVE_VERSION && len == sizeof(*s)) {
        return true;
    }
    if (s->version == 1 && len >= FARM_V1_SIZE_MIN && len < sizeof(*s)) {
        memset((uint8_t *)s + FARM_V1_SIZE_MIN, 0, sizeof(*s) - FARM_V1_SIZE_MIN);
        s->stamina = FARM_STAMINA_MAX;
        s->version = FARM_SAVE_VERSION;
        return true;
    }
    return false;
}
