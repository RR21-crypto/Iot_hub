/*
 * Tani Santuy mini games on screen. See farm_minigame.h.
 *
 * Screen (480 x 448, under the status bar): title and status on top, the board (384 x 384 canvas)
 * on the left, a side column with Leave, the villager, the die and the buttons on the right.
 * Boards are drawn straight into the canvas buffer; the chess bot thinks in its own low priority
 * task so the screen keeps moving.
 */
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_heap_caps.h"
#include "esp_random.h"
#include "esp_timer.h"
#include "farm_mg.h"
#include "farm_minigame.h"

#define SCR_W       480
#define SCR_H       448
#define BOARD       384         // canvas size
#define BX          8           // canvas position on the screen
#define BY          56
#define SIDE_X      400
#define SIDE_W      72
#define TICK_MS     40

#define COL_BG      0x2E2838
#define COL_GOLD    0xFFD54F

static const farm_mg_opp_t opps[FARM_MG_OPP_COUNT + 1] = {
    [1] = { MG_TTT, "Rizky", 30, 0, 0, 0, 10 },
    [2] = { MG_TTT, "Sari", 60, 0, 0, 0, 20 },
    [3] = { MG_ULAR, "Bimo", 0, 0, 0, 0, 15 },
    [4] = { MG_ULAR, "Nisa", 0, 0, 0, 0, 15 },
    [5] = { MG_CATUR, "Pak RT Darto", 0, 2, 90, 25000, 40 },
    [6] = { MG_CATUR, "Mas Eko", 0, 3, 40, 60000, 60 },
    [7] = { MG_CATUR, "Mbah Wiryo", 0, 4, 10, 150000, 100 },
};

const farm_mg_opp_t *farm_mg_opp(int opp)
{
    return opp >= 1 && opp <= FARM_MG_OPP_COUNT ? &opps[opp] : NULL;
}

const char *farm_mg_game_name(int kind)
{
    return kind == MG_TTT ? "Tic-tac-toe" : kind == MG_ULAR ? "Ular tangga" : "Catur";
}

static lv_obj_t *scr, *canvas, *lbl_title, *lbl_status, *btn_roll, *btn_again;
static lv_obj_t *die, *die_pip[7], *tok[2];
static uint16_t *cbuf;          // canvas pixels (PSRAM), kept until farm_mg_release()
static lv_timer_t *timer;
static int opp_id;
static const farm_mg_opp_t *O;
static farm_mg_cb_t cbs;
static const lv_image_dsc_t *img_me, *img_them;
static bool over;               // the game has ended (Again starts a new one)
static int round_no;            // games played this visit (who starts alternates)

static void (*later_fn)(void);  // one delayed step at a time
static int later_ms;

static void later(int ms, void (*fn)(void))
{
    later_fn = fn;
    later_ms = ms;
}

/* ======================================================================== drawing */

static inline uint16_t c565(uint32_t rgb)
{
    return (uint16_t)(((rgb >> 8) & 0xF800) | ((rgb >> 5) & 0x07E0) | ((rgb >> 3) & 0x1F));
}

static void fill(int x, int y, int w, int h, uint32_t rgb)
{
    if (x < 0) {
        w += x;
        x = 0;
    }
    if (y < 0) {
        h += y;
        y = 0;
    }
    if (x + w > BOARD) {
        w = BOARD - x;
    }
    if (y + h > BOARD) {
        h = BOARD - y;
    }
    if (w <= 0 || h <= 0) {
        return;
    }
    uint16_t c = c565(rgb);
    for (int j = 0; j < h; j++) {
        uint16_t *p = cbuf + (y + j) * BOARD + x;
        for (int i = 0; i < w; i++) {
            p[i] = c;
        }
    }
}

static void disc(int cx, int cy, int r, uint32_t rgb)
{
    for (int dy = -r; dy <= r; dy++) {
        int dx = (int)sqrtf((float)(r * r - dy * dy) + 0.5f);
        fill(cx - dx, cy + dy, 2 * dx + 1, 1, rgb);
    }
}

static void ring(int cx, int cy, int ro, int ri, uint32_t rgb)
{
    for (int dy = -ro; dy <= ro; dy++) {
        int xo = (int)sqrtf((float)(ro * ro - dy * dy) + 0.5f);
        int xi = abs(dy) < ri ? (int)sqrtf((float)(ri * ri - dy * dy) + 0.5f) : -1;
        if (xi < 0) {
            fill(cx - xo, cy + dy, 2 * xo + 1, 1, rgb);
        } else {
            fill(cx - xo, cy + dy, xo - xi, 1, rgb);
            fill(cx + xi + 1, cy + dy, xo - xi, 1, rgb);
        }
    }
}

static void thick_line(int x0, int y0, int x1, int y1, int r, uint32_t rgb)
{
    int steps = LV_MAX(abs(x1 - x0), abs(y1 - y0));
    for (int i = 0; i <= steps; i += 2) {
        int x = x0 + (steps ? (x1 - x0) * i / steps : 0), y = y0 + (steps ? (y1 - y0) * i / steps : 0);
        disc(x, y, r, rgb);
    }
    disc(x1, y1, r, rgb);
}

static void inval(int x, int y, int w, int h)
{
    if (!canvas) {
        return;
    }
    lv_area_t m;
    lv_obj_get_coords(canvas, &m);
    lv_area_t a = { m.x1 + x, m.y1 + y, m.x1 + x + w - 1, m.y1 + y + h - 1 };
    lv_obj_invalidate_area(canvas, &a);
}

// 3x5 digits, one byte per row (3 low bits, bit 2 = left)
static const uint8_t digits[10][5] = {
    { 7, 5, 5, 5, 7 }, { 2, 6, 2, 2, 7 }, { 7, 1, 7, 4, 7 }, { 7, 1, 7, 1, 7 }, { 5, 5, 7, 1, 1 },
    { 7, 4, 7, 1, 7 }, { 7, 4, 7, 5, 7 }, { 7, 1, 1, 2, 2 }, { 7, 5, 7, 5, 7 }, { 7, 5, 7, 1, 7 },
};

