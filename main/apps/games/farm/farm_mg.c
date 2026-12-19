/*
 * Tani Santuy mini games: rules and bots. See farm_mg.h.
 */
#include <stdlib.h>
#include <string.h>
#include "farm_mg.h"

static uint32_t lcg(uint32_t *s)
{
    *s = *s * 1664525u + 1013904223u;
    return *s >> 8;
}

/* ======================================================================== tic-tac-toe */

static const uint8_t lines[8][3] = {
    { 0, 1, 2 }, { 3, 4, 5 }, { 6, 7, 8 }, { 0, 3, 6 }, { 1, 4, 7 }, { 2, 5, 8 }, { 0, 4, 8 }, { 2, 4, 6 },
};

int ttt_winner(const uint8_t b[9])
{
    for (int i = 0; i < 8; i++) {
        uint8_t v = b[lines[i][0]];
        if (v && v == b[lines[i][1]] && v == b[lines[i][2]]) {
            return v;
        }
    }
    for (int i = 0; i < 9; i++) {
        if (!b[i]) {
            return 0;
        }
    }
    return 3;
}

// Score for O (the bot) with `turn` to move: +10 win .. -10 loss, sooner is better
static int ttt_score(uint8_t b[9], int turn, int depth)
{
    int w = ttt_winner(b);
    if (w == TTT_O) {
        return 10 - depth;
    }
    if (w == TTT_X) {
        return depth - 10;
    }
    if (w == 3) {
        return 0;
    }
    int best = turn == TTT_O ? -100 : 100;
    for (int i = 0; i < 9; i++) {
        if (b[i]) {
            continue;
        }
        b[i] = (uint8_t)turn;
        int s = ttt_score(b, turn == TTT_O ? TTT_X : TTT_O, depth + 1);
        b[i] = TTT_EMPTY;
        best = turn == TTT_O ? (s > best ? s : best) : (s < best ? s : best);
    }
    return best;
}

int ttt_bot_move(const uint8_t board[9], int skill, uint32_t rnd)
{
    uint8_t b[9];
    memcpy(b, board, 9);
    int free_cells[9], nf = 0;
    for (int i = 0; i < 9; i++) {
        if (!b[i]) {
            free_cells[nf++] = i;
        }
    }
    if (nf == 0) {
        return -1;
    }
    uint32_t s = rnd | 1;
    if ((int)(lcg(&s) % 100) >= skill) {
        return free_cells[lcg(&s) % nf];        // a careless move
    }
    int best = -100, picks[9], np = 0;
    for (int k = 0; k < nf; k++) {
        int i = free_cells[k];
        b[i] = TTT_O;
        int sc = ttt_score(b, TTT_X, 1);
        b[i] = TTT_EMPTY;
        if (sc > best) {
            best = sc;
            np = 0;
        }
        if (sc == best) {
            picks[np++] = i;
        }
    }
    return picks[lcg(&s) % np];
}

/* ======================================================================== ular tangga */

const uint8_t ular_links[ULAR_LINKS][2] = {
    { 4, 14 }, { 9, 31 }, { 20, 38 }, { 28, 84 }, { 40, 59 }, { 51, 67 }, { 63, 81 }, { 71, 91 },     // ladders
    { 17, 7 }, { 54, 34 }, { 62, 19 }, { 64, 60 }, { 87, 24 }, { 93, 73 }, { 95, 75 }, { 99, 78 },    // snakes
};

int ular_walk(int pos, int roll)
{
    int p = pos + roll;
    return p > ULAR_LAST ? 2 * ULAR_LAST - p : p;
}

int ular_jump(int pos)
{
    for (int i = 0; i < ULAR_LINKS; i++) {
        if (ular_links[i][0] == pos) {
            return ular_links[i][1];
        }
    }
    return pos;
}

/* ======================================================================== catur */

static const int8_t KNIGHT[8][2] = { { -2, -1 }, { -2, 1 }, { -1, -2 }, { -1, 2 }, { 1, -2 }, { 1, 2 }, { 2, -1 }, { 2, 1 } };
static const int8_t KING[8][2] = { { -1, -1 }, { -1, 0 }, { -1, 1 }, { 0, -1 }, { 0, 1 }, { 1, -1 }, { 1, 0 }, { 1, 1 } };
static const int8_t DIAG[4][2] = { { -1, -1 }, { -1, 1 }, { 1, -1 }, { 1, 1 } };
static const int8_t ORTH[4][2] = { { -1, 0 }, { 1, 0 }, { 0, -1 }, { 0, 1 } };

