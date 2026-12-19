#include <stddef.h>
#include "farm_world.h"
#include "farm_logic.h"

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
    { 2, 0, 3, 3, FARM_PIX_HOUSE, NULL, 0, 0 },
    { 9, 0, 2, 2, FARM_PIX_STALL, NULL, 0, 0 },
};

static const area_thing_t lane_things[] = {
    { 1, 0, 3, 3, FARM_PIX_HOUSE_SALE, "House for sale", 0, 0 },
    { 5, 0, 3, 3, FARM_PIX_HOUSE_SALE2, "House for sale", 0, 0 },
    { 9, 0, 3, 3, FARM_PIX_HOUSE_SALE, "House for sale", 0, 0 },
    { 1, 5, 3, 3, FARM_PIX_HOUSE_SALE2, "House for sale", 0, 0 },
    { 10, 5, 3, 3, FARM_PIX_HOUSE_SALE, "House for sale", 0, 0 },
};

static const area_thing_t town_things[] = {
    { 0, 0, 4, 3, FARM_PIX_MINIMARKET, "Minimarket Polos", AREA_IN_MINI, 4 },
    { 11, 0, 3, 3, FARM_PIX_RUKO_RED, "Toko Besi Bayu", AREA_IN_BESI, 0 },
    { 1, 7, 3, 3, FARM_PIX_RUKO_ORANGE, "Apotek Laras", AREA_IN_APOTEK, 0 },
    { 11, 7, 3, 3, FARM_PIX_TOKO, "Bengkel Pak Joko", 0, 0 },
};

static const area_thing_t alun_things[] = {
    { 0, 0, 4, 3, FARM_PIX_MOSQUE, "Masjid Agung", 0, 0 },
    { 5, 0, 3, 3, FARM_PIX_SHOP_WARUNG, "Warung Bu Sri", AREA_IN_WARUNG, 0 },
    { 9, 0, 3, 3, FARM_PIX_SHOP_TANI, "Toko Tani Bu Wati", AREA_IN_TANI, 0 },
    { 1, 7, 3, 3, FARM_PIX_BERINGIN, NULL, 0, 0 },
    { 11, 7, 3, 3, FARM_PIX_BERINGIN, NULL, 0, 0 },
    { 6, 8, 2, 2, FARM_PIX_STALL, NULL, 0, 0 },
};

static const area_thing_t beach_things[] = {
    { 4, 6, 2, 3, FARM_PIX_HUT, "Pondok Pak Tarno", 0, 0 },
};

static const area_thing_t hall_things[] = {
    { 0, 2, 5, 3, FARM_PIX_HALL, "Balai Desa", 0, 0 },
    { 10, 2, 4, 3, FARM_PIX_SCHOOL, "Sekolah", 0, 0 },
    { 14, 2, 1, 2, FARM_PIX_FLAG, NULL, 0, 0 },
};

static const area_thing_t ranch_things[] = {
    { 3, 0, 3, 3, FARM_PIX_HOUSE_RANCH, "Rumah Bu Ratna", 0, 0 },
    { 2, 6, 2, 3, FARM_PIX_COOP, "Kandang Ayam", 0, 0 },
    { 9, 6, 4, 3, FARM_PIX_BARN, "Kandang Sapi", 0, 0 },
};

static const area_thing_t mine_things[] = {
    { 1, 1, 2, 2, FARM_PIX_CAVE, "Gua Tambang", 0, 0 },
    { 8, 6, 3, 2, FARM_PIX_SHRINE, "Petilasan Mbah Wiryo", 0, 0 },
};

// Inside the shops: shelves and signs hang on the wall (I), furniture stands on X tiles
static const area_thing_t mini_things[] = {
    { 6, 2, 2, 2, FARM_PIX_SHELF_GOODS, NULL, 0, 0 }, { 9, 2, 1, 1, FARM_PIX_WINDOW_IN, NULL, 0, 0 },
    { 10, 2, 1, 1, FARM_PIX_WINDOW_IN, NULL, 0, 0 }, { 5, 5, 1, 1, FARM_PIX_REGISTER, NULL, 0, 0 },
    { 11, 4, 1, 2, FARM_PIX_FRIDGE, NULL, 0, 0 }, { 4, 7, 2, 2, FARM_PIX_SHELF_GOODS, NULL, 0, 0 },
    { 8, 7, 2, 2, FARM_PIX_SHELF_FOOD, NULL, 0, 0 },
};