static void draw_number(int x, int y, int n, int scale, uint32_t rgb)
{
    char s[4];
    snprintf(s, sizeof(s), "%d", n);
    for (int k = 0; s[k]; k++) {
        const uint8_t *d = digits[s[k] - '0'];
        for (int r = 0; r < 5; r++) {
            for (int c = 0; c < 3; c++) {
                if (d[r] & (4 >> c)) {
                    fill(x + (k * 4 + c) * scale, y + r * scale, scale, scale, rgb);
                }
            }
        }
    }
}

/* ======================================================================== common screen parts */

static void status(const char *fmt, ...)
{
    char t[96];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(t, sizeof(t), fmt, ap);
    va_end(ap);
    lv_label_set_text(lbl_status, t);
}

static void set_hidden(lv_obj_t *o, bool hide)
{
    if (o) {
        if (hide) {
            lv_obj_add_flag(o, LV_OBJ_FLAG_HIDDEN);
        } else {
            lv_obj_remove_flag(o, LV_OBJ_FLAG_HIDDEN);
        }
    }
}

static void finish(int result, const char *why)
{
    over = true;
    later_fn = NULL;
    int coins = cbs.finished ? cbs.finished(opp_id, result) : 0;
    if (result > 0) {
        if (coins > 0) {
            status("%sYou win! +%d coins", why, coins);
        } else {
            status("%sYou win! (the prize is once a day)", why);
        }
    } else if (result == 0) {
        status("%sA draw! Again?", why);
    } else {
        status("%s%s wins. Again?", why, O->name);
    }
    set_hidden(btn_again, false);
    set_hidden(btn_roll, true);
}

/* ======================================================================== tic-tac-toe */

#define T_OFF   12
#define T_CELL  120

static uint8_t ttt[9];
static int ttt_turn;

static const uint8_t ttt_lines[8][3] = {
    { 0, 1, 2 }, { 3, 4, 5 }, { 6, 7, 8 }, { 0, 3, 6 }, { 1, 4, 7 }, { 2, 5, 8 }, { 0, 4, 8 }, { 2, 4, 6 },
};

static void ttt_mark(int i)
{
    int cx = T_OFF + (i % 3) * T_CELL + T_CELL / 2, cy = T_OFF + (i / 3) * T_CELL + T_CELL / 2;
    if (ttt[i] == TTT_X) {
        thick_line(cx - 34, cy - 34, cx + 34, cy + 34, 8, 0x8E1B1B);
        thick_line(cx + 34, cy - 34, cx - 34, cy + 34, 8, 0x8E1B1B);
        thick_line(cx - 34, cy - 34, cx + 34, cy + 34, 6, 0xE53935);
        thick_line(cx + 34, cy - 34, cx - 34, cy + 34, 6, 0xE53935);
    } else if (ttt[i] == TTT_O) {
        ring(cx, cy, 42, 26, 0x0D47A1);
        ring(cx, cy, 40, 28, 0x1E88E5);
    }
}

// The empty board (once per game: a full redraw is slow, moves only redraw their square)
static void ttt_draw_board(void)
{
    fill(0, 0, BOARD, BOARD, COL_BG);
    fill(T_OFF - 6, T_OFF - 6, 3 * T_CELL + 12, 3 * T_CELL + 12, 0x6D4C41);
    fill(T_OFF, T_OFF, 3 * T_CELL, 3 * T_CELL, 0xE8C99A);
    for (int i = 1; i < 3; i++) {
        fill(T_OFF + i * T_CELL - 3, T_OFF, 6, 3 * T_CELL, 0x8D6E63);
        fill(T_OFF, T_OFF + i * T_CELL - 3, 3 * T_CELL, 6, 0x8D6E63);
    }
    inval(0, 0, BOARD, BOARD);
}

// A new mark on square i, and the gold line through three in a row
static void ttt_put(int i, int who)
{
    ttt[i] = (uint8_t)who;
    ttt_mark(i);
    inval(T_OFF + (i % 3) * T_CELL, T_OFF + (i / 3) * T_CELL, T_CELL, T_CELL);
    for (int l = 0; l < 8; l++) {
        uint8_t v = ttt[ttt_lines[l][0]];
        if (v && v == ttt[ttt_lines[l][1]] && v == ttt[ttt_lines[l][2]]) {
            int a = ttt_lines[l][0], b = ttt_lines[l][2];
            int ax = T_OFF + (a % 3) * T_CELL + T_CELL / 2, ay = T_OFF + (a / 3) * T_CELL + T_CELL / 2;
            int bx = T_OFF + (b % 3) * T_CELL + T_CELL / 2, by = T_OFF + (b / 3) * T_CELL + T_CELL / 2;
            int ex = (bx - ax) / 6, ey = (by - ay) / 6;
            thick_line(ax - ex, ay - ey, bx + ex, by + ey, 5, COL_GOLD);
            for (int k = 0; k < 3; k++) {       // only the three squares (a diagonal would be the whole board)
                int s = ttt_lines[l][k];
                inval(T_OFF + (s % 3) * T_CELL - 8, T_OFF + (s / 3) * T_CELL - 8, T_CELL + 16, T_CELL + 16);
            }
        }
    }
}

static bool ttt_check_end(void)
{
    int w = ttt_winner(ttt);
    if (!w) {
        return false;
    }
    finish(w == TTT_X ? 1 : w == TTT_O ? -1 : 0, "");
    return true;
}

static void ttt_your_turn(void)
{
    ttt_turn = TTT_X;
    status("Your turn: tap a square (you are X)");
}

static void ttt_bot(void)
{
    int m = ttt_bot_move(ttt, O->skill, esp_random());
    if (m >= 0) {
        ttt_put(m, TTT_O);
    }
    if (!ttt_check_end()) {
        ttt_your_turn();
    }
}

