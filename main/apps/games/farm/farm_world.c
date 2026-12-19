#include <stddef.h>
#include "farm_world.h"

/*
 * World layout (left/right along the main road on row 3, up/down through gaps in the top or
 * bottom row):
 *
 *   MINE - RANCH - FARM - LANE - TOWN - BEACH
 *                   |             |
 *                 RIVER          HALL
 *
 * Pictures come from Kenney's CC0 packs (see tools/make_farm_art.py). A thing's tiles must be
 * marked in the rows (K, or H / S / X) so they block walking.
 */

#define N(a) (sizeof(a) / sizeof((a)[0]))

static const area_thing_t farm_things[] = {
    { 2, 0, 3, 3, FARM_PIX_HOUSE, NULL },
    { 9, 0, 2, 2, FARM_PIX_STALL, NULL },
};

static const area_thing_t lane_things[] = {
    { 1, 0, 3, 3, FARM_PIX_HOUSE_SALE, "House for sale" },
    { 5, 0, 3, 3, FARM_PIX_HOUSE_SALE2, "House for sale" },
    { 9, 0, 3, 3, FARM_PIX_HOUSE_SALE, "House for sale" },
    { 1, 5, 3, 3, FARM_PIX_HOUSE_SALE2, "House for sale" },
    { 10, 5, 3, 3, FARM_PIX_HOUSE_SALE, "House for sale" },
};

static const area_thing_t town_things[] = {
    { 0, 0, 3, 3, FARM_PIX_SHOP_TOOLS, "Toko Besi Bayu" },
    { 4, 0, 2, 2, FARM_PIX_STALL, NULL },
    { 7, 0, 3, 3, FARM_PIX_SHOP_PHARMACY, "Apotek Laras" },
    { 11, 0, 3, 3, FARM_PIX_SHOP_WARUNG, "Warung Bu Sri" },
    { 1, 6, 3, 3, FARM_PIX_SHOP_TANI, "Toko Tani Bu Wati" },
    { 11, 6, 3, 3, FARM_PIX_SHOP_CARPENTER, "Bengkel Pak Joko" },
};

static const area_thing_t beach_things[] = {
    { 4, 6, 2, 3, FARM_PIX_HUT, "Pondok Pak Tarno" },
};

static const area_thing_t hall_things[] = {
    { 0, 2, 5, 3, FARM_PIX_HALL, "Balai Desa" },
    { 10, 2, 4, 3, FARM_PIX_SCHOOL, "Sekolah" },
    { 14, 2, 1, 2, FARM_PIX_FLAG, NULL },
};

static const area_thing_t ranch_things[] = {
    { 3, 0, 3, 3, FARM_PIX_HOUSE_RANCH, "Rumah Bu Ratna" },
    { 2, 6, 2, 3, FARM_PIX_COOP, "Kandang Ayam" },
    { 9, 6, 4, 3, FARM_PIX_BARN, "Kandang Sapi" },
};

static const area_thing_t mine_things[] = {
    { 1, 1, 2, 2, FARM_PIX_CAVE, "Gua Tambang" },
    { 8, 6, 3, 2, FARM_PIX_SHRINE, "Petilasan Mbah Wiryo" },
};

