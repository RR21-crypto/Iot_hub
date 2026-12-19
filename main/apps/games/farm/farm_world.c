#include <stddef.h>
#include "farm_world.h"

/*
 * World layout (left/right along the main road on row 3, up/down through gaps in the top or
 * bottom row):
 *
 *   MINE - RANCH - FARM - LANE - TOWN - BEACH
 *                   |             |
 *                 RIVER          HALL
 */

#define N(a) (sizeof(a) / sizeof((a)[0]))

static const area_thing_t farm_things[] = {
    { 2, 0, 3, 3, FARM_PIX_HOUSE, NULL, 1 },
    { 9, 0, 2, 2, FARM_PIX_STALL, NULL, 0 },
};

static const area_thing_t lane_things[] = {
    { 1, 0, 3, 3, FARM_PIX_HOUSE, "House for sale", 1 },
    { 5, 0, 3, 3, FARM_PIX_HOUSE, "House for sale", 1 },
    { 9, 0, 3, 3, FARM_PIX_HOUSE, "House for sale", 1 },
    { 2, 5, 3, 3, FARM_PIX_HOUSE, "House for sale", 1 },
    { 9, 5, 3, 3, FARM_PIX_HOUSE, "House for sale", 1 },
};

static const area_thing_t town_things[] = {
    { 0, 0, 3, 3, FARM_PIX_HOUSE, "Toko Besi Bayu", 1 },
    { 4, 0, 2, 2, FARM_PIX_STALL, NULL, 0 },
    { 7, 0, 3, 3, FARM_PIX_HOUSE, "Apotek Laras", 1 },
    { 11, 0, 3, 3, FARM_PIX_HOUSE, "Warung Bu Sri", 1 },
    { 1, 5, 3, 3, FARM_PIX_HOUSE, "Toko Tani Bu Wati", 1 },
    { 11, 5, 3, 3, FARM_PIX_HOUSE, "Bengkel Pak Joko", 1 },
};

static const area_thing_t beach_things[] = {
    { 4, 5, 3, 3, FARM_PIX_HOUSE, "Pondok Pak Tarno", 1 },
};

static const area_thing_t hall_things[] = {
    { 1, 2, 3, 3, FARM_PIX_HOUSE, "Balai Desa", 1 },
    { 11, 2, 3, 3, FARM_PIX_HOUSE, "Sekolah", 1 },
};

static const area_thing_t ranch_things[] = {
    { 3, 0, 3, 3, FARM_PIX_HOUSE, "Rumah Bu Ratna", 1 },
    { 1, 5, 3, 3, FARM_PIX_HOUSE, "Kandang Ayam", 0 },
    { 9, 5, 3, 3, FARM_PIX_HOUSE, "Kandang Sapi", 0 },
};

static const area_thing_t mine_things[] = {
    { 8, 5, 3, 3, FARM_PIX_HOUSE, "Petilasan Mbah Wiryo", 0 },
};