static void ttt_start(void)
{
    memset(ttt, 0, sizeof(ttt));
    ttt_draw_board();
    if (round_no % 2) {         // every other game the villager starts
        ttt_turn = TTT_O;
        status("%s starts this time...", O->name);
        later(600, ttt_bot);
    } else {
        ttt_your_turn();
    }
}

static void ttt_tap(int x, int y)
{
    if (over || ttt_turn != TTT_X || x < T_OFF || y < T_OFF) {
        return;
    }
    int c = (x - T_OFF) / T_CELL, r = (y - T_OFF) / T_CELL;
    if (c > 2 || r > 2 || ttt[r * 3 + c]) {
        return;
    }
    ttt_put(r * 3 + c, TTT_X);
    if (ttt_check_end()) {
        return;
    }
    ttt_turn = TTT_O;
    status("%s is thinking...", O->name);
    later(450, ttt_bot);
}

/* ======================================================================== ular tangga */

#define U_OFF   2
#define U_CELL  38

static uint8_t upos[2];         // squares 1..100 of the farmer and the villager
static int uturn, usteps, udir, uframes, uroll;

static void cell_center(int n, int *x, int *y)
{
    int r = (n - 1) / 10, c = (n - 1) % 10;
    if (r % 2) {
        c = 9 - c;              // boustrophedon: every other row runs right to left
    }
    *x = U_OFF + c * U_CELL + U_CELL / 2;
    *y = U_OFF + (9 - r) * U_CELL + U_CELL / 2;
}

static void ular_draw_board(void)
{
    fill(0, 0, BOARD, BOARD, COL_BG);
    for (int n = 1; n <= 100; n++) {
        int cx, cy;
        cell_center(n, &cx, &cy);
        int x = cx - U_CELL / 2, y = cy - U_CELL / 2;
        int r = (n - 1) / 10, c = (n - 1) % 10;
        uint32_t col = (r + c) % 2 ? 0xC5E1A5 : 0xFFF59D;
        if (n == 100) {
            col = COL_GOLD;
        }
        fill(x, y, U_CELL, U_CELL, col);
        fill(x, y, U_CELL, 1, 0x9E9D24);
        fill(x, y, 1, U_CELL, 0x9E9D24);
        draw_number(x + 3, y + 3, n, 2, 0x5D4037);
    }
    // ladders
    for (int i = 0; i < ULAR_LINKS; i++) {
        int a = ular_links[i][0], b = ular_links[i][1];
        if (b < a) {
            continue;
        }
        int ax, ay, bx, by;
        cell_center(a, &ax, &ay);
        cell_center(b, &bx, &by);
        float dx = (float)(bx - ax), dy = (float)(by - ay), len = sqrtf(dx * dx + dy * dy);
        float px = -dy / len * 8, py = dx / len * 8;
        for (float t = 14; t < len - 6; t += 14) {      // rungs
            float x = ax + dx * t / len, y = ay + dy * t / len;
            thick_line((int)(x - px), (int)(y - py), (int)(x + px), (int)(y + py), 1, 0xA1887F);
        }
        thick_line((int)(ax - px), (int)(ay - py), (int)(bx - px), (int)(by - py), 2, 0x6D4C41);
        thick_line((int)(ax + px), (int)(ay + py), (int)(bx + px), (int)(by + py), 2, 0x6D4C41);
    }
    // snakes: a wiggly body from the head (higher square) to the tail
    static const uint32_t body[4] = { 0x43A047, 0xE53935, 0x8E24AA, 0xFB8C00 };
    int k = 0;
    for (int i = 0; i < ULAR_LINKS; i++) {
        int a = ular_links[i][0], b = ular_links[i][1];
        if (b > a) {
            continue;
        }
        int ax, ay, bx, by;
        cell_center(a, &ax, &ay);
        cell_center(b, &bx, &by);
        float dx = (float)(bx - ax), dy = (float)(by - ay), len = sqrtf(dx * dx + dy * dy);
        float px = -dy / len, py = dx / len;
        uint32_t col = body[k++ % 4];
        int waves = LV_MAX(2, (int)(len / 60));
        for (int pass = 0; pass < 2; pass++) {
            for (float t = 0; t <= len; t += 2) {
                float f = t / len, w = sinf(f * waves * 3.14159f) * 7 * (1 - f * 0.5f);
                int x = (int)(ax + dx * f + px * w), y = (int)(ay + dy * f + py * w);
                int r = (int)(5 - f * 3);
                disc(x, y, pass ? r : r + 1, pass ? col : 0x1B1B1B);
            }
        }
        disc(ax, ay, 8, 0x1B1B1B);
        disc(ax, ay, 7, col);
        disc(ax - 3, ay - 2, 2, 0xFFFFFF);
        disc(ax + 3, ay - 2, 2, 0xFFFFFF);
        fill(ax - 3, ay - 2, 1, 1, 0);
        fill(ax + 3, ay - 2, 1, 1, 0);
        fill(ax, ay + 6, 1, 4, 0xD50000);
    }
    inval(0, 0, BOARD, BOARD);
}

static void tok_place(int i)
{
    if (!tok[i]) {
        return;
    }
    int cx, cy;
    cell_center(upos[i], &cx, &cy);
    if (upos[0] == upos[1]) {
        cx += i ? 8 : -8;
    }
    const lv_image_dsc_t *d = i ? img_them : img_me;
    lv_obj_set_pos(tok[i], BX + cx - (int)d->header.w / 2, BY + cy - (int)d->header.h / 2 - 4);
}

static void die_show(int face)
{
    static const uint8_t faces[7] = { 0, 0x08, 0x41, 0x49, 0x63, 0x6B, 0x77 };     // bit = pip
    for (int i = 0; i < 7; i++) {
        set_hidden(die_pip[i], !(faces[face] & (1 << i)));
    }
}

