#include "dks_at_txn.h"
#include "unity.h"
#include <string.h>

typedef struct {
    const uint8_t *data;
    size_t len;
    uint32_t delay_ms;
    bool disconnect_here;
} rx_event_t;

typedef struct {
    rx_event_t events[32];
    size_t event_count;
    size_t event_idx;
    size_t event_offset;

    uint8_t tx_buf[2048];
    size_t tx_len;

    uint64_t now;
    bool disconnected;
    bool acquire_ok;
    bool session_holds;
    bool acquired;
    bool released;
} mock_io_ctx_t;

static int mock_write(void *ctx, const uint8_t *buf, size_t len)
{
    mock_io_ctx_t *m = (mock_io_ctx_t *)ctx;
    if (m->disconnected) {
        return -1;
    }
    if (m->tx_len + len <= sizeof(m->tx_buf)) {
        memcpy(m->tx_buf + m->tx_len, buf, len);
        m->tx_len += len;
    }
    return (int)len;
}

static int mock_read_bytes(void *ctx, uint8_t *buf, size_t max_len, uint32_t timeout_ms)
{
    mock_io_ctx_t *m = (mock_io_ctx_t *)ctx;
    if (m->disconnected) {
        return -1;
    }
    if (m->event_idx >= m->event_count) {
        m->now += timeout_ms;
        return 0;
    }

    rx_event_t *ev = &m->events[m->event_idx];
    if (ev->disconnect_here) {
        m->disconnected = true;
        return -1;
    }
    if (ev->delay_ms > timeout_ms) {
        ev->delay_ms -= timeout_ms;
        m->now += timeout_ms;
        return 0;
    }

    m->now += ev->delay_ms;
    ev->delay_ms = 0;

    if (ev->len == 0) {
        m->event_idx++;
        m->event_offset = 0;
        return 0;
    }

    size_t avail = ev->len - m->event_offset;
    size_t to_copy = (avail < max_len) ? avail : max_len;
    memcpy(buf, ev->data + m->event_offset, to_copy);
    m->event_offset += to_copy;
    if (m->event_offset >= ev->len) {
        m->event_idx++;
        m->event_offset = 0;
    }
    return (int)to_copy;
}

static uint64_t mock_now_ms(void *ctx)
{
    return ((mock_io_ctx_t *)ctx)->now;
}

static bool mock_is_disconnected(void *ctx)
{
    return ((mock_io_ctx_t *)ctx)->disconnected;
}

static bool mock_acquire_rct(void *ctx, bool *session_holds_out)
{
    mock_io_ctx_t *m = (mock_io_ctx_t *)ctx;
    if (session_holds_out != NULL) {
        *session_holds_out = m->session_holds;
    }
    if (m->acquire_ok) {
        m->acquired = true;
    }
    return m->acquire_ok;
}

static void mock_release_rct(void *ctx)
{
    ((mock_io_ctx_t *)ctx)->released = true;
}

static dks_at_profile_t make_profile(void)
{
    dks_at_profile_t p = {
        .entry_reply = "AT\r\n",
        .already_in_at_reply = "IN_AT\r\n",
        .ok_reply = "OK\r\n",
        .err_reply = "ERR\r\n",
        .exit_reply = "EXIT\r\n",
        .query_names = { "SF", "BAUD" },
        .query_count = 2,
        .verified = true,
        .bench_id = "bench-1",
    };
    return p;
}

static dks_at_txn_precheck_t make_quiet_pre(uint64_t now)
{
    dks_at_txn_precheck_t pre = {
        .last_rx_ms = now - 10000ULL,
        .last_tx_ms = now - 10000ULL,
        .open_ms = now - 60000ULL,
        .has_cut_session = false,
        .cut_session_ms = 0,
        .update_mode_marked = false,
        .console_mode = false,
    };
    return pre;
}

