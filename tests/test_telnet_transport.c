/**
 * @file test_telnet_transport.c
 * @brief Tests of the desktop Telnet transport (examples/win_linux/telnet) over a loopback
 *        TCP connection: option negotiation, the decoded input and the window width (NAWS).
 *
 * Self-contained test harness — no external framework required.
 *
 * The transport serves the accepted end of the connection; the other end is a plain socket
 * of the test, which sends raw Telnet bytes and reads what the transport answers.
 *
 * SPDX-License-Identifier: MIT
 */

#include "cli_env_detect.h"
#include "cli_transport_telnet.h"

#include <stdio.h>
#include <string.h>

#if ENV_IS_WINDOWS
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
typedef SOCKET test_sock_t;
#define TEST_INVALID_SOCKET INVALID_SOCKET
#define TEST_CLOSE(s)       closesocket(s)
#else
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>
typedef int test_sock_t;
#define TEST_INVALID_SOCKET (-1)
#define TEST_CLOSE(s)       close(s)
#endif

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

#define ASSERT_EQ(a, b)                                                                            \
  do {                                                                                             \
    s_asserts++;                                                                                   \
    if ((a) != (b)) {                                                                              \
      fprintf(stderr, "  FAIL [%s] line %d: expected %lld, got %lld\n",                            \
              s_cur_test ? s_cur_test : "?", (int)__LINE__, (long long)(b), (long long)(a));       \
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
#define EL   248
#define EC   247
#define AYT  246
#define NOP  241
#define SE   240

#define OPT_ECHO     1
#define OPT_SGA      3
#define OPT_TTYPE    24
#define OPT_NAWS     31
#define OPT_LINEMODE 34

/** What the transport sends first (cli_telnet_negotiate()). */
static const uint8_t k_negotiation[] = {IAC, WILL, OPT_ECHO, IAC, WILL, OPT_SGA,
                                        IAC, DONT, OPT_LINEMODE, IAC, DO, OPT_NAWS};

#define END_BYTE 0x7F         /* data byte marking the end of what a test sent */
#define SENT_END "<end>"      /* written through the transport to mark the end of its output */
#define WAIT_MS  500U         /* one wait for input */
#define WAITS    10           /* waits before input counts as lost */
#define BUF_SIZE 512

/*=======================================================================================
 * Loopback Connection
 *=======================================================================================*/

typedef struct {
  cli_telnet_ctx_struct_t ctx;
  cli_transport_struct_t tp;
  test_sock_t client; /* the test's end */
} pair_t;

/** Receive exactly @p n bytes on the client end; false when they do not come. */
static bool client_recv(pair_t *p, uint8_t *buf, int n) {
  int got = 0;
  bool ok = true;

  while (ok && got < n) {
    int r = (int)recv(p->client, (char *)&buf[got], n - got, 0);
    if (r > 0) {
      got += r;
    } else {
      ok = false;
    }
  }
  return ok;
}

static void client_send(pair_t *p, const uint8_t *buf, int n) {
  ASSERT_EQ((int)send(p->client, (const char *)buf, n, 0), n);
}

/**
 * Connect a client to a listener on 127.0.0.1, give the accepted end to the transport, and
 * read its negotiation on the client end.
 */
static bool pair_open(pair_t *p) {
  bool ok = false;
  test_sock_t listener = socket(AF_INET, SOCK_STREAM, 0);
  struct sockaddr_in addr;
#if ENV_IS_WINDOWS
  int addr_len = (int)sizeof(addr);
  DWORD timeout = 5000U;
#else
  socklen_t addr_len = (socklen_t)sizeof(addr);
  struct timeval timeout = {5, 0};
#endif

  memset(p, 0, sizeof(*p));
  p->client = TEST_INVALID_SOCKET;
  memset(&addr, 0, sizeof(addr));
  addr.sin_family = AF_INET;
  addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
  addr.sin_port = 0; /* any free port */

  if (listener != TEST_INVALID_SOCKET &&
      bind(listener, (struct sockaddr *)&addr, sizeof(addr)) == 0 && listen(listener, 1) == 0 &&
      getsockname(listener, (struct sockaddr *)&addr, &addr_len) == 0) {
    p->client = socket(AF_INET, SOCK_STREAM, 0);
    if (p->client != TEST_INVALID_SOCKET &&
        connect(p->client, (struct sockaddr *)&addr, sizeof(addr)) == 0) {
      int32_t server = cli_telnet_accept((int32_t)listener);
      if (server >= 0) {
        uint8_t negotiation[sizeof(k_negotiation)];

        (void)setsockopt(p->client, SOL_SOCKET, SO_RCVTIMEO, (const char *)&timeout,
                         sizeof(timeout));
        cli_telnet_init(&p->ctx, &p->tp, server);
        cli_telnet_negotiate(&p->ctx);
        ok = client_recv(p, negotiation, (int)sizeof(negotiation));
        ASSERT(ok);
        ASSERT_BYTES(negotiation, ok ? (int)sizeof(negotiation) : -1, k_negotiation);
      }
    }
  }
  if (listener != TEST_INVALID_SOCKET) {
    TEST_CLOSE(listener);
  }
  ASSERT(ok);
  return ok;
}

static void pair_close(pair_t *p) {
  cli_telnet_close(p->ctx.fd);
  if (p->client != TEST_INVALID_SOCKET) {
    TEST_CLOSE(p->client);
  }
}

/** The next decoded input byte, waiting for it as a session loop does; -1 on an error or
 *  when none comes. */
static int next_byte(pair_t *p) {
  int byte = -1;
  bool done = false;

  for (int i = 0; i < WAITS && !done; i++) {
    cli_transport_ret_t avail;

    (void)cli_telnet_wait(&p->ctx, WAIT_MS);
    avail = p->tp.available(p->tp.ctx);
    if (avail < 0) {
      done = true;
    } else if (avail > 0) {
      byte = (int)p->tp.read(p->tp.ctx);
      done = true;
    } else {
      /* Nothing decoded yet: wait again. */
    }
  }
  return byte;
}

/**
 * Send @p raw from the client; return how many bytes the transport decodes from it, stored
 * in @p out (-1 when the input is lost).
 */
static int decode(pair_t *p, const uint8_t *raw, int n, uint8_t *out) {
  static const uint8_t end = END_BYTE;
  int len = 0;
  int byte;

  client_send(p, raw, n);
  client_send(p, &end, 1);
  byte = next_byte(p);
  while (byte >= 0 && byte != END_BYTE && len < BUF_SIZE) {
    out[len++] = (uint8_t)byte;
    byte = next_byte(p);
  }
  return (byte == END_BYTE) ? len : -1;
}

/** What the transport has sent the client since the last call, in @p out; -1 on an error. */
static int sent(pair_t *p, uint8_t *out) {
  const int marker_len = (int)strlen(SENT_END);
  int len = 0;
  bool done = false;

  ASSERT_EQ(p->tp.write(p->tp.ctx, (const uint8_t *)SENT_END, (cli_transport_buflen_t)marker_len),
            marker_len);
  while (!done && len < BUF_SIZE) {
    if (!client_recv(p, &out[len], 1)) {
      len = -1;
      done = true;
    } else {
      len++;
      done = (len >= marker_len && memcmp(&out[len - marker_len], SENT_END, marker_len) == 0);
    }
  }
  return (len >= marker_len) ? len - marker_len : -1;
}

/** NAWS sub-negotiation for a window @p width wide (0xFF bytes of the size escaped). */
static int naws(uint16_t width, uint8_t *out) {
  const uint8_t size[4] = {(uint8_t)(width >> 8), (uint8_t)(width & 0xFFU), 0U, 40U};
  int len = 0;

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

/*=======================================================================================
 * Negotiation
 *=======================================================================================*/

static void test_answers_to_its_requests_are_not_acknowledged(void) {
  static const uint8_t answers[] = {IAC, DO, OPT_ECHO, IAC, DO, OPT_SGA, IAC, WILL, OPT_NAWS};
  uint8_t out[BUF_SIZE];
  pair_t p;

  TEST_START("answers_to_its_requests_are_not_acknowledged");
  if (pair_open(&p)) {
    ASSERT_EQ(decode(&p, answers, (int)sizeof(answers), out), 0);
    ASSERT_EQ(sent(&p, out), 0);
    pair_close(&p);
  }
  TEST_END();
}

static void test_option_change_is_confirmed_once(void) {
  static const uint8_t answers[] = {IAC, DO, OPT_ECHO, IAC, DO, OPT_SGA, IAC, WILL, OPT_NAWS};
  static const uint8_t turn_off[] = {IAC,  DONT, OPT_ECHO, IAC, DONT,
                                     OPT_ECHO, IAC, WONT, OPT_NAWS};
  static const uint8_t turned_off[] = {IAC, WONT, OPT_ECHO, IAC, DONT, OPT_NAWS};
  static const uint8_t turn_on[] = {IAC, DO, OPT_ECHO, IAC, DO, OPT_ECHO};
  static const uint8_t turned_on[] = {IAC, WILL, OPT_ECHO};
  uint8_t out[BUF_SIZE];
  pair_t p;

  TEST_START("option_change_is_confirmed_once");
  if (pair_open(&p)) {
    (void)decode(&p, answers, (int)sizeof(answers), out);
    (void)decode(&p, turn_off, (int)sizeof(turn_off), out);
    ASSERT_BYTES(out, sent(&p, out), turned_off);
    (void)decode(&p, turn_on, (int)sizeof(turn_on), out);
    ASSERT_BYTES(out, sent(&p, out), turned_on);
    pair_close(&p);
  }
  TEST_END();
}

static void test_other_options_stay_disabled(void) {
  static const uint8_t requests[] = {IAC, DO,   OPT_TTYPE, IAC, DONT, OPT_TTYPE, IAC,
                                     WILL, OPT_TTYPE, IAC, WONT, OPT_TTYPE, IAC, WILL,
                                     OPT_LINEMODE};
  static const uint8_t refused[] = {IAC,  WONT, OPT_TTYPE, IAC, DONT,
                                    OPT_TTYPE, IAC, DONT, OPT_LINEMODE};
  uint8_t out[BUF_SIZE];
  pair_t p;

  TEST_START("other_options_stay_disabled");
  if (pair_open(&p)) {
    (void)decode(&p, requests, (int)sizeof(requests), out);
    ASSERT_BYTES(out, sent(&p, out), refused);
    pair_close(&p);
  }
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
  pair_t p;

  TEST_START("data_bytes");
  if (pair_open(&p)) {
    ASSERT_BYTES(out, decode(&p, raw, (int)sizeof(raw), out), data);
    pair_close(&p);
  }
  TEST_END();
}

static void test_editing_commands(void) {
  static const uint8_t raw[] = {'x', IAC, EC, IAC, EL, IAC, NOP, IAC, AYT, 'y'};
  static const uint8_t data[] = {'x', 0x08, 0x15, 'y'};
  static const uint8_t bell[] = {0x07}; /* the answer to "are you there" */
  uint8_t out[BUF_SIZE];
  pair_t p;

  TEST_START("editing_commands");
  if (pair_open(&p)) {
    ASSERT_BYTES(out, decode(&p, raw, (int)sizeof(raw), out), data);
    ASSERT_BYTES(out, sent(&p, out), bell);
    pair_close(&p);
  }
  TEST_END();
}

static void test_unterminated_subnegotiation_is_given_up(void) {
  static const uint8_t data[] = {'z', 'z', 'z', 'z', 'z', 'z', 'q'};
  uint8_t raw[3 + 70 + 1];
  uint8_t out[BUF_SIZE];
  pair_t p;

  TEST_START("unterminated_subnegotiation_is_given_up");
  raw[0] = IAC;
  raw[1] = SB;
  raw[2] = OPT_TTYPE;
  memset(&raw[3], 'z', 70);
  raw[73] = 'q';
  if (pair_open(&p)) {
    /* The option and 63 bytes fit in the limit (64): the 64th byte ends the block. */
    ASSERT_BYTES(out, decode(&p, raw, (int)sizeof(raw), out), data);
    pair_close(&p);
  }
  TEST_END();
}

static void test_command_inside_subnegotiation_ends_it(void) {
  static const uint8_t raw[] = {IAC, SB, OPT_TTYPE, 0, IAC, EC, 'q'};
  static const uint8_t data[] = {0x08, 'q'};
  uint8_t out[BUF_SIZE];
  pair_t p;

  TEST_START("command_inside_subnegotiation_ends_it");
  if (pair_open(&p)) {
    ASSERT_BYTES(out, decode(&p, raw, (int)sizeof(raw), out), data);
    pair_close(&p);
  }
  TEST_END();
}

static void test_request_inside_subnegotiation_ends_it(void) {
  static const uint8_t raw[] = {IAC, SB, OPT_TTYPE, 0, IAC, WILL, OPT_TTYPE, 'q'};
  static const uint8_t data[] = {'q'};
  static const uint8_t refused[] = {IAC, DONT, OPT_TTYPE};
  uint8_t out[BUF_SIZE];
  pair_t p;

  TEST_START("request_inside_subnegotiation_ends_it");
  if (pair_open(&p)) {
    ASSERT_BYTES(out, decode(&p, raw, (int)sizeof(raw), out), data);
    ASSERT_BYTES(out, sent(&p, out), refused);
    pair_close(&p);
  }
  TEST_END();
}

static void test_client_close_ends_the_input(void) {
  pair_t p;

  TEST_START("client_close_ends_the_input");
  if (pair_open(&p)) {
    TEST_CLOSE(p.client);
    p.client = TEST_INVALID_SOCKET;
    (void)cli_telnet_wait(&p.ctx, 5000U);
    ASSERT_EQ(p.tp.available(p.tp.ctx), CLI_TELNET_ERR);
    pair_close(&p);
  }
  TEST_END();
}

/*=======================================================================================
 * Output
 *=======================================================================================*/

static void test_output_escapes_iac(void) {
  static const uint8_t data[] = {'a', 0xFF, 'b'};
  static const uint8_t escaped[] = {'a', IAC, IAC, 'b'};
  uint8_t out[BUF_SIZE];
  pair_t p;

  TEST_START("output_escapes_iac");
  if (pair_open(&p)) {
    ASSERT_EQ(p.tp.write(p.tp.ctx, data, (cli_transport_buflen_t)sizeof(data)),
              (cli_transport_ret_t)sizeof(data));
    ASSERT_BYTES(out, sent(&p, out), escaped);
    pair_close(&p);
  }
  TEST_END();
}

/*=======================================================================================
 * Window Width (NAWS)
 *=======================================================================================*/

static void test_window_width(void) {
  uint8_t raw[16];
  uint8_t out[BUF_SIZE];
  pair_t p;

  TEST_START("window_width");
  if (pair_open(&p)) {
    ASSERT_EQ(decode(&p, raw, naws(100U, raw), out), 0);
    ASSERT_EQ(p.ctx.window_width, 100U);
    ASSERT_EQ(decode(&p, raw, naws(0x1FFU, raw), out), 0); /* an escaped 0xFF in the size */
    ASSERT_EQ(p.ctx.window_width, 0x1FFU);
    ASSERT_EQ(decode(&p, raw, naws(0U, raw), out), 0); /* unknown: not used */
    ASSERT_EQ(p.ctx.window_width, 0x1FFU);
    pair_close(&p);
  }
  TEST_END();
}

/*=======================================================================================
 * Main
 *=======================================================================================*/

int main(void) {
  int rc = 0;
#if ENV_IS_WINDOWS
  WSADATA wsa;

  if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) {
    fprintf(stderr, "WSAStartup failed\n");
    rc = 1;
  }
#endif

  if (rc == 0) {
    printf("\n--- negotiation ---\n");
    RUN_SUITE(test_answers_to_its_requests_are_not_acknowledged);
    RUN_SUITE(test_option_change_is_confirmed_once);
    RUN_SUITE(test_other_options_stay_disabled);

    printf("\n--- input ---\n");
    RUN_SUITE(test_data_bytes);
    RUN_SUITE(test_editing_commands);
    RUN_SUITE(test_unterminated_subnegotiation_is_given_up);
    RUN_SUITE(test_command_inside_subnegotiation_ends_it);
    RUN_SUITE(test_request_inside_subnegotiation_ends_it);
    RUN_SUITE(test_client_close_ends_the_input);

    printf("\n--- output ---\n");
    RUN_SUITE(test_output_escapes_iac);

    printf("\n--- window width ---\n");
    RUN_SUITE(test_window_width);

    printf("\n=== Results: %d tests, %d asserts, %d failures ===\n", s_tests_run, s_asserts,
           s_tests_fail);
    rc = (s_tests_fail == 0) ? 0 : 1;
  }

#if ENV_IS_WINDOWS
  (void)WSACleanup();
#endif
  return rc;
}
