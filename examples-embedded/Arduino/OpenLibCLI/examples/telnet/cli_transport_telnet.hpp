/**
 * @file cli_transport_telnet.hpp
 * @brief Arduino Telnet transport adapter for open-libcli.
 *
 * Declares a Telnet transport context and the initialization helper that wires an
 * Arduino WiFi client into @c cli_transport_struct_t. The Telnet protocol itself
 * (negotiation, decoding the input, escaping the output, the window size) is the shared
 * module @c utils/cli_telnet: negotiate and set the session with its functions, on the
 * context's @c telnet.
 *
 * @author Muhammad Hassaan Shah
 * @date 2026-04-19
 * @version 1.0.0
 *
 * @copyright Copyright (c) 2026 thesourcebuild and Muhammad Hassaan Shah
 *
 * SPDX-License-Identifier: MIT
 */

#ifndef OPENLIBCLI_ARDUINO_CLI_TRANSPORT_TELNET_HPP
#define OPENLIBCLI_ARDUINO_CLI_TRANSPORT_TELNET_HPP

/*=======================================================================================
 * Includes
 *=======================================================================================*/

#include <stdbool.h>
#include <stdint.h>

#if defined(ARDUINO_UNOWIFIR4)
#include <WiFiS3.h> /* UNO R4 WiFi */
#else
#include <WiFi.h>
#endif

#include <cli.h>
#include <utils/cli_telnet.h>

/* C++ detection */
#ifdef __cplusplus
extern "C" {
#endif

/*=======================================================================================
 * Public Defines
 *=======================================================================================*/

/* No public defines. */

/*=======================================================================================
 * Public Macros
 *=======================================================================================*/

/* No public function-like macros. */

/*=======================================================================================
 * Public Types
 *=======================================================================================*/

typedef struct {
  WiFiClient *client;         /* the client's connection, or NULL */
  cli_telnet_struct_t telnet; /* the connection's Telnet protocol state */
} cli_transport_telnet_ctx_t;

/*=======================================================================================
 * External Data Variables
 *=======================================================================================*/

/* No externally visible data variables. */

/*=======================================================================================
 * Public Function Prototypes
 *=======================================================================================*/

/**
 * @brief Initialise a Telnet transport context and wire it into the CLI engine.
 *
 * Configures the context with the provided client and maps the @c transport vtable to the
 * Telnet protocol module, which reads and writes through the client.
 *
 * @param[out] ctx        Caller-allocated context (must outlive the session).
 * @param[out] transport  Filled with the Telnet transport's callbacks.
 * @param[in]  client     The connected client (must outlive the session).
 */
void cli_transport_telnet_init(cli_transport_telnet_ctx_t *ctx, cli_transport_struct_t *transport,
                               WiFiClient *client);

/**
 * @brief Check if the underlying network client is still connected.
 *
 * @param[in] ctx  Telnet context.
 * @return @c true if connected, @c false otherwise.
 */
bool cli_transport_telnet_client_connected(const cli_transport_telnet_ctx_t *ctx);

#ifdef __cplusplus
}
#endif

#endif /* OPENLIBCLI_ARDUINO_CLI_TRANSPORT_TELNET_HPP */

/*################################### END OF FILE ######################################*/
