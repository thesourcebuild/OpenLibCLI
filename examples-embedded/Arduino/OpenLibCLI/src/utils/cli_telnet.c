/**
 * @file cli_telnet.c
 * @brief Telnet protocol for OpenLibCLI, without the I/O (see cli_telnet.h).
 *
 * The IAC state machine, option negotiation (RFC 854, RFC 1143), sub-negotiation and the
 * window size (NAWS, RFC 1073), and the transport callbacks the engine calls. Raw bytes come
 * from, and go to, the transport through its @c cli_telnet_io_t.
 *
 * @copyright Copyright (c) 2026 thesourcebuild and Muhammad Hassaan Shah
 *
 * SPDX-License-Identifier: MIT
 */

/*=======================================================================================
 * Includes
 *=======================================================================================*/

#include <string.h>

#include "cli_telnet.h"

/*=======================================================================================
 * Private Defines
 *=======================================================================================*/

/** @brief Interpret As Command prefix byte. */
#define TELNET_IAC 255U
/** @brief Request that the other party not perform an option. */
#define TELNET_DONT 254U
/** @brief Request that the other party perform an option. */
#define TELNET_DO 253U
/** @brief Refuse to perform an option. */
#define TELNET_WONT 252U
/** @brief Agree to perform an option. */
#define TELNET_WILL 251U
/** @brief Begin sub-negotiation block. */
#define TELNET_SB 250U
/** @brief Erase Line command. */
#define TELNET_EL 248U
/** @brief Erase Character command. */
#define TELNET_EC 247U
/** @brief Are You There command. */
#define TELNET_AYT 246U
/** @brief No Operation command. */
#define TELNET_NOP 241U
/** @brief End sub-negotiation block. */
#define TELNET_SE 240U

/** @brief Carriage return. */
#define TELNET_CR 0x0DU
/** @brief Line feed. */
#define TELNET_LF 0x0AU

/** @brief Echo option. */
#define TELNET_OPT_ECHO 1U
/** @brief Suppress Go-Ahead option. */
#define TELNET_OPT_SGA 3U
/** @brief Negotiate About Window Size option. */
#define TELNET_OPT_NAWS 31U
/** @brief Linemode option. */
#define TELNET_OPT_LINEMODE 34U

/** @brief Our WILL ECHO is awaiting DO / DONT. */
#define TELNET_PENDING_ECHO 0x01U
/** @brief Our WILL SGA is awaiting DO / DONT. */
#define TELNET_PENDING_SGA 0x02U
/** @brief Our DO NAWS is awaiting WILL / WONT. */
#define TELNET_PENDING_NAWS 0x04U

/** @brief IAC parser is waiting for regular data. */
#define TELNET_STATE_NORMAL 0U
/** @brief IAC parser received IAC and is waiting for a verb. */
#define TELNET_STATE_IAC 1U
/** @brief IAC parser received a verb and is waiting for an option. */
#define TELNET_STATE_VERB 2U
/** @brief IAC parser is consuming sub-negotiation data. */
#define TELNET_STATE_SB 3U
/** @brief IAC parser saw IAC inside sub-negotiation. */
#define TELNET_STATE_SB_IAC 4U

/*=======================================================================================
 * Private Variables
 *=======================================================================================*/

/** @brief This end's opening option requests, sent by @c cli_telnet_negotiate(). */
static const uint8_t s_telnet_negotiation[] = {
    TELNET_IAC, TELNET_WILL, TELNET_OPT_ECHO,     TELNET_IAC, TELNET_WILL, TELNET_OPT_SGA,
    TELNET_IAC, TELNET_DONT, TELNET_OPT_LINEMODE, TELNET_IAC, TELNET_DO,   TELNET_OPT_NAWS,
};

/*=======================================================================================
 * Private Function Prototypes
 *=======================================================================================*/

static cli_transport_ret_t cli_telnet_send_control(cli_telnet_struct_t *t, const uint8_t *buf,
                                                   cli_transport_buflen_t len);
static cli_transport_ret_t cli_telnet_receive(cli_telnet_struct_t *t);
static bool cli_telnet_option_update(cli_telnet_struct_t *t, bool *enabled, uint8_t bit,
                                     bool enable);
