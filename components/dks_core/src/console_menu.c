#include "dks_console_menu.h"

#include <stdarg.h>
#include <stdio.h>
#include <string.h>

void dks_menu_parser_init(dks_menu_parser_t *p)
{
    if (!p) {
        return;
    }
    memset(p, 0, sizeof(*p));
}

static void reset_num_buf(dks_menu_parser_t *p)
{
    p->num_len = 0U;
    p->num_buf[0] = '\0';
}

dks_menu_key_t dks_menu_parser_feed(dks_menu_parser_t *p, uint8_t byte, uint64_t now_ms)
{
    if (!p) {
        return DKS_MENU_KEY_NONE;
    }

    switch (p->state) {
    case DKS_MENU_STATE_ESC:
        p->prev_cr = false;
        if (byte == (uint8_t)'[') {
            p->state = DKS_MENU_STATE_CSI;
            p->esc_ms = now_ms;
            return DKS_MENU_KEY_NONE;
        }
        if (byte == (uint8_t)'O') {
            p->state = DKS_MENU_STATE_SS3;
            p->esc_ms = now_ms;
            return DKS_MENU_KEY_NONE;
        }
        if (byte == 0x1BU) {
            p->esc_ms = now_ms;
            return DKS_MENU_KEY_NONE;
        }
        p->state = DKS_MENU_STATE_IDLE;
        if (byte == 0x03U) {
            reset_num_buf(p);
            return DKS_MENU_KEY_CANCEL;
        }
        return DKS_MENU_KEY_NONE;

    case DKS_MENU_STATE_CSI:
        p->prev_cr = false;
        if (byte == (uint8_t)'A') {
            p->state = DKS_MENU_STATE_IDLE;
            reset_num_buf(p);
            return DKS_MENU_KEY_UP;
        }
        if (byte == (uint8_t)'B') {
            p->state = DKS_MENU_STATE_IDLE;
            reset_num_buf(p);
            return DKS_MENU_KEY_DOWN;
        }
        if ((byte >= 0x20U && byte <= 0x3FU)) {
            /* CSI parameter / intermediate bytes (e.g. ESC [ 1 ; 2 A) */
            p->esc_ms = now_ms;
            return DKS_MENU_KEY_NONE;
        }
        if (byte == 0x1BU) {
            p->state = DKS_MENU_STATE_ESC;
            p->esc_ms = now_ms;
            return DKS_MENU_KEY_NONE;
        }
        p->state = DKS_MENU_STATE_IDLE;
        if (byte == 0x03U) {
            reset_num_buf(p);
            return DKS_MENU_KEY_CANCEL;
        }
        return DKS_MENU_KEY_NONE;

    case DKS_MENU_STATE_SS3:
        p->prev_cr = false;
        if (byte == (uint8_t)'A') {
            p->state = DKS_MENU_STATE_IDLE;
            reset_num_buf(p);
            return DKS_MENU_KEY_UP;
        }
        if (byte == (uint8_t)'B') {
            p->state = DKS_MENU_STATE_IDLE;
            reset_num_buf(p);
            return DKS_MENU_KEY_DOWN;
        }
        if (byte == 0x1BU) {
            p->state = DKS_MENU_STATE_ESC;
            p->esc_ms = now_ms;
            return DKS_MENU_KEY_NONE;
        }
        p->state = DKS_MENU_STATE_IDLE;
        if (byte == 0x03U) {
            reset_num_buf(p);
            return DKS_MENU_KEY_CANCEL;
        }
        return DKS_MENU_KEY_NONE;

    case DKS_MENU_STATE_IDLE:
    default:
        if (byte == (uint8_t)'\n' && p->prev_cr) {
            p->prev_cr = false;
            return DKS_MENU_KEY_NONE;
        }
        p->prev_cr = (byte == (uint8_t)'\r');
        if (byte == 0x1BU) {
            p->state = DKS_MENU_STATE_ESC;
            p->esc_ms = now_ms;
            return DKS_MENU_KEY_NONE;
        }
        if (byte == 0x03U || byte == (uint8_t)'q' || byte == (uint8_t)'Q') {
            reset_num_buf(p);
            return DKS_MENU_KEY_CANCEL;
        }
        if (byte == (uint8_t)'\r' || byte == (uint8_t)'\n') {
            if (p->num_len > 0U) {
                uint32_t val = 0U;
                for (size_t i = 0U; i < p->num_len; i++) {
                    val = val * 10U + (uint32_t)(p->num_buf[i] - '0');
                }
                reset_num_buf(p);
                if (val == 0U) {
                    return DKS_MENU_KEY_NONE;
                }
                p->selected_num = val;
                return DKS_MENU_KEY_SELECT_NUM;
            }
            return DKS_MENU_KEY_ENTER;
        }
        if (byte >= (uint8_t)'0' && byte <= (uint8_t)'9') {
            if (p->num_len + 1U < sizeof(p->num_buf)) {
                p->num_buf[p->num_len++] = (char)byte;
                p->num_buf[p->num_len] = '\0';
            }
            return DKS_MENU_KEY_NONE;
        }
        if (byte == 0x08U || byte == 0x7FU) {
            if (p->num_len > 0U) {
                p->num_len--;
                p->num_buf[p->num_len] = '\0';
            }
            return DKS_MENU_KEY_NONE;
        }
        return DKS_MENU_KEY_NONE;
    }
}

