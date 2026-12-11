/**
 * @file test_telnet_transport.c
 * @brief Tests of the desktop Telnet transport (examples/win_linux/telnet) over a loopback
 *        TCP connection: its socket I/O, with the opening requests, input and output through
 *        the socket, the client's close, the wait for input and the keepalive options.
 *
 * Self-contained test harness — no external framework required.
 *
 * The transport serves the accepted end of the connection; the other end is a plain socket
 * of the test, which sends raw Telnet bytes and reads what the transport answers. The Telnet
 * protocol itself (cli/utils/cli_telnet) is tested on its own by test_cli_telnet.c.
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
#include <netinet/tcp.h>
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
#define WILL 251

#define OPT_ECHO     1
#define OPT_SGA      3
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
  cli_transport_telnet_ctx_t ctx;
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
      int32_t server = cli_transport_telnet_accept((int32_t)listener);
      if (server >= 0) {
        uint8_t negotiation[sizeof(k_negotiation)];

        (void)setsockopt(p->client, SOL_SOCKET, SO_RCVTIMEO, (const char *)&timeout,
                         sizeof(timeout));
        cli_transport_telnet_init(&p->ctx, &p->tp, server);
        (void)cli_telnet_negotiate(&p->ctx.telnet);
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
  cli_transport_telnet_close(p->ctx.fd);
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

    (void)cli_transport_telnet_wait(&p->ctx, WAIT_MS);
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

static void test_client_close_ends_the_input(void) {
  pair_t p;

  TEST_START("client_close_ends_the_input");
  if (pair_open(&p)) {
    TEST_CLOSE(p.client);
    p.client = TEST_INVALID_SOCKET;
    (void)cli_transport_telnet_wait(&p.ctx, 5000U);
    ASSERT_EQ(p.tp.available(p.tp.ctx), CLI_TELNET_ERR);
    pair_close(&p);
  }
  TEST_END();
}

static void test_wait_times_out_without_input(void) {
  pair_t p;

  TEST_START("wait_times_out_without_input");
  if (pair_open(&p)) {
    ASSERT_EQ(cli_transport_telnet_wait(&p.ctx, 50U), 0);
    ASSERT_EQ(p.tp.available(p.tp.ctx), 0);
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
 * Connection
 *=======================================================================================*/

/** The value of the integer socket option @p name at @p level of the transport's socket;
 *  -1 when it cannot be read. */
static long sock_option(pair_t *p, int level, int name) {
  int value = 0;
#if ENV_IS_WINDOWS
  int len = (int)sizeof(value);
#else
  socklen_t len = (socklen_t)sizeof(value);
#endif
  long result = -1;

  if (getsockopt((test_sock_t)p->ctx.fd, level, name, (char *)&value, &len) == 0) {
    result = (long)value;
  }
  return result;
}

static void test_keepalive_is_on(void) {
  pair_t p;

  TEST_START("keepalive_is_on");
  if (pair_open(&p)) {
    ASSERT(sock_option(&p, SOL_SOCKET, SO_KEEPALIVE) > 0);
#if defined(TCP_KEEPIDLE)
    ASSERT_EQ(sock_option(&p, IPPROTO_TCP, TCP_KEEPIDLE),
              (long)(CLI_TELNET_KEEPALIVE_IDLE_MS / 1000U));
#elif defined(TCP_KEEPALIVE)
    ASSERT_EQ(sock_option(&p, IPPROTO_TCP, TCP_KEEPALIVE),
              (long)(CLI_TELNET_KEEPALIVE_IDLE_MS / 1000U));
#endif
#if defined(TCP_KEEPINTVL)
    ASSERT_EQ(sock_option(&p, IPPROTO_TCP, TCP_KEEPINTVL),
              (long)(CLI_TELNET_KEEPALIVE_INTERVAL_MS / 1000U));
#endif
#if defined(TCP_KEEPCNT)
    ASSERT_EQ(sock_option(&p, IPPROTO_TCP, TCP_KEEPCNT), (long)CLI_TELNET_KEEPALIVE_COUNT);
#endif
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
    /* Each connection checks the opening requests (pair_open()). */
    printf("\n--- input ---\n");
    RUN_SUITE(test_data_bytes);
    RUN_SUITE(test_client_close_ends_the_input);
    RUN_SUITE(test_wait_times_out_without_input);

    printf("\n--- output ---\n");
    RUN_SUITE(test_output_escapes_iac);

    printf("\n--- connection ---\n");
    RUN_SUITE(test_keepalive_is_on);

    printf("\n=== Results: %d tests, %d asserts, %d failures ===\n", s_tests_run, s_asserts,
           s_tests_fail);
    rc = (s_tests_fail == 0) ? 0 : 1;
  }

#if ENV_IS_WINDOWS
  (void)WSACleanup();
#endif
  return rc;
}