static inline bool on_board(int r, int c)
{
    return r >= 0 && r < 8 && c >= 0 && c < 8;
}

static inline int side_of(int8_t p)
{
    return p > 0 ? CH_WHITE : CH_BLACK;
}

void chess_new(chess_t *c)
{
    chess_fen(c, "rnbqkbnr/pppppppp/8/8/8/8/PPPPPPPP/RNBQKBNR w KQkq -");
}

bool chess_fen(chess_t *c, const char *fen)
{
    memset(c, 0, sizeof(*c));
    c->ep = -1;
    int sq = 0;
    const char *f = fen;
    for (; *f && *f != ' '; f++) {
        if (*f == '/') {
            continue;
        }
        if (*f >= '1' && *f <= '8') {
            sq += *f - '0';
            continue;
        }
        const char *pcs = "pnbrqk";
        const char *k = strchr(pcs, *f | 32);
        if (!k || sq >= 64) {
            return false;
        }
        int t = (int)(k - pcs) + 1;
        c->sq[sq++] = (int8_t)((*f & 32) ? -t : t);
    }
    if (sq != 64 || *f != ' ') {
        return false;
    }
    f++;
    c->side = *f == 'b' ? CH_BLACK : CH_WHITE;
    f += 2;
    for (; *f && *f != ' '; f++) {
        c->castle |= *f == 'K' ? 1 : *f == 'Q' ? 2 : *f == 'k' ? 4 : *f == 'q' ? 8 : 0;
    }
    if (*f == ' ' && f[1] >= 'a' && f[1] <= 'h' && f[2] >= '1' && f[2] <= '8') {
        c->ep = (int8_t)((8 - (f[2] - '0')) * 8 + (f[1] - 'a'));
    }
    return true;
}

// Is square sq attacked by side `by`?
static bool attacked(const chess_t *c, int sq, int by)
{
    int r = sq / 8, col = sq % 8, s = by == CH_WHITE ? 1 : -1;
    int pr = by == CH_WHITE ? r + 1 : r - 1;        // a white pawn attacks upwards (to a lower row)
    for (int dc = -1; dc <= 1; dc += 2) {
        if (on_board(pr, col + dc) && c->sq[pr * 8 + col + dc] == s * CH_P) {
            return true;
        }
    }
    for (int i = 0; i < 8; i++) {
        int rr = r + KNIGHT[i][0], cc = col + KNIGHT[i][1];
        if (on_board(rr, cc) && c->sq[rr * 8 + cc] == s * CH_N) {
            return true;
        }
        rr = r + KING[i][0], cc = col + KING[i][1];
        if (on_board(rr, cc) && c->sq[rr * 8 + cc] == s * CH_K) {
            return true;
        }
    }
    for (int i = 0; i < 4; i++) {
        for (int k = 1; k < 8; k++) {
            int rr = r + DIAG[i][0] * k, cc = col + DIAG[i][1] * k;
            if (!on_board(rr, cc)) {
                break;
            }
            int8_t p = c->sq[rr * 8 + cc];
            if (p) {
                if (p == s * CH_B || p == s * CH_Q) {
                    return true;
                }
                break;
            }
        }
        for (int k = 1; k < 8; k++) {
            int rr = r + ORTH[i][0] * k, cc = col + ORTH[i][1] * k;
            if (!on_board(rr, cc)) {
                break;
            }
            int8_t p = c->sq[rr * 8 + cc];
            if (p) {
                if (p == s * CH_R || p == s * CH_Q) {
                    return true;
                }
                break;
            }
        }
    }
    return false;
}

static int king_square(const chess_t *c, int side)
{
    int8_t k = side == CH_WHITE ? CH_K : -CH_K;
    for (int i = 0; i < 64; i++) {
        if (c->sq[i] == k) {
            return i;
        }
    }
    return -1;
}

bool chess_in_check(const chess_t *c, int side)
{
    int k = king_square(c, side);
    return k >= 0 && attacked(c, k, side ^ 1);
}

static int add(chess_move_t *out, int n, int from, int to, int promo)
{
    if (n < CH_MAX_MOVES) {
        out[n] = (chess_move_t){ (uint8_t)from, (uint8_t)to, (uint8_t)promo };
        n++;
    }
    return n;
}