static dks_at_txn_io_t make_io(mock_io_ctx_t *m)
{
    m->acquire_ok = true;
    dks_at_txn_io_t io = {
        .write = mock_write,
        .read_bytes = mock_read_bytes,
        .now_ms = mock_now_ms,
        .is_disconnected = mock_is_disconnected,
        .acquire_rct = mock_acquire_rct,
        .release_rct = mock_release_rct,
        .ctx = m,
    };
    return io;
}

static void test_txn_precheck_failures(void)
{
    mock_io_ctx_t m;
    memset(&m, 0, sizeof(m));
    m.now = 100000ULL;
    dks_at_txn_io_t io = make_io(&m);
    dks_at_profile_t p = make_profile();
    dks_at_txn_precheck_t pre = make_quiet_pre(m.now);
    dks_at_txn_result_t res;
    const char *cmds[] = { "AT+PWR=22" };

    /* Unverified profile */
    TEST_ASSERT_EQUAL(DKS_RCT_ERR_PROFILE_UNVERIFIED,
                      dks_at_txn_run(&io, dks_at_profile_default(), &pre, cmds, 1, &res));
    TEST_ASSERT_EQUAL_UINT(0, m.tx_len);

    /* Bad command */
    const char *bad_cmds[] = { "AT+PWR=22", "AT+EXIT" };
    TEST_ASSERT_EQUAL(DKS_RCT_ERR_COMMAND_REJECTED,
                      dks_at_txn_run(&io, &p, &pre, bad_cmds, 2, &res));
    TEST_ASSERT_EQUAL_UINT(1, res.bad_index);
    TEST_ASSERT_EQUAL_UINT(0, m.tx_len);

    /* Update mode marked */
    pre.update_mode_marked = true;
    TEST_ASSERT_EQUAL(DKS_RCT_ERR_UPDATE_MODE,
                      dks_at_txn_run(&io, &p, &pre, cmds, 1, &res));
    TEST_ASSERT_EQUAL_UINT(0, m.tx_len);
    pre.update_mode_marked = false;

    /* Quiet-line checks: 9s rx, 9s tx, 59s open, 59s cut */
    dks_at_txn_precheck_t q = pre;
    q.last_rx_ms = m.now - 9999ULL;
    TEST_ASSERT_EQUAL(DKS_RCT_ERR_LINE_BUSY, dks_at_txn_run(&io, &p, &q, cmds, 1, &res));

    q = pre;
    q.last_tx_ms = m.now - 9999ULL;
    TEST_ASSERT_EQUAL(DKS_RCT_ERR_LINE_BUSY, dks_at_txn_run(&io, &p, &q, cmds, 1, &res));

    q = pre;
    q.open_ms = m.now - 59999ULL;
    TEST_ASSERT_EQUAL(DKS_RCT_ERR_LINE_BUSY, dks_at_txn_run(&io, &p, &q, cmds, 1, &res));

    q = pre;
    q.has_cut_session = true;
    q.cut_session_ms = m.now - 59999ULL;
    TEST_ASSERT_EQUAL(DKS_RCT_ERR_LINE_BUSY, dks_at_txn_run(&io, &p, &q, cmds, 1, &res));

    /* Session holds owner */
    m.acquire_ok = false;
    m.session_holds = true;
    TEST_ASSERT_EQUAL(DKS_RCT_ERR_SESSION_OPEN, dks_at_txn_run(&io, &p, &pre, cmds, 1, &res));
    TEST_ASSERT_EQUAL_UINT(0, m.tx_len);
}