static void ular_turn_end(void);

static void ular_jump_now(void)
{
    upos[uturn] = (uint8_t)ular_jump(upos[uturn]);
    tok_place(0);
    tok_place(1);
    later(450, ular_turn_end);
}

static void ular_walk_end(void)
{
    int p = upos[uturn], j = ular_jump(p);
    if (j > p) {
        status("%s found a ladder! Up to %d", uturn ? O->name : "You", j);
        later(400, ular_jump_now);
    } else if (j < p) {
        status("Ssss! A snake%s! Down to %d", uturn ? " bites" : " got you", j);
        later(400, ular_jump_now);
    } else {
        ular_turn_end();
    }
}

static void ular_step(void)
{
    if (upos[uturn] >= ULAR_LAST) {
        udir = -1;              // too far: bounce back from 100
    }
    upos[uturn] = (uint8_t)(upos[uturn] + udir);
    tok_place(0);
    tok_place(1);
    if (--usteps > 0) {
        later(170, ular_step);
    } else {
        later(220, ular_walk_end);
    }
}

static void ular_roll_anim(void)
{
    if (--uframes > 0) {
        die_show(1 + esp_random() % 6);
        later(70, ular_roll_anim);
        return;
    }
    uroll = 1 + (int)(esp_random() % 6);
    die_show(uroll);
    status("%s rolled %d", uturn ? O->name : "You", uroll);
    usteps = uroll;
    udir = 1;
    later(300, ular_step);
}

static void ular_roll(void)
{
    uframes = 7;
    later(10, ular_roll_anim);
}

static void ular_your_turn(void)
{
    uturn = 0;
    status("Your turn: roll the die");
    lv_obj_remove_state(btn_roll, LV_STATE_DISABLED);
}

static void ular_turn_end(void)
{
    if (upos[uturn] == ULAR_LAST) {
        finish(uturn ? -1 : 1, uturn ? "100 first! " : "100! ");
        return;
    }
    if (uturn == 0) {
        uturn = 1;
        lv_obj_add_state(btn_roll, LV_STATE_DISABLED);
        status("%s's turn...", O->name);
        later(650, ular_roll);
    } else {
        ular_your_turn();
    }
}

static void ular_start(void)
{
    upos[0] = upos[1] = 1;
    tok_place(0);
    tok_place(1);
    die_show(1);
    set_hidden(btn_roll, false);
    if (round_no % 2) {
        uturn = 1;
        lv_obj_add_state(btn_roll, LV_STATE_DISABLED);
        status("%s goes first this time...", O->name);
        later(700, ular_roll);
    } else {
        ular_your_turn();
    }
}

static void ular_press_roll(void)
{
    if (over || uturn != 0 || later_fn || lv_obj_has_state(btn_roll, LV_STATE_DISABLED)) {
        return;
    }
    lv_obj_add_state(btn_roll, LV_STATE_DISABLED);
    ular_roll();
}

/* ======================================================================== catur */

#define C_SQ    48

static chess_t cg;
static int csel, clast_from, clast_to;
static chess_move_t cmoves[CH_MAX_MOVES];
static int cn;                  // the farmer's legal moves (white to move)
static uint16_t cdrawn[64];     // what each square shows now (skip redrawing the same)

static volatile uint32_t bot_gen;   // a new game (or leaving) makes a running search's answer stale
static volatile bool bot_done;
static chess_move_t bot_answer;
static bool bot_busy;
static int64_t bot_t0;
static chess_t bot_pos;
static int bot_depth, bot_noise;    // copied for the task: O may be cleared while it starts
static uint32_t bot_limit;
static uint32_t bot_ms, bot_nodes;

// 16x16 pieces: # outline, + body, . clear
static const char *const pieces[7][16] = {
    [CH_P] = { "................", "................", "................", "......####......", ".....#++++#.....",
               ".....#++++#.....", "......#++#......", ".....#++++#.....", "......#++#......", "......#++#......",
               ".....#++++#.....", "....#++++++#....", "...#++++++++#...", "...##########...", "................",
               "................" },
    [CH_N] = { "................", "................", "......#.#.......", ".....#+#+#......", "....#+++++#.....",
               "...#++#++++#....", "..#+++++++++#...", "..#++++#++++#...", "...###.#++++#...", "......#+++++#...",
               ".....#++++++#...", "....#+++++++#...", "...##########...", "..#++++++++++#..", "..############..",
               "................" },
    [CH_B] = { "................", ".......##.......", "......#++#......", ".......##.......", "......#++#......",
               ".....#++#+#.....", "....#++#+++#....", "....#+#++++#....", "....#++++++#....", ".....#++++#.....",
               "......####......", ".....#++++#.....", "....#++++++#....", "...##########...", "...#++++++++#...",
               "...##########..." },
    [CH_R] = { "................", "................", "...##.####.##...", "...#+##++##+#...", "...#++++++++#...",
               "...##########...", "....#++++++#....", "....#++++++#....", "....#++++++#....", "....#++++++#....",
               "....#++++++#....", "...##########...", "..#++++++++++#..", "..############..", "................",
               "................" },
    [CH_Q] = { "................", "..#....##....#..", ".#+#..#++#..#+#.", "..#....##....#..", "..#+#.#++#.#+#..",
               "..#++#++++#++#..", "..#++++++++++#..", "...#++++++++#...", "...#++++++++#...", "....#++++++#....",
               "....########....", "...#++++++++#...", "..#++++++++++#..", "..############..", "................",
               "................" },
    [CH_K] = { ".......##.......", "......#++#......", ".....#++++#.....", "......#++#......", "...####++####...",
               "..#++++#+#+++#..", "..#++++#+++++#..", "..#++++++++++#..", "...#++++++++#...", "....#++++++#....",
               "....########....", "...#++++++++#...", "..#++++++++++#..", "..############..", "................",
               "................" },
};

