#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define DKS_MENU_ESC_TIMEOUT_MS     80ULL
#define DKS_MENU_MAX_GATES          64U
#define DKS_MENU_DEFAULT_WINDOW_ROWS 10U

typedef enum {
    DKS_MENU_KEY_NONE = 0,
    DKS_MENU_KEY_UP,
    DKS_MENU_KEY_DOWN,
    DKS_MENU_KEY_ENTER,
    DKS_MENU_KEY_CANCEL,
    DKS_MENU_KEY_SELECT_NUM,
} dks_menu_key_t;

typedef enum {
    DKS_MENU_STATE_IDLE = 0,
    DKS_MENU_STATE_ESC,
    DKS_MENU_STATE_CSI,
    DKS_MENU_STATE_SS3,
} dks_menu_parser_state_t;

typedef struct {
    dks_menu_parser_state_t state;
    uint64_t esc_ms;
    char num_buf[8];
    size_t num_len;
    uint32_t selected_num; /* 1-based index when DKS_MENU_KEY_SELECT_NUM is returned */
    bool prev_cr;
} dks_menu_parser_t;

typedef struct {
    char name[65];
    char phone[33];
    bool is_current;
} dks_menu_gate_t;

/* Initialize/reset raw-byte ANSI VT100 menu parser state machine. */
void dks_menu_parser_init(dks_menu_parser_t *p);

/* Feed one raw byte with injected monotonic clock `now_ms`. */
dks_menu_key_t dks_menu_parser_feed(dks_menu_parser_t *p, uint8_t byte, uint64_t now_ms);

/*
 * Advance parser timer with injected monotonic clock `now_ms`.
 * Returns DKS_MENU_KEY_CANCEL if a lone ESC (0x1B) has waited >= DKS_MENU_ESC_TIMEOUT_MS (80 ms).
 */
dks_menu_key_t dks_menu_parser_tick(dks_menu_parser_t *p, uint64_t now_ms);

/* Wrap-around index helpers for Up/Down navigation. */
size_t dks_menu_move_up(size_t selected, size_t count);
size_t dks_menu_move_down(size_t selected, size_t count);

/*
 * Render a GRUB-style VT100 gate selection menu into `out` (NUL-terminated).
 * Emits inverse highlight (\x1b[7m ... \x1b[0m) on `selected`, 1-based index (`1) `),
 * gate name & phone, `[current]` when `is_current`, and a bounded scroll window
 * around `selected` with `... (N above)` / `... (N below)` indicators.
 * Returns false if `out` is NULL, `out_cap == 0`, `count > 0 && !gates`, or truncated.
 */
bool dks_menu_render(
    const dks_menu_gate_t *gates,
    size_t count,
    size_t selected,
    size_t window_rows,
    char *out,
    size_t out_cap);

#ifdef __cplusplus
}
#endif