dks_menu_key_t dks_menu_parser_tick(dks_menu_parser_t *p, uint64_t now_ms)
{
    if (!p) {
        return DKS_MENU_KEY_NONE;
    }
    if (now_ms >= p->esc_ms && (now_ms - p->esc_ms) >= DKS_MENU_ESC_TIMEOUT_MS) {
        if (p->state == DKS_MENU_STATE_ESC) {
            p->state = DKS_MENU_STATE_IDLE;
            p->prev_cr = false;
            reset_num_buf(p);
            return DKS_MENU_KEY_CANCEL;
        }
        if (p->state == DKS_MENU_STATE_CSI || p->state == DKS_MENU_STATE_SS3) {
            p->state = DKS_MENU_STATE_IDLE;
            p->prev_cr = false;
            return DKS_MENU_KEY_NONE;
        }
    }
    return DKS_MENU_KEY_NONE;
}

size_t dks_menu_move_up(size_t selected, size_t count)
{
    if (count == 0U) {
        return 0U;
    }
    if (selected == 0U || selected >= count) {
        return count - 1U;
    }
    return selected - 1U;
}

size_t dks_menu_move_down(size_t selected, size_t count)
{
    if (count == 0U) {
        return 0U;
    }
    return (selected + 1U) % count;
}

static bool appendf(char *out, size_t out_cap, size_t *pos, const char *fmt, ...)
{
    if (*pos >= out_cap) {
        return false;
    }
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(out + *pos, out_cap - *pos, fmt, ap);
    va_end(ap);
    if (n < 0 || (size_t)n >= (out_cap - *pos)) {
        return false;
    }
    *pos += (size_t)n;
    return true;
}

bool dks_menu_render(
    const dks_menu_gate_t *gates,
    size_t count,
    size_t selected,
    size_t window_rows,
    char *out,
    size_t out_cap)
{
    if (!out || out_cap == 0U || (count > 0U && !gates)) {
        return false;
    }

    out[0] = '\0';
    size_t pos = 0U;

    if (!appendf(out, out_cap, &pos, "\x1b[2J\x1b[H")) {
        out[0] = '\0';
        return false;
    }

    if (count == 0U) {
        if (!appendf(out, out_cap, &pos,
                     "No gates available.\r\nPress Esc or q to cancel.\r\n")) {
            out[0] = '\0';
            return false;
        }
        return true;
    }

    if (selected >= count) {
        selected = count - 1U;
    }
    if (window_rows == 0U) {
        window_rows = DKS_MENU_DEFAULT_WINDOW_ROWS;
    }

    size_t start = 0U;
    size_t end = count;
    if (count > window_rows) {
        size_t half = window_rows / 2U;
        if (selected <= half) {
            start = 0U;
        } else if (selected + (window_rows - half) >= count) {
            start = count - window_rows;
        } else {
            start = selected - half;
        }
        end = start + window_rows;
    }

    if (!appendf(out, out_cap, &pos,
                 "Select gate (Up/Down + Enter, or 1-%zu + Enter, Esc/q to cancel):\r\n",
                 count)) {
        out[0] = '\0';
        return false;
    }

    if (start > 0U) {
        if (!appendf(out, out_cap, &pos, "  ... (%zu above)\r\n", start)) {
            out[0] = '\0';
            return false;
        }
    }

    for (size_t i = start; i < end; i++) {
        const char *tag = gates[i].is_current ? " [current]" : "";
        bool ok;
        if (i == selected) {
            ok = appendf(out, out_cap, &pos,
                         "\x1b[7m> %zu) %s (%s)%s\x1b[0m\r\n",
                         i + 1U, gates[i].name, gates[i].phone, tag);
        } else {
            ok = appendf(out, out_cap, &pos,
                         "  %zu) %s (%s)%s\r\n",
                         i + 1U, gates[i].name, gates[i].phone, tag);
        }
        if (!ok) {
            out[0] = '\0';
            return false;
        }
    }

    if (end < count) {
        if (!appendf(out, out_cap, &pos, "  ... (%zu below)\r\n", count - end)) {
            out[0] = '\0';
            return false;
        }
    }

    return true;
}