static void cli_telnet_respond(cli_telnet_struct_t *t, uint8_t verb, uint8_t opt);
static bool cli_telnet_process_byte(cli_telnet_struct_t *t, uint8_t byte, uint8_t *out);
static bool cli_telnet_command(cli_telnet_struct_t *t, uint8_t byte, uint8_t *out);
static void cli_telnet_sb_byte(cli_telnet_struct_t *t, uint8_t byte);
static void cli_telnet_sb_end(cli_telnet_struct_t *t);
static void cli_telnet_width_deliver(cli_telnet_struct_t *t);

static cli_transport_ret_t cli_telnet_transport_available(void *raw_ctx);
static cli_transport_ret_t cli_telnet_transport_read(void *raw_ctx);
static cli_transport_ret_t cli_telnet_transport_write(void *raw_ctx, const uint8_t *buf,
                                                      cli_transport_buflen_t len);
static cli_transport_ret_t cli_telnet_transport_flush(void *raw_ctx);

/*=======================================================================================
 * Public Functions
 *=======================================================================================*/

void cli_telnet_init(cli_telnet_struct_t *t, cli_transport_struct_t *transport,
                     const cli_telnet_io_t *io) {
  if (t != NULL && transport != NULL && io != NULL && io->recv != NULL && io->send != NULL) {
    memset(t, 0, sizeof(*t));
    t->io = *io;
    t->state = TELNET_STATE_NORMAL;

    transport->available = cli_telnet_transport_available;
    transport->read = cli_telnet_transport_read;
    transport->write = cli_telnet_transport_write;
    transport->flush = cli_telnet_transport_flush;
    transport->ctx = t;
    transport->kind = CLI_TRANSPORT_TELNET;
  }
}

int8_t cli_telnet_negotiate(cli_telnet_struct_t *t) {
  int8_t rc = CLI_TELNET_ERR;

  if (t != NULL && cli_telnet_send_control(t, s_telnet_negotiation,
                                           (cli_transport_buflen_t)sizeof(s_telnet_negotiation)) >=
                       0) {
    /* Options take effect only once the peer answers (RFC 1143); until then the requests
     * are pending. DONT LINEMODE asks for the default state and expects no answer. */
    t->pending = (uint8_t)(TELNET_PENDING_ECHO | TELNET_PENDING_SGA | TELNET_PENDING_NAWS);
    rc = CLI_TELNET_OK;
  }

  return rc;
}

void cli_telnet_set_session(cli_telnet_struct_t *t, cli_struct_t *cli) {
  if (t != NULL) {
    t->cli = cli;
    if (cli != NULL && t->window_width > 0U) {
      cli_set_terminal_width(cli, t->window_width);
    }
  }
}

bool cli_telnet_pending(const cli_telnet_struct_t *t) {
  bool pending = false;

  if (t != NULL) {
    pending = (t->rx_pos < t->rx_len) || t->window_width_due;
  }

  return pending;
}

int8_t cli_telnet_probe(cli_telnet_struct_t *t) {
  static const uint8_t nop[2] = {TELNET_IAC, TELNET_NOP};
  int8_t rc = CLI_TELNET_ERR;

  if (t != NULL && cli_telnet_send_control(t, nop, (cli_transport_buflen_t)sizeof(nop)) >= 0) {
    rc = CLI_TELNET_OK;
  }

  return rc;
}

/*=======================================================================================
 * Private Functions
 *=======================================================================================*/

/* Transport I/O ------------------------------------------------------------------------*/

/**
 * @brief Send protocol bytes (an option reply, the bell, a NOP) and push them out.
 *
 * A transport that queues its output (lwIP raw) sends it at once; for one that transmits
 * on @c send, @c flush is NULL.
 *
 * @param[in] t    Protocol state.
 * @param[in] buf  Bytes to send.
 * @param[in] len  Number of bytes.
 *
 * @return @p len, or <0 on failure.
 */