static void draw_piece(int x, int y, int8_t p)
{
    const char *const *rows = pieces[abs(p)];
    uint32_t body = p > 0 ? 0xFFF8E7 : 0x3E3546, line = p > 0 ? 0x2B1D14 : 0x0B080D;
    for (int r = 0; r < 16; r++) {
        for (int c = 0; c < 16; c++) {
            char ch = rows[r][c];
            if (ch != '.') {
                fill(x + c * 3, y + r * 3, 3, 3, ch == '#' ? line : body);
            }
        }
    }
}

static void chess_refresh(void)
{
    int check_sq = -1;
    if (chess_in_check(&cg, cg.side)) {
        int8_t k = cg.side == CH_WHITE ? CH_K : -CH_K;
        for (int i = 0; i < 64; i++) {
            if (cg.sq[i] == k) {
                check_sq = i;
            }
        }
    }
    for (int i = 0; i < 64; i++) {
        int bg = i == csel ? 2 : i == check_sq ? 3 : (i == clast_from || i == clast_to) ? 1 : 0;
        int dot = 0;
        if (csel >= 0) {
            for (int k = 0; k < cn; k++) {
                if (cmoves[k].from == csel && cmoves[k].to == i) {
                    dot = cg.sq[i] ? 2 : 1;
                }
            }
        }
        uint16_t key = (uint16_t)((cg.sq[i] + 8) | bg << 4 | dot << 7);
        if (cdrawn[i] == key) {
            continue;
        }
        cdrawn[i] = key;
        int x = (i % 8) * C_SQ, y = (i / 8) * C_SQ;
        bool light = ((i / 8) + (i % 8)) % 2 == 0;
        static const uint32_t cols[4][2] = {
            { 0xB58863, 0xF0D9B5 }, { 0xAAA23A, 0xCDD26A }, { 0x9BC53D, 0xC9E36B }, { 0xD9534F, 0xF08A80 },
        };
        fill(x, y, C_SQ, C_SQ, cols[bg][light]);
        if (dot == 2) {
            ring(x + C_SQ / 2, y + C_SQ / 2, 23, 19, 0x5E7D2B);
        }
        if (cg.sq[i]) {
            draw_piece(x, y, cg.sq[i]);
        }
        if (dot == 1) {
            disc(x + C_SQ / 2, y + C_SQ / 2, 7, 0x5E7D2B);
        }
        inval(x, y, C_SQ, C_SQ);
    }
}

static void bot_task(void *arg)
{
    uint32_t gen = (uint32_t)(uintptr_t)arg;
    chess_t c = bot_pos;
    int64_t t0 = esp_timer_get_time();
    chess_move_t m = chess_bot(&c, bot_depth, bot_noise, bot_limit, esp_random());
    if (gen == bot_gen) {
        bot_ms = (uint32_t)((esp_timer_get_time() - t0) / 1000);
        bot_nodes = chess_bot_nodes;
        bot_answer = m;
        bot_done = true;
    }
    vTaskDelete(NULL);
}

static bool chess_check_end(void)
{
    chess_status_t s = chess_status(&cg);
    if (s == CH_PLAYING) {
        return false;
    }
    if (s == CH_MATE) {
        finish(cg.side == CH_BLACK ? 1 : -1, "Checkmate! ");
    } else {
        finish(0, s == CH_STALEMATE ? "Stalemate. " : "");
    }
    return true;
}

static void chess_your_turn(void)
{
    cn = chess_moves(&cg, cmoves);
    csel = -1;
    chess_refresh();
    if (!chess_check_end()) {
        status(chess_in_check(&cg, CH_WHITE) ? "Check! Your move (white)" : "Your move (white): tap a piece");
    }
}

static void chess_bot_start(void)
{
    cn = 0;
    csel = -1;
    chess_refresh();
    if (chess_check_end()) {
        return;
    }
    status("%s is thinking...", O->name);
    bot_pos = cg;
    bot_depth = O->depth;
    bot_noise = O->noise;
    bot_limit = O->nodes;
    bot_done = false;
    bot_busy = true;
    bot_t0 = esp_timer_get_time();
    if (xTaskCreate(bot_task, "chess_bot", 16384, (void *)(uintptr_t)bot_gen, 1, NULL) != pdPASS) {
        bot_answer = chess_bot(&cg, 1, O->noise, 2000, esp_random());   // no memory for a task: think a little here
        bot_done = true;
    }
}

static void chess_bot_poll(void)
{
    if (!bot_busy) {
        return;
    }
    int64_t waited = (esp_timer_get_time() - bot_t0) / 1000;
    if (!bot_done) {
        static const char *const dots[4] = { "", ".", "..", "..." };
        status("%s is thinking%s", O->name, dots[(waited / 400) % 4]);
        return;
    }
    if (waited < 500) {         // an instant answer looks odd
        return;
    }
    bot_busy = false;
    clast_from = bot_answer.from;
    clast_to = bot_answer.to;
    chess_make(&cg, bot_answer);
    chess_your_turn();
}

static void chess_start(void)
{
    bot_gen++;
    bot_busy = false;
    bot_ms = bot_nodes = 0;
    chess_new(&cg);
    csel = clast_from = clast_to = -1;
    memset(cdrawn, 0xFF, sizeof(cdrawn));
    fill(0, 0, BOARD, BOARD, COL_BG);
    inval(0, 0, BOARD, BOARD);
    chess_your_turn();
}