static void test_txn_stream_mode_no_reply(void)
{
    mock_io_ctx_t m;
    memset(&m, 0, sizeof(m));
    m.now = 100000ULL;
    dks_at_txn_io_t io = make_io(&m);
    dks_at_profile_t p = make_profile();
    dks_at_txn_precheck_t pre = make_quiet_pre(m.now);
    dks_at_txn_result_t res;
    const char *cmds[] = { "AT+PWR=22" };

    TEST_ASSERT_EQUAL(DKS_RCT_ERR_NO_ENTRY_REPLY, dks_at_txn_run(&io, &p, &pre, cmds, 1, &res));
    TEST_ASSERT_EQUAL_UINT(5, m.tx_len);
    TEST_ASSERT_EQUAL_UINT8_ARRAY((const uint8_t *)"+++\r\n", m.tx_buf, 5);
    TEST_ASSERT_EQUAL(DKS_RADIO_UNKNOWN, res.radio_state);
    TEST_ASSERT_TRUE(m.released);
}

static void test_txn_confirmed_split_entry_and_exit(void)
{
    mock_io_ctx_t m;
    memset(&m, 0, sizeof(m));
    m.now = 100000ULL;

    /* Split entry reply "AT" + "\r\n", then 300ms silence (implicit via cmd delay), cmd reply, exit reply */
    m.events[0] = (rx_event_t){ .data = (const uint8_t *)"AT", .len = 2, .delay_ms = 20 };
    m.events[1] = (rx_event_t){ .data = (const uint8_t *)"\r\n", .len = 2, .delay_ms = 20 };
    /* 300ms silence passes because next event has delay_ms = 350 > 300 */
    m.events[2] = (rx_event_t){ .data = (const uint8_t *)"OK\r\n", .len = 4, .delay_ms = 350 };
    m.events[3] = (rx_event_t){ .data = (const uint8_t *)"EXIT\r\n", .len = 6, .delay_ms = 10 };

    m.event_count = 4;

    dks_at_txn_io_t io = make_io(&m);
    dks_at_profile_t p = make_profile();
    dks_at_txn_precheck_t pre = make_quiet_pre(m.now);
    dks_at_txn_result_t res;
    const char *cmds[] = { "at+pwr=22" };

    TEST_ASSERT_EQUAL(DKS_RCT_OK, dks_at_txn_run(&io, &p, &pre, cmds, 1, &res));
    TEST_ASSERT_EQUAL(DKS_RADIO_OK, res.radio_state);
    TEST_ASSERT_TRUE(res.exit_attempted);
    TEST_ASSERT_TRUE(res.exit_confirmed);
    TEST_ASSERT_EQUAL_UINT(1, res.results_count);
    TEST_ASSERT_TRUE(res.results[0].ok);
    TEST_ASSERT_EQUAL_STRING("AT+PWR=22", res.results[0].cmd);
    TEST_ASSERT_EQUAL_STRING("OK\r\n", res.results[0].reply);
    TEST_ASSERT_TRUE(m.released);

    const char *expected_tx = "+++\r\nAT+PWR=22\r\nAT+EXIT\r\n";
    TEST_ASSERT_EQUAL_UINT(strlen(expected_tx), m.tx_len);
    TEST_ASSERT_EQUAL_UINT8_ARRAY((const uint8_t *)expected_tx, m.tx_buf, strlen(expected_tx));
}

static void test_txn_board_bytes_during_silence_rejected(void)
{
    mock_io_ctx_t m;
    memset(&m, 0, sizeof(m));
    m.now = 100000ULL;

    m.events[0] = (rx_event_t){ .data = (const uint8_t *)"AT\r\n", .len = 4, .delay_ms = 10 };
    m.events[1] = (rx_event_t){ .data = (const uint8_t *)"X", .len = 1, .delay_ms = 100 };
    m.event_count = 2;

    dks_at_txn_io_t io = make_io(&m);
    dks_at_profile_t p = make_profile();
    dks_at_txn_precheck_t pre = make_quiet_pre(m.now);
    dks_at_txn_result_t res;
    const char *cmds[] = { "AT+PWR=22" };

    TEST_ASSERT_EQUAL(DKS_RCT_ERR_NO_ENTRY_REPLY, dks_at_txn_run(&io, &p, &pre, cmds, 1, &res));
    TEST_ASSERT_EQUAL_UINT(5, m.tx_len);
    TEST_ASSERT_EQUAL(DKS_RADIO_UNKNOWN, res.radio_state);
    TEST_ASSERT_TRUE(m.released);
}