static cli_transport_ret_t cli_telnet_send_control(cli_telnet_struct_t *t, const uint8_t *buf,
                                                   cli_transport_buflen_t len) {
  cli_transport_ret_t rc = CLI_TELNET_ERR;

  if (t->io.send != NULL) {
    rc = t->io.send(t->io.ctx, buf, len);
    if (rc >= 0 && t->io.flush != NULL) {
      (void)t->io.flush(t->io.ctx);
    }
  }

  return rc;
}

/**
 * @brief Take what the client has sent so far and decode it into @c rx_buf.
 *
 * Called when the decoded input has all been read. The raw bytes are decoded in place: each
 * gives at most one decoded byte, so the decoded bytes never overtake the raw ones.
 *
 * @param[in,out] t  Protocol state.
 *
 * @return 0 (decoded bytes may or may not have arrived), or @c CLI_TELNET_ERR when the
 *         connection is gone.
 */
static cli_transport_ret_t cli_telnet_receive(cli_telnet_struct_t *t) {
  cli_transport_ret_t result = 0;
  cli_transport_ret_t received;

  t->rx_len = 0U;
  t->rx_pos = 0U;
  received = t->io.recv(t->io.ctx, t->rx_buf, (cli_transport_buflen_t)CLI_TELNET_RX_SIZE);
  if (received < 0) {
    result = CLI_TELNET_ERR;
  } else if (received > 0) {
    /* rx_len counts the decoded bytes so far: a window size records where it falls. */
    uint16_t end = (received > (cli_transport_ret_t)CLI_TELNET_RX_SIZE)
                       ? (uint16_t)CLI_TELNET_RX_SIZE
                       : (uint16_t)received;

    for (uint16_t i = 0U; i < end; i++) {
      uint8_t out;
      if (cli_telnet_process_byte(t, t->rx_buf[i], &out)) {
        t->rx_buf[t->rx_len] = out;
        t->rx_len++;
      }
    }
  } else {
    /* Nothing received yet. */
  }

  return result;
}

/* Telnet Protocol ----------------------------------------------------------------------*/

/**
 * @brief Apply a peer's answer or request for one option we track (RFC 1143).
 *
 * @param[in,out] t        Protocol state (pending request bits).
 * @param[in,out] enabled  The option's current state.
 * @param[in]     bit      The option's @c TELNET_PENDING_* bit.
 * @param[in]     enable   @c true for DO / WILL, @c false for DONT / WONT.
 *
 * @return @c true when a reply must be sent (a new request that changes the state);
 *         answers to our own pending requests and redundant requests get none.
 */
static bool cli_telnet_option_update(cli_telnet_struct_t *t, bool *enabled, uint8_t bit,
                                     bool enable) {
  bool reply = false;

  if ((t->pending & bit) != 0U) {
    /* Answer to our request: accept the peer's decision, never acknowledge it. */
    t->pending = (uint8_t)(t->pending & (uint8_t)~bit);
    *enabled = enable;
  } else if (*enabled != enable) {
    /* The peer asks for a change: agree, and confirm it. */
    *enabled = enable;
    reply = true;
  } else {
    /* Already in the requested state: no reply (prevents negotiation loops). */
  }

  return reply;
}

/**
 * @brief Respond to an incoming option negotiation request.
 *
 * ECHO and SGA (performed here) and NAWS (performed by the peer) are supported and tracked;
 * every other option stays disabled: a request to enable it is refused, a request to
 * disable it needs no reply.
 *
 * @param[in,out] t     Protocol state.
 * @param[in]     verb  DO, DONT, WILL or WONT.
 * @param[in]     opt   Option byte.
 */
