#include <stddef.h>
#include "farm_world.h"

/*
 * World layout (left/right along the main road on row 3, up/down through gaps in the top or
 * bottom row):
 *
 *   MINE - RANCH - FARM - LANE - TOWN - ALUN - BEACH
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
    { 0, 0, 4, 3, FARM_PIX_MINIMARKET, "Minimarket Polos" },
    { 11, 0, 3, 3, FARM_PIX_RUKO_RED, "Toko Besi Bayu" },
    { 1, 7, 3, 3, FARM_PIX_RUKO_ORANGE, "Apotek Laras" },
    { 11, 7, 3, 3, FARM_PIX_TOKO, "Bengkel Pak Joko" },
};

static const area_thing_t alun_things[] = {
    { 0, 0, 4, 3, FARM_PIX_MOSQUE, "Masjid Agung" },
    { 5, 0, 3, 3, FARM_PIX_SHOP_WARUNG, "Warung Bu Sri" },
    { 9, 0, 3, 3, FARM_PIX_SHOP_TANI, "Toko Tani Bu Wati" },
    { 1, 7, 3, 3, FARM_PIX_BERINGIN, NULL },
    { 11, 7, 3, 3, FARM_PIX_BERINGIN, NULL },
    { 6, 8, 2, 2, FARM_PIX_STALL, NULL },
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


/* ---- people and animals (P = person, A = animal) */

#define P(look, x, y, r, name, lines) { NPC_PERSON, FARM_LOOK_##look, x, y, r, name, lines }
#define A(kind, x, y, r) { NPC_ANIMAL, FARM_ANIMAL_##kind, x, y, r, NULL, NULL }

static const area_npc_t farm_npcs[] = {
    A(CAT, 6, 2, 3),
    A(CHICKEN, 5, 4, 3),
    A(CHICKEN, 8, 4, 3),
    A(DUCK, 13, 7, 2),
};

static const area_npc_t lane_npcs[] = {
    P(BALD, 7, 4, 4, "Pak RT Darto", "Welcome to Desa Polos, neighbour!|These houses are for sale. Save up and one is yours.|"
      "The town is just to the east. Mind the cars."),
};

static const area_npc_t town_npcs[] = {
    P(BOY, 2, 3, 4, "Dimas", "The alun-alun is east of here. Lots of food stalls!|I want to be a farmer like you one day."),
    P(GIRL, 12, 6, 3, "Laras", "My pharmacy opens soon. I'm still sorting the medicine.|Don't work too long in the sun, okay?|"
      "Jamu in the morning keeps you strong."),
    P(BLUE, 12, 3, 3, "Bayu", "Toko Besi is my family's shop. Hoes, axes, nails...|A better hoe digs two plots at once."),
    P(WORKER, 3, 11, 3, "Pak Joko", "Bengkel's busy today. Every motorbike in town is broken!|Need something built? Come back later."),
    A(CAT, 11, 11, 2),
};

static const area_npc_t alun_npcs[] = {
    P(SARI, 5, 11, 4, "Sari", "I come here every evening to watch the sunset.|The beach is further east. Have you been?"),
    P(NISA, 9, 11, 4, "Nisa", "I teach at the school next to the balai desa.|The children want to visit your farm!"),
    P(BOY, 7, 12, 5, "Rizky", "Tag! You're it!|My mum buys vegetables at the market stall."),
    P(DARK, 3, 6, 5, "Mas Eko", "Bakso, bakso! ...oh, my cart is still at home.|The beringin trees here are older than the village."),
    P(GRANNY, 6, 3, 0, "Bu Sri", "Warung Bu Sri! Nasi pecel, teh manis.|Hungry? Come in when we open."),
    P(WATI, 10, 3, 0, "Wati", "Toko Tani has seeds, fertiliser, everything for the field.|The stall in the square sells seeds too."),
};

static const area_npc_t beach_npcs[] = {
    P(BEARD, 6, 8, 0, "Pak Tarno", "The sea's calm today. Good fishing.|One day I'll teach you to fish."),
};