static const area_t areas[AREA_COUNT] = {
    [AREA_FARM] = {
        .name = "Kebun Mbah",
        .rows = {
            "TTHHH....SS.TTT",
            "T.HHH....SS..TT",
            "..HHHM.......fT",
            "ppppppppppppppp",
            "f.........p.B..",
            "..########p....",
            "..########p.www",
            "..########p.www",
            "..########p.www",
            "T.........p..wT",
            "T.f.FFFF..p..TT",
            "TT.hFvvF..p.RTT",
            "TTT.......p.TTT",
        },
        .exit = { AREA_RANCH, AREA_LANE, -1, AREA_RIVER },
        .things = farm_things, .thing_count = N(farm_things),
    },
    [AREA_LANE] = {
        .name = "Jalan Kenanga",
        .rows = {
            "TKKK.KKK.KKK.TT",
            "TKKK.KKK.KKK..T",
            ".KKK.KKK.KKK..f",
            "ppppppppppppppp",
            "f......p.......",
            ".KKK...p..KKK..",
            ".KKK...p..KKK..",
            ".KKK...p..KKK..",
            "..pppppppppp...",
            "T.....f.....FFF",
            "TT..b.....T...T",
            "TTT....FFFF..TT",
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
            "KKK.g..KKK.KKK.",
            "ppppppppppppppp",
            "....rrrrrrr....",
            "....rrrrrrr....",
            ".KKKrrrWrrr.KKK",
            ".KKKrrrrrrr.KKK",
            ".KKKrrrrrrr.KKK",
            "f...rrrrrrr...f",
            "T.o...ppp...c.T",
            "TT....ppp....TT",
            "TTT...ppp...TTT",
        },
        .exit = { AREA_LANE, AREA_BEACH, -1, AREA_HALL },
        .things = town_things, .thing_count = N(town_things),
    },
    [AREA_BEACH] = {
        .name = "Pantai",
        .rows = {
            "TTT...ssswwwwww",
            "T....ssswwwwwww",
            "....ssssswwwwww",
            "pppppsssswwwwww",
            "....sssssswwwww",
            "T..ssssssswwwww",
            "T..sKKsssswwwww",
            "...sKKssssswwww",
            "...sKKssssswwww",
            "T...sssssssswww",
            "TT..sssssssswww",
            "TTT..ssssssswww",
            "TTTT.sssssssssw",
        },
        .exit = { AREA_TOWN, -1, -1, -1 },
        .things = beach_things, .thing_count = N(beach_things),
    },
    [AREA_HALL] = {
        .name = "Balai Desa",
        .rows = {
            "TT....ppp....TT",
            "T.....ppp.....T",
            "KKKKK.ppp.KKKKX",
            "KKKKK.ppp.KKKKX",
            "KKKKK.ppp.KKKK.",
            "..p...ppp..p...",
            "..pppppppppp...",
            "f.....rrr.....f",
            "......rWr......",
            "T.....rrr.....T",
            "T..b.......b..T",
            "TT...FFFFF...TT",
            "TTTTTTTTTTTTTTT",
        },
        .exit = { -1, -1, AREA_TOWN, -1 },
        .things = hall_things, .thing_count = N(hall_things),
    },
    [AREA_RIVER] = {
        .name = "Sungai",
        .rows = {
            "TT....ppppp..TT",
            "T.......p.....T",
            "..f.....p...f..",
            "wwwwwwww=wwwwww",
            "wwwwwwww=wwwwww",
            "........p......",
            "..T.....p...T..",
            "......ppp......",
            "....wwwwwww....",
            "T...wwwwwww...T",
            "T....wwwww....T",
            "TT...........TT",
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
            "...KKK..g......",
            "ppppppppppppppp",
            ".....p.....p...",
            "FFFF.p.FFFFpFFF",
            "F.KK.p.F.KKKK.F",
            "F.KK...F.KKKK.F",
            "F.KK.h.F.KKKK.F",
            "F......F......F",
            "F.h....F...h..F",
            "FFFFFFFFFFFFFFF",
            "TTTTTTTTTTTTTTT",
        },
        .exit = { AREA_MINE, AREA_FARM, -1, -1 },
        .things = ranch_things, .thing_count = N(ranch_things),
    },
    [AREA_MINE] = {
        .name = "Tambang",
        .rows = {
            "TTTTTTTTTTTTTTT",
            "TKKRpppO...TTTT",
            "RKKppRppR....TT",
            "ppppppppppppppp",
            "RppRpppO.......",
            "pRO.pp...g..T..",
            "RppR....KKK.TT.",
            "ppO.pR..KKK..TT",
            "RpR..p.m...f..T",
            "RRppR..R..TT.TT",
            "TpOppR...m...TT",
            "TTRpppR....TTTT",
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