static void cli_telnet_respond(cli_telnet_struct_t *t, uint8_t verb, uint8_t opt) {
  uint8_t response[3];
  bool send_response = false;
  bool enable = (verb == TELNET_DO || verb == TELNET_WILL);

  response[0] = TELNET_IAC;
  response[1] = TELNET_WONT;

  switch (verb) {
  case TELNET_DO:
  case TELNET_DONT:
    /* Options this end would perform. */
    if (opt == TELNET_OPT_ECHO) {
      send_response = cli_telnet_option_update(t, &t->local_echo, TELNET_PENDING_ECHO, enable);
    } else if (opt == TELNET_OPT_SGA) {
      send_response = cli_telnet_option_update(t, &t->local_sga, TELNET_PENDING_SGA, enable);
    } else {
      send_response = enable; /* refuse DO; DONT for a disabled option needs no reply */
      enable = false;
    }
    response[1] = enable ? TELNET_WILL : TELNET_WONT;
    break;
  case TELNET_WILL:
  case TELNET_WONT:
    /* Options the peer would perform. */
    if (opt == TELNET_OPT_NAWS) {
      send_response = cli_telnet_option_update(t, &t->remote_naws, TELNET_PENDING_NAWS, enable);
    } else {
      send_response = enable; /* refuse WILL (incl. LINEMODE); WONT needs no reply */
      enable = false;
    }
    response[1] = enable ? TELNET_DO : TELNET_DONT;
    break;
  default:
    break;
  }

  if (send_response) {
    response[2] = opt;
    (void)cli_telnet_send_control(t, response, 3);
  }
}

/**
 * @brief Process one raw byte through the IAC state machine.
 *
 * @param[in,out] t     Protocol state.
 * @param[in]     byte  The next raw byte.
 * @param[out]    out   Receives the decoded byte, when there is one.
 *
 * @return @c true when a decoded byte was stored in @p out.
 */
static bool cli_telnet_process_byte(cli_telnet_struct_t *t, uint8_t byte, uint8_t *out) {
  bool stored = false;

  switch (t->state) {
  case TELNET_STATE_NORMAL:
    if (byte == TELNET_IAC) {
      t->state = TELNET_STATE_IAC;
    } else if (byte != 0U) {
      *out = byte;
      stored = true;
    } else {
      /* NUL: no operation (RFC 854). */
    }
    break;

  case TELNET_STATE_IAC:
    stored = cli_telnet_command(t, byte, out);
    break;

  case TELNET_STATE_VERB:
    cli_telnet_respond(t, t->verb, byte);
    t->state = TELNET_STATE_NORMAL;
    break;

  case TELNET_STATE_SB:
    if (byte == TELNET_IAC) {
      t->state = TELNET_STATE_SB_IAC;
    } else {
      cli_telnet_sb_byte(t, byte);
    }
    break;

  case TELNET_STATE_SB_IAC:
    if (byte == TELNET_SE) {
      cli_telnet_sb_end(t);
      t->state = TELNET_STATE_NORMAL;
    } else if (byte == TELNET_IAC) {
      /* An escaped 0xFF is one payload byte: it counts towards the limit like any other, so
       * a block of escaped bytes cannot hold back the input that follows it either. */
      t->state = TELNET_STATE_SB;
      cli_telnet_sb_byte(t, 0xFFU);
    } else {
      /* IAC <command> inside SB: the block was never terminated. The command is handled as
       * after any IAC, which ends the block. */
      stored = cli_telnet_command(t, byte, out);
    }
    break;

  default:
    t->state = TELNET_STATE_NORMAL;
    break;
  }

  return stored;
}

/**
 * @brief Act on the byte that follows an @c IAC.
 *
 * Used in the @c IAC state, and for an @c IAC followed by a command inside a sub-negotiation
 * that was never terminated with @c IAC @c SE.
 *
 * @param[in,out] t     Protocol state.
 * @param[in]     byte  The byte after @c IAC.
 * @param[out]    out   Receives the decoded byte, when there is one.
 *
 * @return @c true when a decoded byte was stored in @p out.
 */