static void test_txn_update_mode_detected(void)
{
    mock_io_ctx_t m;
    memset(&m, 0, sizeof(m));
    m.now = 100000ULL;

    static const uint8_t um[4] = { 0x3F, 0x3E, 0x01, 0x0A };
    m.events[0] = (rx_event_t){ .data = um, .len = 4, .delay_ms = 10 };
    m.event_count = 1;

    dks_at_txn_io_t io = make_io(&m);
    dks_at_profile_t p = make_profile();
    dks_at_txn_precheck_t pre = make_quiet_pre(m.now);
    dks_at_txn_result_t res;
    const char *cmds[] = { "AT+PWR=22" };

    TEST_ASSERT_EQUAL(DKS_RCT_ERR_UPDATE_MODE, dks_at_txn_run(&io, &p, &pre, cmds, 1, &res));
    TEST_ASSERT_TRUE(res.update_mode_marked);
    TEST_ASSERT_EQUAL(DKS_RADIO_UNKNOWN, res.radio_state);
    TEST_ASSERT_EQUAL_UINT(5, m.tx_len);
    TEST_ASSERT_TRUE(m.released);
}

static void test_txn_cmd_silence_skips_exit_vs_bad_reply_sends_exit(void)
{
    /* Silence after command -> NO AT+EXIT */
    mock_io_ctx_t m;
    memset(&m, 0, sizeof(m));
    m.now = 100000ULL;
    m.events[0] = (rx_event_t){ .data = (const uint8_t *)"AT\r\n", .len = 4, .delay_ms = 10 };
    m.event_count = 1;

    dks_at_txn_io_t io = make_io(&m);
    dks_at_profile_t p = make_profile();
    dks_at_txn_precheck_t pre = make_quiet_pre(m.now);
    dks_at_txn_result_t res;
    const char *cmds[] = { "AT+PWR=22" };

    TEST_ASSERT_EQUAL(DKS_RCT_ERR_NO_REPLY, dks_at_txn_run(&io, &p, &pre, cmds, 1, &res));
    TEST_ASSERT_FALSE(res.exit_attempted);
    TEST_ASSERT_EQUAL(DKS_RADIO_UNKNOWN, res.radio_state);
    TEST_ASSERT_TRUE(m.released);
    const char *expected_no_exit = "+++\r\nAT+PWR=22\r\n";
    TEST_ASSERT_EQUAL_UINT(strlen(expected_no_exit), m.tx_len);
    TEST_ASSERT_EQUAL_UINT8_ARRAY((const uint8_t *)expected_no_exit, m.tx_buf, strlen(expected_no_exit));

    /* Unrecognized bytes after command -> sends AT+EXIT once */
    memset(&m, 0, sizeof(m));
    m.now = 100000ULL;
    m.events[0] = (rx_event_t){ .data = (const uint8_t *)"AT\r\n", .len = 4, .delay_ms = 10 };
    m.events[1] = (rx_event_t){ .data = (const uint8_t *)"GARBAGE", .len = 7, .delay_ms = 350 };
    m.events[2] = (rx_event_t){ .data = (const uint8_t *)"EXIT\r\n", .len = 6, .delay_ms = 1100 };
    m.event_count = 3;

    io = make_io(&m);
    TEST_ASSERT_EQUAL(DKS_RCT_ERR_BAD_REPLY, dks_at_txn_run(&io, &p, &pre, cmds, 1, &res));
    TEST_ASSERT_TRUE(res.exit_attempted);
    TEST_ASSERT_TRUE(res.exit_confirmed);
    TEST_ASSERT_TRUE(m.released);
    const char *expected_with_exit = "+++\r\nAT+PWR=22\r\nAT+EXIT\r\n";
    TEST_ASSERT_EQUAL_UINT(strlen(expected_with_exit), m.tx_len);
}

