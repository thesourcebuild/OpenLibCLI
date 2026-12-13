/**
 * @file test_cli_transport_telnet.c
 * @brief Tests of OpenLibCLI's Telnet transport (libs/cli_transport_telnet) on a fake
 *        connection: OpenLibCLI's settings on OpenTelnet's server, the decoded input, the
 *        output and the window width (NAWS).
 *
 * Self-contained test harness — no external framework required.
 *
 * Every case of 0.8.0's tests/test_cli_telnet.c is here under its name, with 0.8.0's bytes,
 * except the replies 0.9.0 changed: the offer has no DONT LINEMODE, DO TIMING-MARK and
 * DO STATUS are answered with WILL, and the client's WILL SGA with DO. The fake connection
 * gives the transport the client's bytes in pieces of a chosen size (down to one byte per
 * read, so every sequence is split across reads), records what it sends, and can fail a
 * send or report the connection gone. OpenTelnet's own tests cover its protocol in full.
 *
 * SPDX-License-Identifier: MIT
 */

#include <stdio.h>
#include <string.h>

#include "cli.h"
#include "cli_transport_telnet.h"

/*=======================================================================================
 * Test Harness Macros
 *=======================================================================================*/

static int s_tests_run = 0;
static int s_tests_fail = 0;
static int s_asserts = 0;
static const char *s_cur_test = NULL;

#define TEST_START(name)                                                                           \
  do {                                                                                             \
    s_cur_test = name;                                                                             \
    s_tests_run++;                                                                                 \
  } while (0)
#define TEST_END()                                                                                 \
  do {                                                                                             \
    s_cur_test = NULL;                                                                             \
  } while (0)