static bool cli_telnet_command(cli_telnet_struct_t *t, uint8_t byte, uint8_t *out) {
  bool stored = false;

  t->state = TELNET_STATE_NORMAL;
  if (byte == TELNET_IAC) {
    *out = 0xFFU;
    stored = true;
  } else if (byte == TELNET_DO || byte == TELNET_DONT || byte == TELNET_WILL ||
             byte == TELNET_WONT) {
    t->verb = byte;
    t->state = TELNET_STATE_VERB;
  } else if (byte == TELNET_SB) {
    t->state = TELNET_STATE_SB;
    t->sb_len = 0U;
  } else if (byte == TELNET_EC) {
    /* Editing commands become the line editor's keys (Backspace, Ctrl-U); "are you there"
     * is answered with a bell, which leaves the line being edited intact. Others (NOP, GA,
     * IP, AO, BRK, DM) mean nothing to a line editor. */
    *out = 0x08U;
    stored = true;
  } else if (byte == TELNET_EL) {
    *out = 0x15U;
    stored = true;
  } else if (byte == TELNET_AYT) {
    static const uint8_t bell = 0x07U;
    (void)cli_telnet_send_control(t, &bell, 1);
  } else {
    /* Ignored. */
  }

  return stored;
}

/**
 * @brief Take one payload byte of a sub-negotiation (after @c IAC @c SB).
 *
 * Its start (the option and, for NAWS, the window size) is kept for @c cli_telnet_sb_end().
 * A block longer than @c CLI_TELNET_MAX_SB_LEN (no @c IAC @c SE from a broken client) is
 * given up, so input is not swallowed forever: the remaining bytes are treated as normal
 * data.
 *
 * @param[in,out] t     Protocol state.
 * @param[in]     byte  Payload byte (an escaped 0xFF counts as one).
 */
static void cli_telnet_sb_byte(cli_telnet_struct_t *t, uint8_t byte) {
  if (t->sb_len < sizeof(t->sb_buf)) {
    t->sb_buf[t->sb_len] = byte;
  }
  t->sb_len++;
  if (t->sb_len > CLI_TELNET_MAX_SB_LEN) {
    t->state = TELNET_STATE_NORMAL;
  }
}

/**
 * @brief Act on a complete sub-negotiation (@c IAC @c SE received).
 *
 * NAWS (RFC 1073) reports the client's window: width and height, 16 bits each, most
 * significant byte first. A width of 0 means unknown and is not used. The report counts only
 * while the client has the option on (its @c WILL @c NAWS accepted): a client may send it
 * only then (RFC 1143).
 *
 * @param[in,out] t  Protocol state.
 */
static void cli_telnet_sb_end(cli_telnet_struct_t *t) {
  if (t->remote_naws && t->sb_len >= 5U && t->sb_buf[0] == TELNET_OPT_NAWS) {
    uint16_t width = (uint16_t)(((uint16_t)t->sb_buf[1] << 8) | t->sb_buf[2]);

    if (width > 0U) {
      /* Passed on once the input received before it has been read (a width reply, say),
       * so the session sees both in the order the client sent them. */
      t->window_width = width;
      t->window_width_due = true;
      t->window_width_at = t->rx_len;
    }
  }
}

/**
 * @brief Pass a reported window width on to the session once the input received before it
 *        has been read.
 *
 * Called from @c cli_telnet_transport_available(), so the last byte read has also been
 * handled by the session.
 *
 * @param[in,out] t  Protocol state.
 */
static void cli_telnet_width_deliver(cli_telnet_struct_t *t) {
  if (t->window_width_due && t->rx_pos >= t->window_width_at) {
    t->window_width_due = false;
    if (t->cli != NULL) {
      cli_set_terminal_width(t->cli, t->window_width);
    }
  }
}

/* Transport Callbacks ------------------------------------------------------------------*/

/**
 * @brief Check whether a decoded byte is ready (the engine calls this before each read).
 *
 * When the decoded input has all been read, takes what the client has sent so far and
 * decodes it.
 *
 * @param[in] raw_ctx  Protocol state.
 *
 * @return 1 when a decoded byte is ready, 0 when none is (it does not wait), or
 *         @c CLI_TELNET_ERR when the connection is gone.
 */
static cli_transport_ret_t cli_telnet_transport_available(void *raw_ctx) {
  cli_telnet_struct_t *t = (cli_telnet_struct_t *)raw_ctx;
  cli_transport_ret_t result = CLI_TELNET_ERR;

  if (t != NULL) {
    cli_telnet_width_deliver(t);
    if (t->rx_pos < t->rx_len) {
      result = 1;
    } else if (cli_telnet_receive(t) < 0) {
      result = CLI_TELNET_ERR;
    } else {
      cli_telnet_width_deliver(t); /* one at the start of the new input */
      result = (t->rx_pos < t->rx_len) ? 1 : 0;
    }
  }

  return result;
}