static const area_thing_t besi_things[] = {
    { 3, 2, 1, 1, FARM_PIX_SIGN_TOOLS, NULL, 0, 0 }, { 6, 2, 2, 2, FARM_PIX_TOOL_RACK, NULL, 0, 0 },
    { 8, 2, 1, 1, FARM_PIX_WINDOW_IN, NULL, 0, 0 }, { 9, 2, 2, 2, FARM_PIX_TOOL_RACK, NULL, 0, 0 },
    { 11, 2, 1, 1, FARM_PIX_WINDOW_IN, NULL, 0, 0 }, { 5, 5, 1, 1, FARM_PIX_REGISTER, NULL, 0, 0 },
    { 6, 7, 1, 1, FARM_PIX_ANVIL, NULL, 0, 0 },
};

static const area_thing_t apotek_things[] = {
    { 3, 2, 1, 1, FARM_PIX_SIGN_CROSS, NULL, 0, 0 }, { 6, 2, 2, 2, FARM_PIX_SHELF_JAMU, NULL, 0, 0 },
    { 8, 2, 1, 1, FARM_PIX_WINDOW_IN, NULL, 0, 0 }, { 9, 2, 2, 2, FARM_PIX_SHELF_JAMU, NULL, 0, 0 },
    { 11, 2, 1, 1, FARM_PIX_WINDOW_IN, NULL, 0, 0 }, { 5, 5, 1, 1, FARM_PIX_REGISTER, NULL, 0, 0 },
    { 11, 8, 1, 1, FARM_PIX_CABINET, NULL, 0, 0 }, { 11, 9, 1, 1, FARM_PIX_CABINET, NULL, 0, 0 },
};

static const area_thing_t warung_things[] = {
    { 3, 2, 1, 1, FARM_PIX_SIGN_BOWL, NULL, 0, 0 }, { 7, 2, 1, 1, FARM_PIX_WINDOW_IN, NULL, 0, 0 },
    { 8, 2, 2, 2, FARM_PIX_SHELF_FOOD, NULL, 0, 0 }, { 10, 2, 1, 1, FARM_PIX_WINDOW_IN, NULL, 0, 0 },
    { 3, 5, 1, 1, FARM_PIX_POT, NULL, 0, 0 }, { 5, 5, 1, 1, FARM_PIX_POT, NULL, 0, 0 },
    { 6, 5, 1, 1, FARM_PIX_REGISTER, NULL, 0, 0 },
};

static const area_thing_t tani_things[] = {
    { 3, 2, 1, 1, FARM_PIX_SIGN_SPROUT, NULL, 0, 0 }, { 6, 2, 2, 2, FARM_PIX_SHELF_SEEDS, NULL, 0, 0 },
    { 8, 2, 1, 1, FARM_PIX_WINDOW_IN, NULL, 0, 0 }, { 9, 2, 2, 2, FARM_PIX_SHELF_SEEDS, NULL, 0, 0 },
    { 11, 2, 1, 1, FARM_PIX_WINDOW_IN, NULL, 0, 0 }, { 5, 5, 1, 1, FARM_PIX_REGISTER, NULL, 0, 0 },
};


/* ---- people and animals (P = person, A = animal) */