#define ASSERT(cond)                                                                               \
  do {                                                                                             \
    s_asserts++;                                                                                   \
    if (!(cond)) {                                                                                 \
      fprintf(stderr, "  FAIL [%s] line %d: %s\n", s_cur_test ? s_cur_test : "?", (int)__LINE__,   \
              #cond);                                                                              \
      s_tests_fail++;                                                                              \
    }                                                                                              \
  } while (0)

/* Each side is evaluated once: it may be a call with side effects (decode(), sent()). */
#define ASSERT_EQ(a, b)                                                                            \
  do {                                                                                             \
    long long assert_got_ = (long long)(a);                                                        \
    long long assert_want_ = (long long)(b);                                                       \
    s_asserts++;                                                                                   \
    if (assert_got_ != assert_want_) {                                                             \
      fprintf(stderr, "  FAIL [%s] line %d: %s: expected %lld, got %lld\n",                        \
              s_cur_test ? s_cur_test : "?", (int)__LINE__, #a, assert_want_, assert_got_);        \
      s_tests_fail++;                                                                              \
    }                                                                                              \
  } while (0)

/** Assert that @p len bytes at @p got are the bytes of the array @p want. */
#define ASSERT_BYTES(got, len, want)                                                               \
  assert_bytes((got), (len), (want), sizeof(want), (int)__LINE__)

#define RUN_SUITE(suite)                                                                           \
  do {                                                                                             \
    int before = s_tests_fail;                                                                     \
    suite();                                                                                       \
    int failed = s_tests_fail - before;                                                            \
    printf("  %s: %s\n", failed ? "FAIL" : "PASS", #suite);                                        \
  } while (0)

static void assert_bytes(const uint8_t *got, int len, const uint8_t *want, size_t want_len,
                         int line) {
  s_asserts++;
  if (len < 0 || (size_t)len != want_len || memcmp(got, want, want_len) != 0) {
    fprintf(stderr, "  FAIL [%s] line %d: expected %u bytes:", s_cur_test ? s_cur_test : "?",
            line, (unsigned)want_len);
    for (size_t i = 0; i < want_len; i++) {
      fprintf(stderr, " %02X", want[i]);
    }
    fprintf(stderr, "; got %d:", len);
    for (int i = 0; i < len; i++) {
      fprintf(stderr, " %02X", got[i]);
    }
    fprintf(stderr, "\n");
    s_tests_fail++;
  }
}

/*=======================================================================================
 * Telnet Bytes
 *=======================================================================================*/

#define IAC  255
#define DONT 254
#define DO   253
#define WONT 252
#define WILL 251
#define SB   250
#define GA   249
#define EL   248
#define EC   247
#define AYT  246
#define NOP  241
#define SE   240

#define OPT_ECHO     1
#define OPT_SGA      3
#define OPT_STATUS   5
#define OPT_TM       6
#define OPT_TTYPE    24
#define OPT_NAWS     31
#define OPT_LINEMODE 34

/** What the server sends first (otelnet_server_negotiate()). */
static const uint8_t k_negotiation[] = {IAC, WILL, OPT_ECHO, IAC, WILL, OPT_SGA,
                                        IAC, DO,   OPT_NAWS};

/** The client's answers to it: everything accepted. */
static const uint8_t k_answers[] = {IAC, DO, OPT_ECHO, IAC, DO, OPT_SGA, IAC, WILL, OPT_NAWS};

#define BUF_SIZE 2048

/*=======================================================================================
 * Fake Connection
 *=======================================================================================*/

typedef struct {
  uint8_t in[BUF_SIZE]; /* what the client has sent, not yet taken */
  size_t in_len;
  size_t in_pos;
  size_t chunk;         /* most bytes one recv() returns */
  bool gone;            /* recv() reports the connection gone once the input is taken */
  bool send_fails;
  uint8_t out[BUF_SIZE]; /* what the transport has sent */
  size_t out_len;
  int flushes;
} fake_t;

static fake_t s_fake;
static cli_transport_telnet_t s_telnet;
static cli_transport_struct_t s_tp;

static int32_t fake_recv(void *ctx, uint8_t *buf, size_t max) {
  fake_t *f = (fake_t *)ctx;
  int32_t result = 0;
  size_t n = f->in_len - f->in_pos;

  if (n > 0U) {
    if (n > max) {
      n = max;
    }
    if (n > f->chunk) {
      n = f->chunk;
    }
    memcpy(buf, &f->in[f->in_pos], n);
    f->in_pos += n;
    result = (int32_t)n;
  } else if (f->gone) {
    result = -1;
  } else {
    /* Nothing sent. */
  }
  return result;
}

static int32_t fake_send(void *ctx, const uint8_t *buf, size_t len) {
  fake_t *f = (fake_t *)ctx;
  int32_t result = -1;

  if (!f->send_fails && f->out_len + len <= sizeof(f->out)) {
    memcpy(&f->out[f->out_len], buf, len);
    f->out_len += len;
    result = (int32_t)len;
  }
  return result;
}

static int32_t fake_flush(void *ctx) {
  fake_t *f = (fake_t *)ctx;

  f->flushes++;
  return 0;
}

/** A new connection whose reads return at most @p chunk bytes; @p flush gives the I/O a
 *  flush. With @p negotiate, the offer is sent and checked. */
static void open_with(size_t chunk, bool flush, bool negotiate) {
  otelnet_io_t io;

  memset(&s_fake, 0, sizeof(s_fake));
  s_fake.chunk = chunk;
  io.ctx = &s_fake;
  io.recv = fake_recv;
  io.send = fake_send;
  io.flush = flush ? fake_flush : NULL;
  ASSERT_EQ(cli_transport_telnet_init(&s_telnet, &s_tp, &io), CLI_OK);
  if (negotiate) {
    ASSERT_EQ(otelnet_server_negotiate(&s_telnet.srv), OTELNET_OK);
    ASSERT_BYTES(s_fake.out, (int)s_fake.out_len, k_negotiation);
    s_fake.out_len = 0U;
  }
}

static void open_connection(void) {
  open_with(BUF_SIZE, false, true);
}

/** The client sends @p raw (taken by the transport's next reads). */
static void client_send(const uint8_t *raw, size_t n) {
  ASSERT(s_fake.in_len + n <= sizeof(s_fake.in));
  memcpy(&s_fake.in[s_fake.in_len], raw, n);
  s_fake.in_len += n;
}

/** Read the decoded input as the engine does, until everything the client sent has been
 *  taken: the decoded bytes in @p out, how many, or -1 when the transport reported an
 *  error. */
static int drain(uint8_t *out) {
  int len = 0;
  cli_transport_ret_t rc = s_tp.available(s_tp.ctx);

  while (rc > 0 || (rc == 0 && otelnet_pending(&s_telnet.srv.t)) ||
         (rc == 0 && s_fake.in_pos < s_fake.in_len)) {
    if (rc > 0) {
      cli_transport_ret_t b = s_tp.read(s_tp.ctx);
      ASSERT(b >= 0);
      if (len < BUF_SIZE) {
        out[len] = (uint8_t)b;
        len++;
      }
    }
    rc = s_tp.available(s_tp.ctx);
  }
  return (rc < 0) ? -1 : len;
}

static int decode(const uint8_t *raw, size_t n, uint8_t *out) {
  client_send(raw, n);
  return drain(out);
}

/** What the transport has sent since the last call, in @p out. */
static int sent(uint8_t *out) {
  int len = (int)s_fake.out_len;

  memcpy(out, s_fake.out, s_fake.out_len);
  s_fake.out_len = 0U;
  return len;
}

/** NAWS subnegotiation for a window @p width wide (0xFF bytes of the size escaped). */
static size_t naws(uint16_t width, uint8_t *out) {
  const uint8_t size[4] = {(uint8_t)(width >> 8), (uint8_t)(width & 0xFFU), 0U, 40U};
  size_t len = 0;

  out[len++] = IAC;
  out[len++] = SB;
  out[len++] = OPT_NAWS;
  for (int i = 0; i < 4; i++) {
    out[len++] = size[i];
    if (size[i] == IAC) {
      out[len++] = IAC;
    }
  }
  out[len++] = IAC;
  out[len++] = SE;
  return len;
}

/** The client agrees to report its window size (the answer to our DO NAWS). */
static void client_will_naws(void) {
  static const uint8_t will_naws[] = {IAC, WILL, OPT_NAWS};
  uint8_t out[BUF_SIZE];

  ASSERT_EQ(decode(will_naws, sizeof(will_naws), out), 0);
}

/* A session for the window width (the engine's own). */
static cli_struct_t s_cli;
static cli_cmd_struct_t s_pool[16];

static void session_open(void) {
  cli_init(&s_cli, "host", &s_tp, NULL, s_pool, 16);
}

/*=======================================================================================
 * Negotiation
 *=======================================================================================*/

static void test_answers_to_its_requests_are_not_acknowledged(void) {
  uint8_t out[BUF_SIZE];

  TEST_START("answers_to_its_requests_are_not_acknowledged");
  open_connection();
  ASSERT_EQ(decode(k_answers, sizeof(k_answers), out), 0);
  ASSERT_EQ(sent(out), 0);
  TEST_END();
}

static void test_option_change_is_confirmed_once(void) {
  static const uint8_t turn_off[] = {IAC,  DONT, OPT_ECHO, IAC, DONT,
                                     OPT_ECHO, IAC, WONT, OPT_NAWS};
  static const uint8_t turned_off[] = {IAC, WONT, OPT_ECHO, IAC, DONT, OPT_NAWS};
  static const uint8_t turn_on[] = {IAC, DO, OPT_ECHO, IAC, DO, OPT_ECHO};
  static const uint8_t turned_on[] = {IAC, WILL, OPT_ECHO};
  uint8_t out[BUF_SIZE];

  TEST_START("option_change_is_confirmed_once");
  open_connection();
  (void)decode(k_answers, sizeof(k_answers), out);
  (void)decode(turn_off, sizeof(turn_off), out);
  ASSERT_BYTES(out, sent(out), turned_off);
  (void)decode(turn_on, sizeof(turn_on), out);
  ASSERT_BYTES(out, sent(out), turned_on);
  TEST_END();
}

static void test_refusal_of_its_request_is_not_acknowledged(void) {
  static const uint8_t refusals[] = {IAC, DONT, OPT_ECHO, IAC, WONT, OPT_NAWS};
  static const uint8_t asked_later[] = {IAC, DO, OPT_ECHO};
  static const uint8_t agreed[] = {IAC, WILL, OPT_ECHO};
  uint8_t out[BUF_SIZE];

  TEST_START("refusal_of_its_request_is_not_acknowledged");
  open_connection();
  (void)decode(refusals, sizeof(refusals), out);
  ASSERT_EQ(sent(out), 0);
  (void)decode(asked_later, sizeof(asked_later), out); /* asked for later: a change */
  ASSERT_BYTES(out, sent(out), agreed);
  TEST_END();
}

static void test_other_options_stay_disabled(void) {
  static const uint8_t requests[] = {IAC, DO,   OPT_TTYPE, IAC, DONT, OPT_TTYPE, IAC,
                                     WILL, OPT_TTYPE, IAC, WONT, OPT_TTYPE, IAC, WILL,
                                     OPT_LINEMODE};
  static const uint8_t refused[] = {IAC,  WONT, OPT_TTYPE, IAC, DONT,
                                    OPT_TTYPE, IAC, DONT, OPT_LINEMODE};
  uint8_t out[BUF_SIZE];

  TEST_START("other_options_stay_disabled");
  open_connection();
  (void)decode(requests, sizeof(requests), out);
  ASSERT_BYTES(out, sent(out), refused);
  TEST_END();
}

static void test_offer_send_failure_leaves_nothing_pending(void) {
  static const uint8_t asks[] = {IAC, DO, OPT_ECHO};
  static const uint8_t agreed[] = {IAC, WILL, OPT_ECHO};
  uint8_t out[BUF_SIZE];

  TEST_START("offer_send_failure_leaves_nothing_pending");
  open_with(BUF_SIZE, false, false);
  s_fake.send_fails = true;
  ASSERT_EQ(otelnet_server_negotiate(&s_telnet.srv), OTELNET_ERR);
  s_fake.send_fails = false;
  /* Nothing was requested, so the client's DO ECHO is a request of its own: confirmed. */
  (void)decode(asks, sizeof(asks), out);
  ASSERT_BYTES(out, sent(out), agreed);
  TEST_END();
}

/* The replies 0.9.0 changed: WILL for DO TIMING-MARK and DO STATUS, DO for WILL SGA. */
static void test_changed_replies(void) {
  static const uint8_t requests[] = {IAC, DO, OPT_TM, IAC, DO, OPT_STATUS, IAC, WILL, OPT_SGA};
  static const uint8_t agreed[] = {IAC, WILL, OPT_TM, IAC, WILL, OPT_STATUS, IAC, DO, OPT_SGA};
  static const uint8_t status_send[] = {IAC, SB, OPT_STATUS, 1, IAC, SE};
  /* STATUS IS: our ECHO, SGA and STATUS, the client's SGA and NAWS (RFC 859). */
  static const uint8_t status_is[] = {IAC, SB,       OPT_STATUS, 0,   WILL,       OPT_ECHO,
                                      WILL, OPT_SGA, DO,         OPT_SGA, DO,     OPT_NAWS,
                                      WILL, OPT_STATUS, IAC,     SE};
  uint8_t out[BUF_SIZE];

  TEST_START("changed_replies");
  open_connection();
  (void)decode(k_answers, sizeof(k_answers), out);
  (void)decode(requests, sizeof(requests), out);
  ASSERT_BYTES(out, sent(out), agreed);
  (void)decode(status_send, sizeof(status_send), out);
  ASSERT_BYTES(out, sent(out), status_is);
  TEST_END();
}

static void test_no_ga_is_sent(void) {
  static const uint8_t refuses_sga[] = {IAC, DO, OPT_ECHO, IAC, DONT, OPT_SGA, IAC, WILL,
                                        OPT_NAWS, 'a', '\r', '\n'};
  static const uint8_t line[] = {'o', 'k', '\r', '\n', '>', ' '};
  uint8_t out[BUF_SIZE];
  int len;
  bool ga = false;

  TEST_START("no_ga_is_sent");
  open_connection();
  (void)decode(refuses_sga, sizeof(refuses_sga), out);
  ASSERT_EQ(s_tp.write(s_tp.ctx, line, (cli_transport_buflen_t)sizeof(line)),
            (cli_transport_ret_t)sizeof(line));
  len = sent(out);
  for (int i = 0; i + 1 < len; i++) {
    ga = ga || (out[i] == IAC && out[i + 1] == GA);
  }
  ASSERT(!ga); /* not even to a client that refused SGA */
  TEST_END();
}

static void test_transport_kind(void) {
  TEST_START("transport_kind");
  open_connection();
  ASSERT_EQ(s_tp.kind, CLI_TRANSPORT_TELNET);
  session_open();
  ASSERT_EQ(cli_get_transport_kind(&s_cli), CLI_TRANSPORT_TELNET);
  cli_done(&s_cli);
  TEST_END();
}

/*=======================================================================================
 * Input
 *=======================================================================================*/

static void test_data_bytes(void) {
  static const uint8_t raw[] = {'a', 'b', IAC, IAC, 'c', 0,   'd', 0x1B, '[',
                                'A', 0x1B, '[', '3', '~'};
  static const uint8_t data[] = {'a', 'b', 0xFF, 'c', 'd', 0x1B, '[', 'A', 0x1B, '[', '3', '~'};
  uint8_t out[BUF_SIZE];

  TEST_START("data_bytes");
  open_connection();
  ASSERT_BYTES(out, decode(raw, sizeof(raw), out), data);
  TEST_END();
}

static void test_editing_commands(void) {
  static const uint8_t raw[] = {'x', IAC, EC, IAC, EL, IAC, NOP, IAC, AYT, 'y'};
  static const uint8_t data[] = {'x', 0x08, 0x15, 'y'};
  static const uint8_t bell[] = {0x07}; /* the answer to "are you there" */
  uint8_t out[BUF_SIZE];

  TEST_START("editing_commands");
  open_connection();
  ASSERT_BYTES(out, decode(raw, sizeof(raw), out), data);
  ASSERT_BYTES(out, sent(out), bell);
  TEST_END();
}

static void test_unterminated_subnegotiation_is_given_up(void) {
  static const uint8_t data[] = {'z', 'z', 'z', 'z', 'z', 'z', 'q'};
  uint8_t raw[3 + 70 + 1];
  uint8_t out[BUF_SIZE];

  TEST_START("unterminated_subnegotiation_is_given_up");
  raw[0] = IAC;
  raw[1] = SB;
  raw[2] = OPT_TTYPE;
  memset(&raw[3], 'z', 70);
  raw[73] = 'q';
  open_connection();
  /* The option and 63 bytes fit in the limit (64): the 64th byte ends the block. */
  ASSERT_BYTES(out, decode(raw, sizeof(raw), out), data);
  TEST_END();
}

static void test_command_inside_subnegotiation_ends_it(void) {
  static const uint8_t raw[] = {IAC, SB, OPT_TTYPE, 0, IAC, EC, 'q'};
  static const uint8_t data[] = {0x08, 'q'};
  uint8_t out[BUF_SIZE];

  TEST_START("command_inside_subnegotiation_ends_it");
  open_connection();
  ASSERT_BYTES(out, decode(raw, sizeof(raw), out), data);
  TEST_END();
}

static void test_request_inside_subnegotiation_ends_it(void) {
  static const uint8_t raw[] = {IAC, SB, OPT_TTYPE, 0, IAC, WILL, OPT_TTYPE, 'q'};
  static const uint8_t data[] = {'q'};
  static const uint8_t refused[] = {IAC, DONT, OPT_TTYPE};
  uint8_t out[BUF_SIZE];

  TEST_START("request_inside_subnegotiation_ends_it");
  open_connection();
  ASSERT_BYTES(out, decode(raw, sizeof(raw), out), data);
  ASSERT_BYTES(out, sent(out), refused);
  TEST_END();
}

static void test_sequences_split_across_reads(void) {
  static const uint8_t raw[] = {'a', IAC, EC, IAC, DO, OPT_TTYPE, IAC, IAC, 'b'};
  static const uint8_t data[] = {'a', 0x08, 0xFF, 'b'};
  static const uint8_t refused[] = {IAC, WONT, OPT_TTYPE};
  uint8_t window[16];
  uint8_t out[BUF_SIZE];

  TEST_START("sequences_split_across_reads");
  open_with(1U, false, true); /* one byte per read: every sequence is split */
  ASSERT_BYTES(out, decode(raw, sizeof(raw), out), data);
  ASSERT_BYTES(out, sent(out), refused);
  session_open();
  cli_transport_telnet_set_session(&s_telnet, &s_cli);
  client_will_naws();
  ASSERT_EQ(decode(window, naws(0x1FFU, window), out), 0);
  ASSERT_EQ(cli_get_terminal_width(&s_cli), 0x1FF);
  cli_done(&s_cli);
  TEST_END();
}

static void test_full_buffer_is_decoded_in_place(void) {
  uint8_t raw[CLI_TELNET_RX_SIZE + 10U];
  uint8_t out[BUF_SIZE];
  int len;
  bool in_order = true;

  TEST_START("full_buffer_is_decoded_in_place");
  for (size_t i = 0; i < sizeof(raw); i++) {
    raw[i] = (uint8_t)('A' + (i % 26U));
  }
  open_connection(); /* reads as large as the transport asks for: one full buffer, then more */
  len = decode(raw, sizeof(raw), out);
  ASSERT_EQ(len, (int)sizeof(raw));
  for (int i = 0; i < len && i < (int)sizeof(raw); i++) {
    in_order = in_order && (out[i] == raw[i]);
  }
  ASSERT(in_order);
  TEST_END();
}

static void test_connection_gone_ends_the_input(void) {
  static const uint8_t raw[] = {'a'};
  uint8_t out[BUF_SIZE];

  TEST_START("connection_gone_ends_the_input");
  open_connection();
  s_fake.gone = true; /* what the client sent is still read, then the end is reported */
  ASSERT_EQ(decode(raw, sizeof(raw), out), -1);
  ASSERT_EQ(out[0], 'a');
  ASSERT(s_tp.available(s_tp.ctx) < 0);
  TEST_END();
}

/*=======================================================================================
 * Output
 *=======================================================================================*/

static void test_output_escapes_iac(void) {
  static const uint8_t data[] = {'a', 0xFF, 'b'};
  static const uint8_t escaped[] = {'a', IAC, IAC, 'b'};
  uint8_t out[BUF_SIZE];

  TEST_START("output_escapes_iac");
  open_connection();
  ASSERT_EQ(s_tp.write(s_tp.ctx, data, (cli_transport_buflen_t)sizeof(data)),
            (cli_transport_ret_t)sizeof(data));
  ASSERT_BYTES(out, sent(out), escaped);
  TEST_END();
}

static void test_bare_cr_is_sent_as_cr_nul(void) {
  static const uint8_t data[] = {'a', '\r', 'b', '\r', '\r', '\n', 0xFF, '\r'};
  static const uint8_t wire[] = {'a', '\r', 0, 'b', '\r', 0, '\r', '\n', IAC, IAC, '\r', 0};
  uint8_t out[BUF_SIZE];

  TEST_START("bare_cr_is_sent_as_cr_nul");
  open_connection();
  /* A CR that no LF follows in the same write is CR NUL (RFC 854); CR LF stays as it is. */
  ASSERT_EQ(s_tp.write(s_tp.ctx, data, (cli_transport_buflen_t)sizeof(data)),
            (cli_transport_ret_t)sizeof(data));
  ASSERT_BYTES(out, sent(out), wire);
  TEST_END();
}

static void test_send_failure_is_reported(void) {
  static const uint8_t data[] = {'a', 0xFF, 'b'};

  TEST_START("send_failure_is_reported");
  open_connection();
  s_fake.send_fails = true;
  ASSERT(s_tp.write(s_tp.ctx, data, (cli_transport_buflen_t)sizeof(data)) < 0);
  ASSERT_EQ(otelnet_send_command(&s_telnet.srv.t, OTELNET_CMD_NOP), OTELNET_ERR);
  TEST_END();
}

static void test_probe(void) {
  static const uint8_t nop[] = {IAC, NOP};
  uint8_t out[BUF_SIZE];

  TEST_START("probe");
  open_connection();
  ASSERT_EQ(otelnet_send_command(&s_telnet.srv.t, OTELNET_CMD_NOP), OTELNET_OK);
  ASSERT_BYTES(out, sent(out), nop);
  TEST_END();
}

static void test_protocol_replies_are_flushed(void) {
  static const uint8_t raw[] = {IAC, DO, OPT_TTYPE, IAC, AYT};
  static const uint8_t data[] = {'d'};
  uint8_t out[BUF_SIZE];

  TEST_START("protocol_replies_are_flushed");
  open_with(BUF_SIZE, true, true);
  ASSERT_EQ(s_fake.flushes, 1); /* the offer */
  (void)decode(raw, sizeof(raw), out);
  ASSERT_EQ(s_fake.flushes, 3); /* the refusal and the bell */
  ASSERT_EQ(otelnet_send_command(&s_telnet.srv.t, OTELNET_CMD_NOP), OTELNET_OK);
  ASSERT_EQ(s_fake.flushes, 4);
  /* The session's output is pushed out by the engine's flush call, not by each write. */
  ASSERT_EQ(s_tp.write(s_tp.ctx, data, (cli_transport_buflen_t)sizeof(data)), 1);
  ASSERT_EQ(s_fake.flushes, 4);
  ASSERT_EQ(s_tp.flush(s_tp.ctx), 0);
  ASSERT_EQ(s_fake.flushes, 5);
  TEST_END();
}

/*=======================================================================================
 * Window Width (NAWS)
 *=======================================================================================*/

static void test_width_reaches_the_session(void) {
  uint8_t raw[16];
  uint8_t out[BUF_SIZE];

  TEST_START("width_reaches_the_session");
  open_connection();
  session_open();
  cli_transport_telnet_set_session(&s_telnet, &s_cli);
  client_will_naws();
  ASSERT_EQ(decode(raw, naws(100U, raw), out), 0);
  ASSERT_EQ(cli_get_terminal_width(&s_cli), 100);
  ASSERT_EQ(decode(raw, naws(0x1FFU, raw), out), 0); /* an escaped 0xFF in the size */
  ASSERT_EQ(cli_get_terminal_width(&s_cli), 0x1FF);
  ASSERT_EQ(decode(raw, naws(0U, raw), out), 0); /* unknown: not used */
  ASSERT_EQ(cli_get_terminal_width(&s_cli), 0x1FF);
  cli_done(&s_cli);
  TEST_END();
}

static void test_width_follows_the_input_sent_before_it(void) {
  uint8_t raw[16];
  size_t len;

  TEST_START("width_follows_the_input_sent_before_it");
  open_connection();
  session_open();
  cli_transport_telnet_set_session(&s_telnet, &s_cli);
  client_will_naws();
  raw[0] = 'x';
  len = 1U + naws(90U, &raw[1]);
  client_send(raw, len);
  ASSERT_EQ(s_tp.available(s_tp.ctx), 1);
  ASSERT(otelnet_pending(&s_telnet.srv.t));
  ASSERT_EQ(cli_get_terminal_width(&s_cli), 0); /* "x" is not read yet */
  ASSERT_EQ(s_tp.read(s_tp.ctx), 'x');
  ASSERT(otelnet_pending(&s_telnet.srv.t)); /* the width still waits for the next call */
  ASSERT_EQ(s_tp.available(s_tp.ctx), 0);
  ASSERT_EQ(cli_get_terminal_width(&s_cli), 90);
  ASSERT(!otelnet_pending(&s_telnet.srv.t));
  cli_done(&s_cli);
  TEST_END();
}

static void test_width_ignored_while_the_option_is_off(void) {
  static const uint8_t wont_naws[] = {IAC, WONT, OPT_NAWS};
  static const uint8_t confirmed[] = {IAC, DONT, OPT_NAWS};
  uint8_t raw[16];
  uint8_t out[BUF_SIZE];

  TEST_START("width_ignored_while_the_option_is_off");
  open_connection();
  session_open();
  cli_transport_telnet_set_session(&s_telnet, &s_cli);
  ASSERT_EQ(decode(raw, naws(100U, raw), out), 0); /* before the client agreed to NAWS */
  ASSERT_EQ(cli_get_terminal_width(&s_cli), 0);
  client_will_naws();
  ASSERT_EQ(decode(raw, naws(100U, raw), out), 0);
  ASSERT_EQ(cli_get_terminal_width(&s_cli), 100);
  ASSERT_EQ(decode(wont_naws, sizeof(wont_naws), out), 0); /* the client turns it off */
  ASSERT_BYTES(out, sent(out), confirmed);
  ASSERT_EQ(decode(raw, naws(120U, raw), out), 0);
  ASSERT_EQ(cli_get_terminal_width(&s_cli), 100);
  cli_done(&s_cli);
  TEST_END();
}

static void test_width_known_before_the_session_is_applied(void) {
  uint8_t raw[16];
  uint8_t out[BUF_SIZE];

  TEST_START("width_known_before_the_session_is_applied");
  open_connection();
  client_will_naws();
  ASSERT_EQ(decode(raw, naws(120U, raw), out), 0);
  session_open();
  cli_transport_telnet_set_session(&s_telnet, &s_cli);
  ASSERT_EQ(cli_get_terminal_width(&s_cli), 120);
  cli_done(&s_cli);
  TEST_END();
}

static void test_resizes_in_one_read_apply_the_last(void) {
  uint8_t raw[48];
  uint8_t out[BUF_SIZE];
  size_t len;

  TEST_START("resizes_in_one_read_apply_the_last");
  open_connection();
  session_open();
  cli_transport_telnet_set_session(&s_telnet, &s_cli);
  client_will_naws();
  len = naws(100U, raw);
  len += naws(110U, &raw[len]);
  len += naws(120U, &raw[len]);
  ASSERT_EQ(decode(raw, len, out), 0);
  ASSERT_EQ(cli_get_terminal_width(&s_cli), 120);
  cli_done(&s_cli);
  TEST_END();
}

/*=======================================================================================
 * Random Input
 *=======================================================================================*/

/** Next value of a fixed-seed generator (numerical recipes LCG): the same run each time. */
static uint32_t s_rand = 12345U;
static uint32_t next_rand(void) {
  s_rand = s_rand * 1664525U + 1013904223U;
  return s_rand >> 8;
}

/** A random byte, often a Telnet command or option so that every state is visited. */
static uint8_t random_byte(void) {
  uint32_t r = next_rand();
  uint8_t byte;

  switch (r % 8U) {
  case 0U:
    byte = IAC;
    break;
  case 1U:
    byte = (uint8_t)(SE + (next_rand() % 16U)); /* SE .. IAC */
    break;
  case 2U:
    byte = (uint8_t)(next_rand() % 40U); /* options, NUL, control characters */
    break;
  default:
    byte = (uint8_t)next_rand();
    break;
  }
  return byte;
}

static void test_random_streams(void) {
  uint8_t raw[600];
  size_t total_raw = 0U;
  size_t total_decoded = 0U;

  TEST_START("random_streams");
  for (int round = 0; round < 400; round++) {
    size_t len = next_rand() % sizeof(raw);
    size_t chunk = 1U + (next_rand() % (CLI_TELNET_RX_SIZE + 20U));
    cli_transport_ret_t rc;

    open_with(chunk, (round % 2) == 0, (round % 3) != 0);
    for (size_t i = 0; i < len; i++) {
      raw[i] = random_byte();
    }
    client_send(raw, len);
    rc = s_tp.available(s_tp.ctx);
    while (rc > 0 || (rc == 0 && (otelnet_pending(&s_telnet.srv.t) ||
                                  s_fake.in_pos < s_fake.in_len))) {
      if (rc > 0) {
        ASSERT(s_tp.read(s_tp.ctx) >= 0);
        total_decoded++;
      }
      s_fake.out_len = 0U; /* the transport's replies are not checked here */
      rc = s_tp.available(s_tp.ctx);
    }
    ASSERT(rc >= 0);
    total_raw += len;
  }
  ASSERT(total_decoded <= total_raw); /* each raw byte gives at most one decoded byte */
  TEST_END();
}

/*=======================================================================================
 * Main
 *=======================================================================================*/

int main(void) {
  printf("\n--- negotiation ---\n");
  RUN_SUITE(test_answers_to_its_requests_are_not_acknowledged);
  RUN_SUITE(test_option_change_is_confirmed_once);
  RUN_SUITE(test_refusal_of_its_request_is_not_acknowledged);
  RUN_SUITE(test_other_options_stay_disabled);
  RUN_SUITE(test_offer_send_failure_leaves_nothing_pending);
  RUN_SUITE(test_changed_replies);
  RUN_SUITE(test_no_ga_is_sent);
  RUN_SUITE(test_transport_kind);

  printf("\n--- input ---\n");
  RUN_SUITE(test_data_bytes);
  RUN_SUITE(test_editing_commands);
  RUN_SUITE(test_unterminated_subnegotiation_is_given_up);
  RUN_SUITE(test_command_inside_subnegotiation_ends_it);
  RUN_SUITE(test_request_inside_subnegotiation_ends_it);
  RUN_SUITE(test_sequences_split_across_reads);
  RUN_SUITE(test_full_buffer_is_decoded_in_place);
  RUN_SUITE(test_connection_gone_ends_the_input);

  printf("\n--- output ---\n");
  RUN_SUITE(test_output_escapes_iac);
  RUN_SUITE(test_bare_cr_is_sent_as_cr_nul);
  RUN_SUITE(test_send_failure_is_reported);
  RUN_SUITE(test_probe);
  RUN_SUITE(test_protocol_replies_are_flushed);

  printf("\n--- window width ---\n");
  RUN_SUITE(test_width_reaches_the_session);
  RUN_SUITE(test_width_follows_the_input_sent_before_it);
  RUN_SUITE(test_width_ignored_while_the_option_is_off);
  RUN_SUITE(test_width_known_before_the_session_is_applied);
  RUN_SUITE(test_resizes_in_one_read_apply_the_last);

  printf("\n--- random input ---\n");
  RUN_SUITE(test_random_streams);

  printf("\n=== Results: %d tests, %d asserts, %d failures ===\n", s_tests_run, s_asserts,
         s_tests_fail);
  return (s_tests_fail == 0) ? 0 : 1;
}
