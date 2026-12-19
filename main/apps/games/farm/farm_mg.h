/*
 * Tani Santuy mini games: the rules and the bots, without any drawing (no LVGL here).
 *
 *   tic-tac-toe     3x3, the farmer is X and starts; the bot plays best moves with some chance
 *   ular tangga     snakes and ladders on 100 squares, one die, bounce back from 100
 *   catur           chess with all rules (castling, en passant, promotion to a queen); the bot is
 *                   an alpha-beta search with a node limit so it never thinks too long
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

/* ---------------------------------------------------------------- tic-tac-toe */

#define TTT_EMPTY   0
#define TTT_X       1       // the farmer
#define TTT_O       2       // the bot

/**
 * @return 0 still playing, TTT_X / TTT_O winner, 3 draw
 */
int ttt_winner(const uint8_t b[9]);

/**
 * @brief The bot's move: the best one (never loses) with `skill` percent chance, else a random free cell
 * @return cell 0..8, -1 if the board is full
 */
int ttt_bot_move(const uint8_t b[9], int skill, uint32_t rnd);

/* ---------------------------------------------------------------- ular tangga */

#define ULAR_LAST   100
#define ULAR_LINKS  16

extern const uint8_t ular_links[ULAR_LINKS][2];     // from, to (up = ladder, down = snake)

/**
 * @brief Square after walking `roll` squares from `pos` (0 = not on the board yet), bouncing back from 100
 */
int ular_walk(int pos, int roll);

/**
 * @brief Where a snake or ladder on `pos` leads (pos itself if there is none)
 */
int ular_jump(int pos);

/* ---------------------------------------------------------------- catur */

// Pieces: white > 0, black < 0. Squares 0..63: row * 8 + col, row 0 = rank 8 (black's side, top).
enum { CH_EMPTY, CH_P, CH_N, CH_B, CH_R, CH_Q, CH_K };
#define CH_WHITE    0
#define CH_BLACK    1
#define CH_MAX_MOVES 128

typedef struct {
    int8_t sq[64];
    uint8_t side;           // CH_WHITE / CH_BLACK to move
    uint8_t castle;         // 1 white king side, 2 white queen side, 4 black king side, 8 black queen side
    int8_t ep;              // en passant target square, -1 = none
    uint8_t quiet;          // half moves since a capture or pawn move (50 move rule at 100)
    uint16_t ply;
} chess_t;

typedef struct {
    uint8_t from, to;
    uint8_t promo;          // piece type a pawn becomes (CH_Q), 0 = none
} chess_move_t;

typedef enum {
    CH_PLAYING,
    CH_MATE,                // the side to move is checkmated
    CH_STALEMATE,
    CH_DRAW,                // 50 moves, only kings left, or the game got too long
} chess_status_t;

void chess_new(chess_t *c);

/**
 * @brief Set up a position from FEN (piece placement, side, castling, en passant). For tests.
 */
bool chess_fen(chess_t *c, const char *fen);

int chess_moves(const chess_t *c, chess_move_t *out);          // legal moves, returns the count
void chess_make(chess_t *c, chess_move_t m);
bool chess_in_check(const chess_t *c, int side);
chess_status_t chess_status(const chess_t *c);

/**
 * @brief Number of move sequences of `depth` half moves (to check the move generator)
 */
uint32_t chess_perft(const chess_t *c, int depth);

/**
 * @brief The bot's move for the side to move.
 * @param depth      deepest full search (plus captures), 1..4
 * @param noise      random centipawns added to each first move: higher = weaker, more human
 * @param node_limit stop thinking after this many positions (keeps the best move found so far)
 */
chess_move_t chess_bot(const chess_t *c, int depth, int noise, uint32_t node_limit, uint32_t seed);

extern uint32_t chess_bot_nodes;     // positions the last chess_bot() call looked at