// Moves that follow the piece rules but may leave the own king in check
static int pseudo_moves(const chess_t *c, chess_move_t *out, bool captures_only)
{
    int n = 0, side = c->side, enemy = side ^ 1;
    for (int sq = 0; sq < 64; sq++) {
        int8_t p = c->sq[sq];
        if (!p || side_of(p) != side) {
            continue;
        }
        int t = abs(p), r = sq / 8, col = sq % 8;
        if (t == CH_P) {
            int dir = side == CH_WHITE ? -1 : 1, start = side == CH_WHITE ? 6 : 1, last = side == CH_WHITE ? 0 : 7;
            int r1 = r + dir;
            if (on_board(r1, col) && !c->sq[r1 * 8 + col]) {
                if (!captures_only || r1 == last) {
                    n = add(out, n, sq, r1 * 8 + col, r1 == last ? CH_Q : 0);
                }
                if (!captures_only && r == start && !c->sq[(r + 2 * dir) * 8 + col]) {
                    n = add(out, n, sq, (r + 2 * dir) * 8 + col, 0);
                }
            }
            for (int dc = -1; dc <= 1; dc += 2) {
                if (!on_board(r1, col + dc)) {
                    continue;
                }
                int to = r1 * 8 + col + dc;
                int8_t q = c->sq[to];
                if ((q && side_of(q) == enemy) || to == c->ep) {
                    n = add(out, n, sq, to, r1 == last ? CH_Q : 0);
                }
            }
        } else if (t == CH_N || t == CH_K) {
            const int8_t (*d)[2] = t == CH_N ? KNIGHT : KING;
            for (int i = 0; i < 8; i++) {
                int rr = r + d[i][0], cc = col + d[i][1];
                if (!on_board(rr, cc)) {
                    continue;
                }
                int8_t q = c->sq[rr * 8 + cc];
                if (q ? side_of(q) == enemy : !captures_only) {
                    n = add(out, n, sq, rr * 8 + cc, 0);
                }
            }
            if (t == CH_K && !captures_only) {          // castling: empty between, no check on the way
                if (side == CH_WHITE && sq == 60) {
                    if ((c->castle & 1) && !c->sq[61] && !c->sq[62] && c->sq[63] == CH_R &&
                        !attacked(c, 60, enemy) && !attacked(c, 61, enemy) && !attacked(c, 62, enemy)) {
                        n = add(out, n, 60, 62, 0);
                    }
                    if ((c->castle & 2) && !c->sq[59] && !c->sq[58] && !c->sq[57] && c->sq[56] == CH_R &&
                        !attacked(c, 60, enemy) && !attacked(c, 59, enemy) && !attacked(c, 58, enemy)) {
                        n = add(out, n, 60, 58, 0);
                    }
                } else if (side == CH_BLACK && sq == 4) {
                    if ((c->castle & 4) && !c->sq[5] && !c->sq[6] && c->sq[7] == -CH_R &&
                        !attacked(c, 4, enemy) && !attacked(c, 5, enemy) && !attacked(c, 6, enemy)) {
                        n = add(out, n, 4, 6, 0);
                    }
                    if ((c->castle & 8) && !c->sq[3] && !c->sq[2] && !c->sq[1] && c->sq[0] == -CH_R &&
                        !attacked(c, 4, enemy) && !attacked(c, 3, enemy) && !attacked(c, 2, enemy)) {
                        n = add(out, n, 4, 2, 0);
                    }
                }
            }
        } else {
            for (int set = 0; set < 2; set++) {
                if ((set == 0 && t == CH_R) || (set == 1 && t == CH_B)) {
                    continue;           // rook: straight only, bishop: diagonal only, queen: both
                }
                const int8_t (*d)[2] = set == 0 ? DIAG : ORTH;
                for (int i = 0; i < 4; i++) {
                    for (int k = 1; k < 8; k++) {
                        int rr = r + d[i][0] * k, cc = col + d[i][1] * k;
                        if (!on_board(rr, cc)) {
                            break;
                        }
                        int8_t q = c->sq[rr * 8 + cc];
                        if (q) {
                            if (side_of(q) == enemy) {
                                n = add(out, n, sq, rr * 8 + cc, 0);
                            }
                            break;
                        }
                        if (!captures_only) {
                            n = add(out, n, sq, rr * 8 + cc, 0);
                        }
                    }
                }
            }
        }
    }
    return n;
}