static const area_t areas[AREA_COUNT] = {
    [AREA_FARM] = {
        .name = "Kebun Mbah",
        .rows = {
            "TTHHH....SS.TTT",
            "T.HHH....SS..TT",
            "..HHHM.......fT",
            "ppppppppppppppp",
            "f...........B..",
            "..########.....",
            "..########..www",
            "..########.wwww",
            "..########.wwww",
            "T.f....p....wwT",
            "TT..R..p..T..TT",
        },
        .exit = { AREA_RANCH, AREA_LANE, -1, AREA_RIVER },
        .things = farm_things, .thing_count = N(farm_things),
    },
    [AREA_LANE] = {
        .name = "Jalan Kenanga",
        .rows = {
            "TKKK.KKK.KKK.TT",
            "TKKK.KKK.KKK..T",
            ".KKK.KKK.KKK...",
            "ppppppppppppppp",
            "...............",
            "f.KKK....KKK..f",
            "..KKK..T.KKK...",
            "..KKK....KKK...",
            "T.............T",
            "TT.f....T..f.TT",
            "TTTTTTTTTTTTTTT",
        },
        .exit = { AREA_FARM, AREA_TOWN, -1, -1 },
        .things = lane_things, .thing_count = N(lane_things),
    },
    [AREA_TOWN] = {
        .name = "Pusat Kota",
        .rows = {
            "KKK.SS.KKK.KKKT",
            "KKK.SS.KKK.KKK.",
            "KKK....KKK.KKK.",
            "ppppppppppppppp",
            "......ppp......",
            ".KKK..ppp..KKK.",
            ".KKK..ppp..KKK.",
            ".KKK..ppp..KKK.",
            "......ppp......",
            "T.f...ppp...f.T",
            "TT....ppp....TT",
        },
        .exit = { AREA_LANE, AREA_BEACH, -1, AREA_HALL },
        .things = town_things, .thing_count = N(town_things),
    },
    [AREA_BEACH] = {
        .name = "Pantai",
        .rows = {
            "TTT...sswwwwwww",
            "T....ssswwwwwww",
            "....sssswwwwwww",
            "pppppssswwwwwww",
            "....sssswwwwwww",
            "T...KKKsswwwwww",
            "....KKKsswwwwww",
            "....KKKssswwwww",
            "T....ssssswwwww",
            "TT...ssssswwwww",
            "TTT..sssssswwww",
        },
        .exit = { AREA_TOWN, -1, -1, -1 },
        .things = beach_things, .thing_count = N(beach_things),
    },
    [AREA_HALL] = {
        .name = "Balai Desa",
        .rows = {
            "TT....ppp....TT",
            "T.....ppp.....T",
            ".KKK..ppp..KKK.",
            ".KKK..ppp..KKK.",
            ".KKK..ppp..KKK.",
            "..p...ppp...p..",
            "..pppppppppppp.",
            "..f....T....f..",
            "...............",
            "T......R......T",
            "TTTTTTTTTTTTTTT",
        },
        .exit = { -1, -1, AREA_TOWN, -1 },
        .things = hall_things, .thing_count = N(hall_things),
    },
    [AREA_RIVER] = {
        .name = "Sungai",
        .rows = {
            "TT...ppppp...TT",
            "T......p......T",
            "..f....p....f..",
            "wwwwwwwpwwwwwww",
            "wwwwwwwpwwwwwww",
            ".......p.......",
            "..T....p....T..",
            "....wwwwwww....",
            "T...wwwwwww...T",
            "TT...wwwww...TT",
            "TTTTTTTTTTTTTTT",
        },
        .exit = { -1, -1, AREA_FARM, -1 },
        .things = NULL, .thing_count = 0,
    },
    [AREA_RANCH] = {
        .name = "Peternakan",
        .rows = {
            "TTTKKK....TTTTT",
            "T..KKK.......TT",
            "...KKK.........",
            "ppppppppppppppp",
            "...............",
            ".KKK.....KKK...",
            ".KKK..f..KKK...",
            ".KKK.....KKK...",
            "...............",
            "T.f.......f...T",
            "TTTTTTTTTTTTTTT",
        },
        .exit = { AREA_MINE, AREA_FARM, -1, -1 },
        .things = ranch_things, .thing_count = N(ranch_things),
    },
    [AREA_MINE] = {
        .name = "Tambang",
        .rows = {
            "TTTTTTTTTTTTTTT",
            "TRR.R.....TTTTT",
            "R.R...R......TT",
            "..R..pppppppppp",
            "R...R..R.......",
            ".RR.....KKK.T..",
            "R..R....KKK.TT.",
            "..R..R..KKK..TT",
            "R.R.....R..f..T",
            "RR..R..R..TT.TT",
            "TTTTTTTTTTTTTTT",
        },
        .exit = { -1, AREA_RANCH, -1, -1 },
        .things = mine_things, .thing_count = N(mine_things),
    },
};

const area_t *world_area(int id)
{
    if (id < 0 || id >= AREA_COUNT) {
        id = AREA_FARM;
    }
    return &areas[id];
}