static const area_npc_t hall_npcs[] = {
    P(BALD, 2, 5, 2, "Pak Kades", "I'm the village head. Desa Polos is small, but it's home.|Help the villagers and they'll help you."),
    P(LADY, 12, 5, 0, "Bu Guru Ani", "Shh, class is on. ...Just kidding, it's a holiday."),
    P(BOY, 7, 9, 4, "Bimo", "Bu Guru says farmers feed the whole country!"),
};

static const area_npc_t river_npcs[] = {
    P(DARK, 6, 2, 0, "Udin", "Nothing's biting today.|The pond below has fat catfish, they say."),
    A(DUCK, 6, 9, 2),
    A(DUCK, 8, 9, 2),
};

static const area_npc_t ranch_npcs[] = {
    P(GRANNY, 4, 3, 1, "Bu Ratna", "My hens lay the best eggs in the village.|One day you could keep animals too."),
    A(CHICKEN, 2, 9, 2),
    A(CHICKEN, 4, 10, 2),
    A(CHICKEN, 5, 9, 2),
    A(COW, 10, 9, 2),
    A(COW, 12, 10, 2),
};

static const area_npc_t mine_npcs[] = {
    P(WIZARD, 9, 8, 0, "Mbah Wiryo", "This place is old, child. Older than the village.|Treat the hill with respect and it will share its stones."),
};

#undef P
#undef A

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
        .npcs = farm_npcs, .npc_count = N(farm_npcs),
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
        .npcs = lane_npcs, .npc_count = N(lane_npcs),
    },
    [AREA_TOWN] = {
        .name = "Pusat Kota",
        .rows = {
            "KKKKk[a|a]kKKKT",
            "KKKKk[a|a]kKKK.",
            "KKKKL[a|a]kKKKg",
            "kkkkkzzzzzkkkkk",
            "^^^q^aaaaa^q^^^",
            "___q_aaaaa_q___",
            "kkkkkzzzzzkkkkk",
            "lKKKk[a|a]LKKKl",
            ".KKKk[a|a]kKKK.",
            ".KKKk[a|a]kKKK.",
            "nkk.k[a|a]k.kku",
            "Tey.k[a|a]k.xeT",
            "TT..k[a|a]k..TT",
        },
        .exit = { AREA_LANE, AREA_ALUN, -1, AREA_HALL },
        .things = town_things, .thing_count = N(town_things),
        .npcs = town_npcs, .npc_count = N(town_npcs),
        .car_lane = { 280, 200 },
    },
    [AREA_ALUN] = {
        .name = "Alun-Alun",
        .rows = {
            "KKKK.KKK.KKK.TT",
            "KKKK.KKK.KKK..T",
            "KKKK.KKK.KKK...",
            "kkkkkkkkkkkkkkk",
            "^^^^^^^^^^^^^^^",
            "_______________",
            "kkkkkkkkkkkkkkk",
            "kKKK...l...KKKk",
            "kKKK..SS...KKKk",
            "kKKK..SS...KKKk",
            "k..n...W...n..k",
            "k.P.V..f..P.V.k",
            "eeeeekkkkkeeeee",
        },
        .exit = { AREA_TOWN, AREA_BEACH, -1, -1 },
        .things = alun_things, .thing_count = N(alun_things),
        .npcs = alun_npcs, .npc_count = N(alun_npcs),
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
        .exit = { AREA_ALUN, -1, -1, -1 },
        .things = beach_things, .thing_count = N(beach_things),
        .npcs = beach_npcs, .npc_count = N(beach_npcs),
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
        .npcs = hall_npcs, .npc_count = N(hall_npcs),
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
        .npcs = river_npcs, .npc_count = N(river_npcs),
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
        .npcs = ranch_npcs, .npc_count = N(ranch_npcs),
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
        .npcs = mine_npcs, .npc_count = N(mine_npcs),
    },
};

const area_t *world_area(int id)
{
    if (id < 0 || id >= AREA_COUNT) {
        id = AREA_FARM;
    }
    return &areas[id];
}