static void test_txn_unplug_aborts_and_resets_ok(void)
{
    mock_io_ctx_t m;
    memset(&m, 0, sizeof(m));
    m.now = 100000ULL;
    m.events[0] = (rx_event_t){ .data = (const uint8_t *)"AT\r\n", .len = 4, .delay_ms = 10 };
    m.events[1] = (rx_event_t){ .disconnect_here = true, .delay_ms = 350 };
    m.event_count = 2;

    dks_at_txn_io_t io = make_io(&m);
    dks_at_profile_t p = make_profile();
    dks_at_txn_precheck_t pre = make_quiet_pre(m.now);
    dks_at_txn_result_t res;
    const char *cmds[] = { "AT+PWR=22" };

    TEST_ASSERT_EQUAL(DKS_RCT_ERR_USB_DISCONNECTED, dks_at_txn_run(&io, &p, &pre, cmds, 1, &res));
    TEST_ASSERT_EQUAL(DKS_RADIO_OK, res.radio_state);
    TEST_ASSERT_TRUE(m.released);
}

static void test_txn_ver_completes_on_200ms_silence(void)
{
    mock_io_ctx_t m;
    memset(&m, 0, sizeof(m));
    m.now = 100000ULL;

    /* Entry "AT\r\n", 300ms silence -> AT+VER reply without OK\r\n, then 200ms silence -> AT+EXIT */
    m.events[0] = (rx_event_t){ .data = (const uint8_t *)"AT\r\n", .len = 4, .delay_ms = 10 };
    m.events[1] = (rx_event_t){ .data = (const uint8_t *)"V1.0.2\r\n", .len = 8, .delay_ms = 350 };
    m.events[2] = (rx_event_t){ .data = (const uint8_t *)"EXIT\r\n", .len = 6, .delay_ms = 250 };
    m.event_count = 3;

    dks_at_txn_io_t io = make_io(&m);
    dks_at_profile_t p = make_profile();
    dks_at_txn_precheck_t pre = make_quiet_pre(m.now);
    dks_at_txn_result_t res;
    const char *cmds[] = { "AT+VER" };

    TEST_ASSERT_EQUAL(DKS_RCT_OK, dks_at_txn_run(&io, &p, &pre, cmds, 1, &res));
    TEST_ASSERT_EQUAL(DKS_RADIO_OK, res.radio_state);
    TEST_ASSERT_TRUE(res.exit_attempted);
    TEST_ASSERT_TRUE(res.exit_confirmed);
    TEST_ASSERT_EQUAL_UINT(1, res.results_count);
    TEST_ASSERT_TRUE(res.results[0].ok);
    TEST_ASSERT_EQUAL_STRING("AT+VER", res.results[0].cmd);
    TEST_ASSERT_EQUAL_STRING("V1.0.2\r\n", res.results[0].reply);
    TEST_ASSERT_TRUE(m.released);

    const char *expected_tx = "+++\r\nAT+VER\r\nAT+EXIT\r\n";
    TEST_ASSERT_EQUAL_UINT(strlen(expected_tx), m.tx_len);
    TEST_ASSERT_EQUAL_UINT8_ARRAY((const uint8_t *)expected_tx, m.tx_buf, strlen(expected_tx));
}

void register_at_txn_tests(void)
{
    RUN_TEST(test_txn_precheck_failures);
    RUN_TEST(test_txn_stream_mode_no_reply);
    RUN_TEST(test_txn_confirmed_split_entry_and_exit);
    RUN_TEST(test_txn_board_bytes_during_silence_rejected);
    RUN_TEST(test_txn_update_mode_detected);
    RUN_TEST(test_txn_cmd_silence_skips_exit_vs_bad_reply_sends_exit);
    RUN_TEST(test_txn_unplug_aborts_and_resets_ok);
    RUN_TEST(test_txn_ver_completes_on_200ms_silence);
}