/**
 * @brief Read one decoded byte; call only after @c available() returned 1.
 *
 * When the last decoded byte has been read the buffer is emptied, so the next
 * @c available() takes new input.
 *
 * @param[in] raw_ctx  Protocol state.
 *
 * @return The byte (0..255), or @c CLI_TELNET_ERR if none is waiting.
 */
static cli_transport_ret_t cli_telnet_transport_read(void *raw_ctx) {
  cli_telnet_struct_t *t = (cli_telnet_struct_t *)raw_ctx;
  cli_transport_ret_t result = CLI_TELNET_ERR;

  if (t != NULL && t->rx_pos < t->rx_len) {
    result = (cli_transport_ret_t)t->rx_buf[t->rx_pos];
    t->rx_pos++;
    if (t->rx_pos >= t->rx_len) {
      t->rx_pos = 0U;
      t->rx_len = 0U;
      t->window_width_at = 0U; /* the input before a waiting width has all been read */
    }
  }

  return result;
}

/**
 * @brief Send the session's output: a data 0xFF as @c IAC @c IAC, and a CR that no LF
 *        follows as CR NUL (RFC 854).
 *
 * The engine writes each line end (CR LF) in one call, so only its lone CRs (back to the
 * start of the line) become CR NUL; a client shows CR NUL as a bare CR.
 *
 * @param[in] raw_ctx  Protocol state.
 * @param[in] buf      Output bytes.
 * @param[in] len      Number of bytes.
 *
 * @return @p len, or @c CLI_TELNET_ERR on failure.
 */
static cli_transport_ret_t cli_telnet_transport_write(void *raw_ctx, const uint8_t *buf,
                                                      cli_transport_buflen_t len) {
  static const uint8_t iac_escaped[2] = {TELNET_IAC, TELNET_IAC};
  static const uint8_t cr_nul[2] = {TELNET_CR, 0U};
  cli_telnet_struct_t *t = (cli_telnet_struct_t *)raw_ctx;
  cli_transport_ret_t rc = (cli_transport_ret_t)len;
  cli_transport_buflen_t start = 0;

  if (t == NULL || t->io.send == NULL) {
    rc = CLI_TELNET_ERR;
  } else {
    for (cli_transport_buflen_t i = 0; i < len && rc >= 0; i++) {
      const uint8_t *escaped = NULL;

      if (buf[i] == TELNET_IAC) {
        escaped = iac_escaped;
      } else if (buf[i] == TELNET_CR && (i + 1 >= len || buf[i + 1] != TELNET_LF)) {
        escaped = cr_nul;
      } else {
        /* Sent as it is, with the bytes around it. */
      }
      if (escaped != NULL) {
        if (i > start && t->io.send(t->io.ctx, &buf[start], i - start) < 0) {
          rc = CLI_TELNET_ERR;
        }
        if (rc >= 0 && t->io.send(t->io.ctx, escaped, 2) < 0) {
          rc = CLI_TELNET_ERR;
        }
        start = i + 1;
      }
    }
    if (rc >= 0 && start < len && t->io.send(t->io.ctx, &buf[start], len - start) < 0) {
      rc = CLI_TELNET_ERR;
    }
  }

  return rc;
}

/**
 * @brief Push out the session's output, for a transport that queues it.
 *
 * @param[in] raw_ctx  Protocol state.
 *
 * @return 0, or <0 on failure.
 */
static cli_transport_ret_t cli_telnet_transport_flush(void *raw_ctx) {
  cli_telnet_struct_t *t = (cli_telnet_struct_t *)raw_ctx;
  cli_transport_ret_t rc = CLI_TELNET_OK;

  if (t == NULL) {
    rc = CLI_TELNET_ERR;
  } else if (t->io.flush != NULL) {
    rc = t->io.flush(t->io.ctx);
  } else {
    /* The transport transmits on send. */
  }

  return rc;
}

/*################################### END OF FILE ######################################*/