#define P(look, x, y, r, name, lines) { NPC_PERSON, FARM_LOOK_##look, x, y, r, 0, 0, 0, name, lines }
#define PG(look, x, y, r, game, name, lines) { NPC_PERSON, FARM_LOOK_##look, x, y, r, 0, game, 0, name, lines }
#define V(look, x, y, r, pic, name, lines) { NPC_PERSON, FARM_LOOK_##look, x, y, r, 0, 0, FARM_PIX_PORTRAIT_##pic, name, lines }
#define VG(look, x, y, r, pic, game, name, lines) \
    { NPC_PERSON, FARM_LOOK_##look, x, y, r, 0, game, FARM_PIX_PORTRAIT_##pic, name, lines }
#define SK(look, x, y, shop, pic, name, lines) \
    { NPC_PERSON, FARM_LOOK_##look, x, y, 0, FARM_SHOP_##shop, 0, FARM_PIX_PORTRAIT_##pic, name, lines }
#define A(kind, x, y, r) { NPC_ANIMAL, FARM_ANIMAL_##kind, x, y, r, 0, 0, 0, NULL, NULL }

static const area_npc_t farm_npcs[] = {
    A(CAT, 6, 2, 3),
    A(CHICKEN, 5, 4, 3),
    A(CHICKEN, 8, 4, 3),
    A(DUCK, 13, 7, 2),
};

static const area_npc_t lane_npcs[] = {
    PG(BALD, 7, 4, 4, 5, "Pak RT Darto", "Welcome to Desa Polos, neighbour!|These houses are for sale. Save up and one is yours.|"
       "I play catur every evening. Nobody in this lane can beat me!"),
};

static const area_npc_t town_npcs[] = {
    P(BOY, 2, 3, 4, "Dimas", "The alun-alun is east of here. Lots of food stalls!|I want to be a farmer like you one day."),
    P(GIRL, 12, 6, 3, "Putri", "I'm home from college for the holidays.|The apotek has jamu if you're worn out from the field."),
    P(BLUE, 12, 3, 3, "Agus", "My cousin Bayu runs the Toko Besi. Tell him I sent you!|Cars here never slow down. Look both ways."),
    P(WORKER, 3, 11, 3, "Pak Joko", "Bengkel's busy today. Every motorbike in town is broken!|Need something built? Come back later."),
    A(CAT, 11, 11, 2),
};

static const area_npc_t alun_npcs[] = {
    VG(SARI, 5, 11, 4, SARI, 2, "Sari", "I love this square. The beringin trees give the best shade.|The beach is further east. Have you been?|"
      "You smell like fresh soil. ...That's a compliment!"),
    VG(NISA, 9, 11, 4, NISA, 4, "Nisa", "I teach at the school next to the balai desa.|The children want to visit your farm!|"
      "Have you eaten? Bu Sri's soto is the best in town."),
    PG(BOY, 7, 12, 5, 1, "Rizky", "Tag! You're it!|I'm the tic-tac-toe king of the alun-alun!"),
    PG(DARK, 3, 6, 5, 6, "Mas Eko", "Bakso, bakso! ...oh, my cart is still at home.|Slow day. Fancy a game of catur?"),
};

static const area_npc_t beach_npcs[] = {
    P(BEARD, 6, 8, 0, "Pak Tarno", "The sea's calm today. Good fishing.|One day I'll teach you to fish."),
};

static const area_npc_t hall_npcs[] = {
    P(BALD, 2, 5, 2, "Pak Kades", "I'm the village head. Desa Polos is small, but it's home.|Help the villagers and they'll help you."),
    P(LADY, 12, 5, 0, "Bu Guru Ani", "Shh, class is on. ...Just kidding, it's a holiday."),
    PG(BOY, 7, 9, 4, 3, "Bimo", "Bu Guru says farmers feed the whole country!|I brought my ular tangga board to school!"),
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
    PG(WIZARD, 9, 8, 0, 7, "Mbah Wiryo", "This place is old, child. Older than the village.|Treat the hill with respect and it will share its stones."),
};

static const area_npc_t in_mini_npcs[] = {
    SK(RINA, 4, 4, MINI, RINA, "Rina", "Welcome in! Bread and coffee for the road?|Open early, close late. That's the minimarket way.|"
       "Kopi susu keeps you going when the sun is hot."),
};

static const area_npc_t in_besi_npcs[] = {
    SK(BAYU, 4, 4, BESI, BAYU, "Bayu", "Toko Besi Bayu. A bigger hoe saves your back!|Dad forged these tools himself.|"
       "The big can waters nine plots in one go."),
};

static const area_npc_t in_apotek_npcs[] = {
    SK(LARAS, 4, 4, APOTEK, LARAS, "Laras", "Welcome to Apotek Laras. Long day in the field?|Jamu kunyit for a long day in the field.|"
       "Beras kencur when you're really worn out. Take care of yourself, okay?"),
};

static const area_npc_t in_warung_npcs[] = {
    SK(GRANNY, 4, 4, WARUNG, SRI, "Bu Sri", "Hungry, nak? Sit, sit!|Soto ayam is fresh today.|Eat well, work well."),
    P(BEARD, 8, 8, 0, "Pak Budi", "Bu Sri's nasi pecel. Best breakfast in Desa Polos."),
};

static const area_npc_t in_tani_npcs[] = {
    SK(WATI, 4, 4, TANI, WATI, "Wati", "Welcome to Toko Tani! Seeds for every season.|Watermelon takes long, but it sells for a lot.|"
       "Water every day and the soil will thank you."),
};

#undef P
#undef PG
#undef V
#undef VG
#undef SK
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

    [AREA_IN_MINI] = {
        .name = "Minimarket Polos",
        .rows = {
            "000000000000000",
            "000000000000000",
            "000IIIIIIIII000",
            "000IIIIIIIII000",
            "000QQQ,,,,,X000",
            "000CCC,,,,,X000",
            "000,,,,,,,,,000",
            "000,XX,,XX,,000",
            "000,XX,,XX,,000",
            "000,,,,,,,,Z000",
            "0000000D0000000",
            "000000000000000",
            "000000000000000",
        },
        .exit = { -1, -1, -1, -1 },
        .things = mini_things, .thing_count = N(mini_things),
        .npcs = in_mini_npcs, .npc_count = N(in_mini_npcs),
        .floor = FARM_PIX_FLOOR_TILE, .wall = FARM_PIX_WALL_CREAM_UP,
    },
    [AREA_IN_BESI] = {
        .name = "Toko Besi Bayu",
        .rows = {
            "000000000000000",
            "000000000000000",
            "000IIIIIIIII000",
            "000IIIIIIIII000",
            "000QQQ,,,,,o000",
            "000CCC,,,,,o000",
            "000,,,,,,,,,000",
            "000,,,X,,,,Y000",
            "000Y,,,,,,,,000",
            "000Y,,,,,,,,000",
            "0000000D0000000",
            "000000000000000",
            "000000000000000",
        },
        .exit = { -1, -1, -1, -1 },
        .things = besi_things, .thing_count = N(besi_things),
        .npcs = in_besi_npcs, .npc_count = N(in_besi_npcs),
        .floor = FARM_PIX_FLOOR_STONE, .wall = FARM_PIX_WALL_GREY_UP,
    },
    [AREA_IN_APOTEK] = {
        .name = "Apotek Laras",
        .rows = {
            "000000000000000",
            "000000000000000",
            "000IIIIIIIII000",
            "000IIIIIIIII000",
            "000QQQ,,,,,Z000",
            "000CCC,,,,,,000",
            "000,,,,,,,,,000",
            "000,,,,,,,,,000",
            "000Z,,,,,,,X000",
            "000,,,,,,,,X000",
            "0000000D0000000",
            "000000000000000",
            "000000000000000",
        },
        .exit = { -1, -1, -1, -1 },
        .things = apotek_things, .thing_count = N(apotek_things),
        .npcs = in_apotek_npcs, .npc_count = N(in_apotek_npcs),
        .floor = FARM_PIX_FLOOR_TILE, .wall = FARM_PIX_WALL_BLUE_UP,
    },
    [AREA_IN_WARUNG] = {
        .name = "Warung Bu Sri",
        .rows = {
            "000000000000000",
            "000000000000000",
            "000IIIIIIIII000",
            "000IIIIIIIII000",
            "000QQQQ,,,,,000",
            "000CCCC,,,,,000",
            "000,,,,,,,,,000",
            "000,jtj,,jtj000",
            "000,,,,,,,,,000",
            "000Z,,,,,,,Z000",
            "0000000D0000000",
            "000000000000000",
            "000000000000000",
        },
        .exit = { -1, -1, -1, -1 },
        .things = warung_things, .thing_count = N(warung_things),
        .npcs = in_warung_npcs, .npc_count = N(in_warung_npcs),
        .floor = FARM_PIX_FLOOR_WOOD, .wall = FARM_PIX_WALL_PEACH_UP,
    },
    [AREA_IN_TANI] = {
        .name = "Toko Tani Bu Wati",
        .rows = {
            "000000000000000",
            "000000000000000",
            "000IIIIIIIII000",
            "000IIIIIIIII000",
            "000QQQ,,,,,Y000",
            "000CCC,,,,,Y000",
            "000,,,,,,,,,000",
            "000,,,,,,,,o000",
            "000Z,,,,,,,,000",
            "000,,,,,,,,Z000",
            "0000000D0000000",
            "000000000000000",
            "000000000000000",
        },
        .exit = { -1, -1, -1, -1 },
        .things = tani_things, .thing_count = N(tani_things),
        .npcs = in_tani_npcs, .npc_count = N(in_tani_npcs),
        .floor = FARM_PIX_FLOOR_WOOD, .wall = FARM_PIX_WALL_MINT_UP,
    },
};

const area_t *world_area(int id)
{
    if (id < 0 || id >= AREA_COUNT) {
        id = AREA_FARM;
    }
    return &areas[id];
}