static void chess_tap(int x, int y)
{
    if (over || bot_busy || cg.side != CH_WHITE) {
        return;
    }
    int s = (y / C_SQ) * 8 + x / C_SQ;
    if (s < 0 || s >= 64) {
        return;
    }
    if (csel >= 0) {
        for (int k = 0; k < cn; k++) {
            if (cmoves[k].from == csel && cmoves[k].to == s) {
                clast_from = csel;
                clast_to = s;
                chess_make(&cg, cmoves[k]);
                chess_bot_start();
                return;
            }
        }
    }
    csel = (cg.sq[s] > 0 && s != csel) ? s : -1;
    chess_refresh();
    if (csel >= 0) {
        int moves = 0;
        for (int k = 0; k < cn; k++) {
            moves += cmoves[k].from == csel;
        }
        status(moves ? "Tap a green dot to move there" : "That piece can't move now");
    } else {
        status(chess_in_check(&cg, CH_WHITE) ? "Check! Your move (white)" : "Your move (white): tap a piece");
    }
}

/* ======================================================================== screen */

static void start_game(void)
{
    over = false;
    later_fn = NULL;
    set_hidden(btn_again, true);
    switch (O->kind) {
    case MG_TTT:
        ttt_start();
        break;
    case MG_ULAR:
        ular_start();
        break;
    default:
        chess_start();
        break;
    }
}

static void tick_cb(lv_timer_t *t)
{
    if (later_fn) {
        later_ms -= TICK_MS;
        if (later_ms <= 0) {
            void (*f)(void) = later_fn;
            later_fn = NULL;
            f();
        }
    }
    if (O && O->kind == MG_CATUR) {
        chess_bot_poll();
    }
}

static void board_tap(int x, int y)
{
    if (!O) {
        return;
    }
    switch (O->kind) {
    case MG_TTT:
        ttt_tap(x, y);
        break;
    case MG_ULAR:
        ular_press_roll();      // a tap anywhere on the board rolls too
        break;
    default:
        chess_tap(x, y);
        break;
    }
}

static void canvas_clicked(lv_event_t *e)
{
    lv_point_t pt;
    lv_indev_get_point(lv_indev_active(), &pt);
    lv_area_t m;
    lv_obj_get_coords(canvas, &m);
    board_tap(pt.x - m.x1, pt.y - m.y1);
}

static void roll_clicked(lv_event_t *e)
{
    ular_press_roll();
}

static void again_clicked(lv_event_t *e)
{
    round_no++;
    start_game();
}

static void leave_clicked(lv_event_t *e)
{
    if (cbs.leave) {
        cbs.leave();
    }
}

static lv_obj_t *button(const char *text, int x, int y, int w, int h, uint32_t color, lv_event_cb_t cb)
{
    lv_obj_t *b = lv_button_create(scr);
    lv_obj_set_pos(b, x, y);
    lv_obj_set_size(b, w, h);
    lv_obj_set_style_bg_color(b, lv_color_hex(color), 0);
    lv_obj_set_style_bg_color(b, lv_color_hex(0x5A5266), LV_STATE_DISABLED);
    lv_obj_set_style_shadow_width(b, 0, 0);
    lv_obj_set_style_radius(b, 10, 0);
    lv_obj_set_style_pad_all(b, 2, 0);
    lv_obj_add_event_cb(b, cb, LV_EVENT_CLICKED, NULL);
    lv_obj_t *l = lv_label_create(b);
    lv_label_set_text(l, text);
    lv_obj_center(l);
    return b;
}

static lv_obj_t *picture(const lv_image_dsc_t *d, int size)
{
    lv_obj_t *img = lv_image_create(scr);
    lv_image_set_src(img, d);
    lv_image_set_antialias(img, false);
    lv_image_set_scale(img, (uint32_t)(size * 256 / LV_MAX(1, (int)d->header.w)));
    lv_obj_remove_flag(img, LV_OBJ_FLAG_CLICKABLE);
    return img;
}