void chess_make(chess_t *c, chess_move_t m)
{
    int8_t p = c->sq[m.from];
    int t = abs(p);
    int8_t captured = c->sq[m.to];
    c->quiet = (t == CH_P || captured) ? 0 : (uint8_t)(c->quiet < 255 ? c->quiet + 1 : 255);
    if (t == CH_P && m.to == c->ep && !captured) {
        c->sq[(m.from / 8) * 8 + m.to % 8] = 0;         // en passant: the pawn beside goes
    }
    c->sq[m.to] = m.promo ? (int8_t)(p > 0 ? m.promo : -m.promo) : p;
    c->sq[m.from] = 0;
    if (t == CH_K && abs(m.to - m.from) == 2) {         // castling: the rook jumps over
        int rf = m.to == 62 ? 63 : m.to == 58 ? 56 : m.to == 6 ? 7 : 0;
        int rt = m.to == 62 ? 61 : m.to == 58 ? 59 : m.to == 6 ? 5 : 3;
        c->sq[rt] = c->sq[rf];
        c->sq[rf] = 0;
    }
    if (m.from == 60) {
        c->castle &= ~3;
    }
    if (m.from == 4) {
        c->castle &= ~12;
    }
    if (m.from == 63 || m.to == 63) {
        c->castle &= ~1;
    }
    if (m.from == 56 || m.to == 56) {
        c->castle &= ~2;
    }
    if (m.from == 7 || m.to == 7) {
        c->castle &= ~4;
    }
    if (m.from == 0 || m.to == 0) {
        c->castle &= ~8;
    }
    c->ep = (int8_t)(t == CH_P && abs(m.to - m.from) == 16 ? (m.from + m.to) / 2 : -1);
    c->side ^= 1;
    c->ply++;
}

// Legal: after the move the mover's king is not attacked
static bool legal_after(const chess_t *after)
{
    return !chess_in_check(after, after->side ^ 1);
}

int chess_moves(const chess_t *c, chess_move_t *out)
{
    chess_move_t all[CH_MAX_MOVES];
    int n = pseudo_moves(c, all, false), k = 0;
    for (int i = 0; i < n; i++) {
        chess_t t = *c;
        chess_make(&t, all[i]);
        if (legal_after(&t)) {
            out[k++] = all[i];
        }
    }
    return k;
}

chess_status_t chess_status(const chess_t *c)
{
    chess_move_t m[CH_MAX_MOVES];
    if (chess_moves(c, m) == 0) {
        return chess_in_check(c, c->side) ? CH_MATE : CH_STALEMATE;
    }
    if (c->quiet >= 100 || c->ply >= 400) {
        return CH_DRAW;
    }
    int minors = 0, others = 0;
    for (int i = 0; i < 64; i++) {
        int t = abs(c->sq[i]);
        minors += t == CH_N || t == CH_B;
        others += t == CH_P || t == CH_R || t == CH_Q;
    }
    return others == 0 && minors <= 1 ? CH_DRAW : CH_PLAYING;     // nobody can mate any more
}

uint32_t chess_perft(const chess_t *c, int depth)
{
    chess_move_t m[CH_MAX_MOVES];
    int n = chess_moves(c, m);
    if (depth <= 1) {
        return (uint32_t)n;
    }
    uint32_t total = 0;
    for (int i = 0; i < n; i++) {
        chess_t t = *c;
        chess_make(&t, m[i]);
        total += chess_perft(&t, depth - 1);
    }
    return total;
}

/* ---- the bot */

static const int16_t value[7] = { 0, 100, 320, 330, 500, 900, 0 };
#define MATE    30000
#define INF     32000

// Position bonus for a piece of type t on row r (from its own side: 7 = home row), column col
static int place_bonus(int t, int r, int col)
{
    int center = 7 - (abs(2 * col - 7) + abs(2 * r - 7)) / 2;     // 0 corner .. 6 middle
    switch (t) {
    case CH_P: return (7 - r - 1) * 6 + (col >= 2 && col <= 5 ? (6 - r) * 3 : 0) - 6;
    case CH_N: return center * 6 - 20;
    case CH_B: return center * 3 - 8;
    case CH_R: return r == 1 ? 15 : 0;
    case CH_Q: return center * 2;
    case CH_K: return r == 7 ? (col <= 2 || col >= 6 ? 20 : 0) : -12 * (7 - r);
    default:   return 0;
    }
}

// Score for the side to move
static int evaluate(const chess_t *c)
{
    int s = 0;
    for (int i = 0; i < 64; i++) {
        int8_t p = c->sq[i];
        if (!p) {
            continue;
        }
        int t = abs(p), r = i / 8, col = i % 8;
        int v = value[t] + place_bonus(t, p > 0 ? r : 7 - r, col);
        s += p > 0 ? v : -v;
    }
    return c->side == CH_WHITE ? s : -s;
}

uint32_t chess_bot_nodes;

typedef struct {
    uint32_t nodes, limit;
    bool stop;
} search_t;

