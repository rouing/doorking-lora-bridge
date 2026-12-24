#include "dks_session_seq.h"
#include "unity.h"
#include <stdio.h>
#include <string.h>

typedef struct {
    char log[128];
    bool acquire_ok;
    dks_session_owner_t owner;
    bool ack_ok;
    bool released;
} mock_seq_ctx_t;

static void append_log(mock_seq_ctx_t *c, const char *step)
{
    size_t used = strlen(c->log);
    if (used >= sizeof(c->log) - 1U) {
        return;
    }
    (void)snprintf(c->log + used, sizeof(c->log) - used, "%s%s", used > 0U ? "->" : "", step);
}

static bool mock_acquire(void *ctx, dks_session_owner_t *owner_out)
{
    mock_seq_ctx_t *c = (mock_seq_ctx_t *)ctx;
    append_log(c, "acquire");
    if (owner_out != NULL) {
        *owner_out = c->owner;
    }
    return c->acquire_ok;
}

static void mock_discard_rx(void *ctx) { append_log((mock_seq_ctx_t *)ctx, "discard_rx"); }

static void mock_discard_tx(void *ctx) { append_log((mock_seq_ctx_t *)ctx, "discard_tx"); }

static bool mock_send_ack_open(void *ctx)
{
    mock_seq_ctx_t *c = (mock_seq_ctx_t *)ctx;
    append_log(c, "send_ack_open");
    return c->ack_ok;
}

static void mock_release(void *ctx)
{
    mock_seq_ctx_t *c = (mock_seq_ctx_t *)ctx;
    append_log(c, "release");
    c->released = true;
}

static void test_session_open_decide_reasons(void)
{
    const char *reason = NULL;

    TEST_ASSERT_EQUAL(DKS_SESSION_OPEN_OK,
                      dks_session_open_decide(false, false, true, DKS_SESSION_OWNER_SESSION, &reason));
    TEST_ASSERT_NULL(reason);

    TEST_ASSERT_EQUAL(DKS_SESSION_OPEN_BUSY,
                      dks_session_open_decide(true, true, false, DKS_SESSION_OWNER_RCT, &reason));
    TEST_ASSERT_EQUAL_STRING("restarting", reason);

    TEST_ASSERT_EQUAL(DKS_SESSION_OPEN_BUSY,
                      dks_session_open_decide(false, true, false, DKS_SESSION_OWNER_RCT, &reason));
    TEST_ASSERT_EQUAL_STRING("radio_update_mode", reason);

    TEST_ASSERT_EQUAL(DKS_SESSION_OPEN_BUSY,
                      dks_session_open_decide(false, false, false, DKS_SESSION_OWNER_RCT, &reason));
    TEST_ASSERT_EQUAL_STRING("radio_command", reason);

    TEST_ASSERT_EQUAL(DKS_SESSION_OPEN_BUSY,
                      dks_session_open_decide(false, false, false, DKS_SESSION_OWNER_NONE, &reason));
    TEST_ASSERT_EQUAL_STRING("busy", reason);

    TEST_ASSERT_EQUAL(DKS_SESSION_OPEN_BUSY,
                      dks_session_open_decide(false, false, false, DKS_SESSION_OWNER_SESSION, &reason));
    TEST_ASSERT_EQUAL_STRING("busy", reason);
}

static void test_session_open_exec_order(void)
{
    mock_seq_ctx_t ctx;
    memset(&ctx, 0, sizeof(ctx));
    ctx.acquire_ok = true;
    ctx.owner = DKS_SESSION_OWNER_NONE;
    ctx.ack_ok = true;

    dks_session_open_params_t p = {
        .ctx = &ctx,
        .restart_pending = false,
        .update_mode_marked = false,
        .acquire_session = mock_acquire,
        .discard_rx = mock_discard_rx,
        .discard_tx = mock_discard_tx,
        .send_ack_open = mock_send_ack_open,
        .release_owner = mock_release,
    };

    const char *reason = "initial";
    TEST_ASSERT_EQUAL(DKS_SESSION_OPEN_OK, dks_session_open_exec(&p, &reason));
    TEST_ASSERT_NULL(reason);
    TEST_ASSERT_EQUAL_STRING("acquire->discard_rx->discard_tx->send_ack_open", ctx.log);
    TEST_ASSERT_FALSE(ctx.released);
}

static void test_session_open_exec_ack_fail_releases(void)
{
    mock_seq_ctx_t ctx;
    memset(&ctx, 0, sizeof(ctx));
    ctx.acquire_ok = true;
    ctx.ack_ok = false;

    dks_session_open_params_t p = {
        .ctx = &ctx,
        .acquire_session = mock_acquire,
        .discard_rx = mock_discard_rx,
        .discard_tx = mock_discard_tx,
        .send_ack_open = mock_send_ack_open,
        .release_owner = mock_release,
    };

    const char *reason = NULL;
    TEST_ASSERT_EQUAL(DKS_SESSION_OPEN_ACK_FAILED, dks_session_open_exec(&p, &reason));
    TEST_ASSERT_EQUAL_STRING("acquire->discard_rx->discard_tx->send_ack_open->release", ctx.log);
    TEST_ASSERT_TRUE(ctx.released);
}

static void test_session_open_exec_refusals_do_not_discard(void)
{
    mock_seq_ctx_t ctx;
    memset(&ctx, 0, sizeof(ctx));
    ctx.acquire_ok = false;
    ctx.owner = DKS_SESSION_OWNER_RCT;

    dks_session_open_params_t p = {
        .ctx = &ctx,
        .restart_pending = true,
        .acquire_session = mock_acquire,
        .discard_rx = mock_discard_rx,
        .discard_tx = mock_discard_tx,
        .send_ack_open = mock_send_ack_open,
        .release_owner = mock_release,
    };

    const char *reason = NULL;
    TEST_ASSERT_EQUAL(DKS_SESSION_OPEN_BUSY, dks_session_open_exec(&p, &reason));
    TEST_ASSERT_EQUAL_STRING("restarting", reason);
    TEST_ASSERT_EQUAL_STRING("", ctx.log);

    p.restart_pending = false;
    p.update_mode_marked = true;
    TEST_ASSERT_EQUAL(DKS_SESSION_OPEN_BUSY, dks_session_open_exec(&p, &reason));
    TEST_ASSERT_EQUAL_STRING("radio_update_mode", reason);
    TEST_ASSERT_EQUAL_STRING("", ctx.log);

    p.update_mode_marked = false;
    TEST_ASSERT_EQUAL(DKS_SESSION_OPEN_BUSY, dks_session_open_exec(&p, &reason));
    TEST_ASSERT_EQUAL_STRING("radio_command", reason);
    TEST_ASSERT_EQUAL_STRING("acquire", ctx.log);
}

void register_session_seq_tests(void)
{
    RUN_TEST(test_session_open_decide_reasons);
    RUN_TEST(test_session_open_exec_order);
    RUN_TEST(test_session_open_exec_ack_fail_releases);
    RUN_TEST(test_session_open_exec_refusals_do_not_discard);
}