lv_obj_t *farm_mg_open(lv_obj_t *parent, int opp, const lv_image_dsc_t *me, const lv_image_dsc_t *them,
                       const farm_mg_cb_t *cb)
{
    farm_mg_closing();
    O = farm_mg_opp(opp);
    if (!O) {
        return NULL;
    }
    if (!cbuf) {
        cbuf = heap_caps_malloc(BOARD * BOARD * sizeof(uint16_t), MALLOC_CAP_SPIRAM);
        if (!cbuf) {
            O = NULL;
            return NULL;
        }
    }
    opp_id = opp;
    cbs = *cb;
    img_me = me;
    img_them = them;
    round_no = 0;

    scr = lv_obj_create(parent);
    lv_obj_remove_style_all(scr);
    lv_obj_set_size(scr, SCR_W, SCR_H);
    lv_obj_set_style_bg_color(scr, lv_color_hex(COL_BG), 0);
    lv_obj_set_style_bg_opa(scr, LV_OPA_COVER, 0);
    lv_obj_add_flag(scr, LV_OBJ_FLAG_CLICKABLE);         // nothing behind gets the taps
    lv_obj_remove_flag(scr, LV_OBJ_FLAG_SCROLLABLE);

    lbl_title = lv_label_create(scr);
    lv_label_set_text_fmt(lbl_title, "%s vs %s", farm_mg_game_name(O->kind), O->name);
    lv_obj_set_style_text_font(lbl_title, &lv_font_montserrat_20, 0);
    lv_obj_set_style_text_color(lbl_title, lv_color_hex(COL_GOLD), 0);
    lv_obj_set_pos(lbl_title, 12, 6);
    lbl_status = lv_label_create(scr);
    lv_obj_set_width(lbl_status, BOARD);
    lv_label_set_long_mode(lbl_status, LV_LABEL_LONG_MODE_DOTS);
    lv_obj_set_style_text_font(lbl_status, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(lbl_status, lv_color_white(), 0);
    lv_obj_set_pos(lbl_status, 12, 33);
    lv_label_set_text(lbl_status, "");

    canvas = lv_canvas_create(scr);
    lv_canvas_set_buffer(canvas, cbuf, BOARD, BOARD, LV_COLOR_FORMAT_RGB565);
    lv_obj_set_pos(canvas, BX, BY);
    lv_obj_add_flag(canvas, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(canvas, canvas_clicked, LV_EVENT_CLICKED, NULL);
    fill(0, 0, BOARD, BOARD, COL_BG);

    button("Leave", SIDE_X, 6, SIDE_W, 40, 0x8E3B46, leave_clicked);
    // the villager in the side column
    lv_obj_t *frame = lv_obj_create(scr);
    lv_obj_remove_style_all(frame);
    lv_obj_set_pos(frame, SIDE_X + 6, 60);
    lv_obj_set_size(frame, 60, 60);
    lv_obj_set_style_bg_color(frame, lv_color_hex(0x8ECF7A), 0);
    lv_obj_set_style_bg_opa(frame, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(frame, 10, 0);
    lv_obj_remove_flag(frame, LV_OBJ_FLAG_CLICKABLE);
    if (them) {
        lv_obj_t *p = picture(them, 48);
        lv_obj_set_pos(p, SIDE_X + 36 - (int)them->header.w / 2, 90 - (int)them->header.h / 2);
    }
    lv_obj_t *name = lv_label_create(scr);
    lv_obj_set_width(name, SIDE_W);
    lv_obj_set_style_text_align(name, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_style_text_font(name, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(name, lv_color_white(), 0);
    lv_label_set_text(name, O->name);
    lv_obj_set_pos(name, SIDE_X, 124);

    die = NULL;
    btn_roll = NULL;
    tok[0] = tok[1] = NULL;
    memset(die_pip, 0, sizeof(die_pip));
    if (O->kind == MG_ULAR) {
        ular_draw_board();
        die = lv_obj_create(scr);
        lv_obj_remove_style_all(die);
        lv_obj_set_pos(die, SIDE_X + 6, 190);
        lv_obj_set_size(die, 60, 60);
        lv_obj_set_style_bg_color(die, lv_color_white(), 0);
        lv_obj_set_style_bg_opa(die, LV_OPA_COVER, 0);
        lv_obj_set_style_radius(die, 10, 0);
        lv_obj_set_style_border_color(die, lv_color_hex(0x9E9E9E), 0);
        lv_obj_set_style_border_width(die, 2, 0);
        lv_obj_remove_flag(die, LV_OBJ_FLAG_CLICKABLE);
        static const uint8_t px[7] = { 9, 39, 9, 24, 39, 9, 39 }, py[7] = { 9, 9, 24, 24, 24, 39, 39 };
        for (int i = 0; i < 7; i++) {
            die_pip[i] = lv_obj_create(die);
            lv_obj_remove_style_all(die_pip[i]);
            lv_obj_set_pos(die_pip[i], px[i] - 2, py[i] - 2);
            lv_obj_set_size(die_pip[i], 12, 12);
            lv_obj_set_style_bg_color(die_pip[i], lv_color_hex(0x212121), 0);
            lv_obj_set_style_bg_opa(die_pip[i], LV_OPA_COVER, 0);
            lv_obj_set_style_radius(die_pip[i], LV_RADIUS_CIRCLE, 0);
        }
        btn_roll = button("Roll", SIDE_X, 262, SIDE_W, 56, 0x2E7D32, roll_clicked);
        lv_obj_set_style_text_font(btn_roll, &lv_font_montserrat_20, 0);
        tok[1] = picture(them, 32);
        tok[0] = picture(me, 32);
    }
    btn_again = button("Again", SIDE_X, 394, SIDE_W, 46, 0x2E7D32, again_clicked);

    later_fn = NULL;
    timer = lv_timer_create(tick_cb, TICK_MS, NULL);
    start_game();
    return scr;
}

void farm_mg_closing(void)
{
    if (timer) {
        lv_timer_delete(timer);
        timer = NULL;
    }
    bot_gen++;                  // a search still running is ignored
    bot_busy = false;
    later_fn = NULL;
    scr = canvas = lbl_title = lbl_status = btn_roll = btn_again = die = NULL;
    tok[0] = tok[1] = NULL;
    memset(die_pip, 0, sizeof(die_pip));
    O = NULL;
}

bool farm_mg_active(void)
{
    return scr != NULL;
}

void farm_mg_release(void)
{
    if (cbuf) {
        lv_async_call(free, cbuf);  // the canvas may still be drawn until it is deleted
        cbuf = NULL;
    }
}

/* ======================================================================== console and tests */

bool farm_mg_tap(int x, int y)
{
    if (!scr) {
        return false;
    }
    board_tap(x, y);
    return true;
}

bool farm_mg_press(const char *name)
{
    if (!scr) {
        return false;
    }
    if (strcmp(name, "roll") == 0) {
        ular_press_roll();
    } else if (strcmp(name, "again") == 0) {
        if (over) {
            again_clicked(NULL);
        }
    } else if (strcmp(name, "leave") == 0) {
        leave_clicked(NULL);
    } else {
        return false;
    }
    return true;
}

void farm_mg_print(void)
{
    if (!scr) {
        printf("no mini game open\n");
        return;
    }
    printf("%s vs %s, round %d, %s: %s\n", farm_mg_game_name(O->kind), O->name, round_no, over ? "over" : "playing",
           lv_label_get_text(lbl_status));
    if (O->kind == MG_TTT) {
        for (int r = 0; r < 3; r++) {
            printf("  %c %c %c\n", ".XO"[ttt[r * 3]], ".XO"[ttt[r * 3 + 1]], ".XO"[ttt[r * 3 + 2]]);
        }
    } else if (O->kind == MG_ULAR) {
        printf("  you %d, %s %d, turn %s\n", upos[0], O->name, upos[1], uturn ? "them" : "you");
    } else {
        for (int r = 0; r < 8; r++) {
            char line[17];
            for (int c = 0; c < 8; c++) {
                int8_t p = cg.sq[r * 8 + c];
                line[c * 2] = p ? (p > 0 ? "?PNBRQK"[p] : "?pnbrqk"[-p]) : ((r + c) % 2 ? ':' : '.');
                line[c * 2 + 1] = ' ';
            }
            line[16] = 0;
            printf("  %d %s\n", 8 - r, line);
        }
        printf("    a b c d e f g h   ply %u, %s to move, last bot think %lu ms / %lu nodes\n", cg.ply,
               cg.side == CH_WHITE ? "white" : "black", (unsigned long)bot_ms, (unsigned long)bot_nodes);
    }
}

static TaskHandle_t test_waiter;
static int test_fails;

#define TCHECK(cond) do { if (!(cond)) { printf("FAIL mg line %d: %s\n", __LINE__, #cond); test_fails++; } } while (0)

static void perft_check(const char *fen, int depth, uint32_t expect)
{
    chess_t c;
    TCHECK(chess_fen(&c, fen));
    int64_t t0 = esp_timer_get_time();
    uint32_t n = chess_perft(&c, depth);
    printf("  perft %d = %lu (want %lu) %lld ms\n", depth, (unsigned long)n, (unsigned long)expect,
           (esp_timer_get_time() - t0) / 1000);
    TCHECK(n == expect);
}

static void bot_time(const char *what, const char *fen, int depth, uint32_t limit)
{
    chess_t c;
    chess_fen(&c, fen);
    int64_t t0 = esp_timer_get_time();
    chess_move_t m = chess_bot(&c, depth, 0, limit, 1);
    printf("  bot %s depth %d: %c%d-%c%d, %lu nodes, %lld ms\n", what, depth, 'a' + m.from % 8, 8 - m.from / 8,
           'a' + m.to % 8, 8 - m.to / 8, (unsigned long)chess_bot_nodes, (esp_timer_get_time() - t0) / 1000);
}

static void test_task(void *arg)
{
    // tic-tac-toe
    uint8_t b[9] = { 1, 1, 0, 0, 2, 0, 0, 0, 0 };
    TCHECK(ttt_winner(b) == 0 && ttt_bot_move(b, 100, 7) == 2);                 // blocks
    uint8_t w[9] = { 1, 1, 0, 2, 2, 0, 1, 0, 0 };
    TCHECK(ttt_bot_move(w, 100, 7) == 5);                                        // wins instead
    uint8_t d[9] = { 1, 2, 1, 1, 2, 2, 2, 1, 1 };
    TCHECK(ttt_winner(d) == 3 && ttt_bot_move(d, 100, 1) == -1);
    // ular tangga
    TCHECK(ular_walk(98, 4) == 98 && ular_walk(95, 5) == 100 && ular_walk(1, 6) == 7);
    TCHECK(ular_jump(28) == 84 && ular_jump(99) == 78 && ular_jump(50) == 50);
    // chess rules
    const char *start = "rnbqkbnr/pppppppp/8/8/8/8/PPPPPPPP/RNBQKBNR w KQkq -";
    const char *kiwi = "r3k2r/p1ppqpb1/bn2pnp1/3PN3/1p2P3/2N2Q1p/PPPBBPPP/R3K2R w KQkq -";
    perft_check(start, 1, 20);
    perft_check(start, 2, 400);
    perft_check(start, 3, 8902);
    perft_check(kiwi, 1, 48);
    perft_check(kiwi, 2, 2039);
    perft_check("8/2p5/3p4/KP5r/1R3p1k/8/4P1P1/8 w - -", 3, 2812);
    chess_t c;
    chess_fen(&c, "rnb1kbnr/pppp1ppp/8/4p3/6Pq/5P2/PPPPP2P/RNBQKBNR w KQkq -");
    TCHECK(chess_status(&c) == CH_MATE);
    chess_fen(&c, "7k/5Q2/6K1/8/8/8/8/8 b - -");
    TCHECK(chess_status(&c) == CH_STALEMATE);
    chess_fen(&c, "8/8/4k3/8/8/3K4/8/8 w - -");
    TCHECK(chess_status(&c) == CH_DRAW);
    // the bot
    chess_fen(&c, "6k1/5ppp/8/8/8/8/5PPP/R5K1 w - -");
    chess_move_t m = chess_bot(&c, 2, 0, 100000, 3);
    TCHECK(m.from == 56 && m.to == 0);                                          // Ra8 mate
    chess_fen(&c, "4k3/8/8/3q4/4P3/8/8/4K3 w - -");
    m = chess_bot(&c, 2, 0, 100000, 3);
    TCHECK(m.from == 36 && m.to == 27);                                         // takes the queen
    bot_time("start", start, 2, 1000000);
    bot_time("start", start, 3, 1000000);
    bot_time("kiwipete", kiwi, 2, 1000000);
    bot_time("kiwipete", kiwi, 3, 120000);
    bot_time("start", start, 4, 150000);
    bot_time("kiwipete", kiwi, 4, 150000);
    // a whole game, weak bot against a slightly stronger one: it has to end (mate or draw)
    chess_new(&c);
    chess_status_t s;
    int plies = 0;
    int64_t t0 = esp_timer_get_time();
    while ((s = chess_status(&c)) == CH_PLAYING) {
        chess_make(&c, chess_bot(&c, c.side == CH_WHITE ? 1 : 2, 60, 20000, (uint32_t)plies * 7 + 1));
        plies++;
    }
    printf("  self-play: %d plies, status %d (1 mate, 2 stalemate, 3 draw), %lld ms\n", plies, s,
           (esp_timer_get_time() - t0) / 1000);
    TCHECK(plies <= 400);
    xTaskNotifyGive(test_waiter);
    vTaskDelete(NULL);
}

int farm_mg_selftest(void)
{
    test_fails = 0;
    test_waiter = xTaskGetCurrentTaskHandle();
    if (xTaskCreate(test_task, "mg_test", 16384, NULL, 2, NULL) != pdPASS) {
        printf("FAIL mg: no memory for the test task\n");
        return 1;
    }
    if (!ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(180000))) {
        printf("FAIL mg: tests took too long\n");
        return test_fails + 1;
    }
    return test_fails;
}