// Captures first, the most valuable victim by the cheapest attacker first
static void order(const chess_t *c, chess_move_t *m, int n)
{
    int key[CH_MAX_MOVES];
    for (int i = 0; i < n; i++) {
        int victim = abs(c->sq[m[i].to]);
        key[i] = victim ? value[victim] * 10 - value[abs(c->sq[m[i].from])] / 10 : (m[i].promo ? 8000 : 0);
    }
    for (int i = 1; i < n; i++) {
        chess_move_t mv = m[i];
        int k = key[i], j = i - 1;
        while (j >= 0 && key[j] < k) {
            m[j + 1] = m[j];
            key[j + 1] = key[j];
            j--;
        }
        m[j + 1] = mv;
        key[j + 1] = k;
    }
}

static int quiesce(const chess_t *c, int alpha, int beta, int qdepth, search_t *s)
{
    if (++s->nodes > s->limit) {
        s->stop = true;
        return 0;
    }
    int stand = evaluate(c);
    if (stand >= beta) {
        return beta;
    }
    if (stand > alpha) {
        alpha = stand;
    }
    if (qdepth == 0) {
        return alpha;
    }
    chess_move_t m[CH_MAX_MOVES];
    int n = pseudo_moves(c, m, true);
    order(c, m, n);
    for (int i = 0; i < n; i++) {
        chess_t t = *c;
        chess_make(&t, m[i]);
        if (!legal_after(&t)) {
            continue;
        }
        int sc = -quiesce(&t, -beta, -alpha, qdepth - 1, s);
        if (s->stop) {
            return 0;
        }
        if (sc >= beta) {
            return beta;
        }
        if (sc > alpha) {
            alpha = sc;
        }
    }
    return alpha;
}

static int negamax(const chess_t *c, int depth, int alpha, int beta, int ply, search_t *s)
{
    if (depth == 0) {
        return quiesce(c, alpha, beta, 4, s);
    }
    if (++s->nodes > s->limit) {
        s->stop = true;
        return 0;
    }
    chess_move_t m[CH_MAX_MOVES];
    int n = pseudo_moves(c, m, false), legal = 0;
    order(c, m, n);
    for (int i = 0; i < n; i++) {
        chess_t t = *c;
        chess_make(&t, m[i]);
        if (!legal_after(&t)) {
            continue;
        }
        legal++;
        int sc = -negamax(&t, depth - 1, -beta, -alpha, ply + 1, s);
        if (s->stop) {
            return 0;
        }
        if (sc >= beta) {
            return beta;
        }
        if (sc > alpha) {
            alpha = sc;
        }
    }
    if (!legal) {
        return chess_in_check(c, c->side) ? -MATE + ply : 0;
    }
    return alpha;
}

chess_move_t chess_bot(const chess_t *c, int depth, int noise, uint32_t node_limit, uint32_t seed)
{
    chess_move_t m[CH_MAX_MOVES];
    int n = chess_moves(c, m);
    if (n == 0) {
        return (chess_move_t){ 0, 0, 0 };
    }
    order(c, m, n);
    int jitter[CH_MAX_MOVES];
    uint32_t r = seed | 1;
    for (int i = 0; i < n; i++) {
        jitter[i] = noise ? (int)(lcg(&r) % (uint32_t)(2 * noise + 1)) - noise : 0;
    }
    search_t s = { 0, node_limit, false };
    chess_move_t best = m[0];
    for (int d = 1; d <= depth; d++) {
        int best_i = -1, best_score = -INF;
        for (int i = 0; i < n; i++) {
            chess_t t = *c;
            chess_make(&t, m[i]);
            // only an exact score matters if it can beat the best so far (after the jitter)
            int a = best_i < 0 ? -INF : best_score - jitter[i];
            int sc = -negamax(&t, d - 1, -INF, -a, 1, &s);
            if (s.stop) {
                break;
            }
            if (best_i < 0 || sc > a) {
                best_score = sc + jitter[i];
                best_i = i;
            }
        }
        if (s.stop || best_i < 0) {
            break;              // this depth did not finish: keep the previous answer
        }
        best = m[best_i];
        chess_move_t tmp = m[best_i];   // search the best one first next time
        memmove(&m[1], &m[0], best_i * sizeof(m[0]));
        int jt = jitter[best_i];
        memmove(&jitter[1], &jitter[0], best_i * sizeof(jitter[0]));
        jitter[0] = jt;
        m[0] = tmp;
    }
    chess_bot_nodes = s.nodes;
    return best;
}
