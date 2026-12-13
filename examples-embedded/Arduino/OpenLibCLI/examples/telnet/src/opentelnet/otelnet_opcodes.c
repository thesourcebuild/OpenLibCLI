/**
 * @file otelnet_opcodes.c
 * @brief The names of the Telnet codes (see otelnet_opcodes.h).
 *
 * @copyright Copyright (c) 2026 thesourcebuild and Muhammad Hassaan Shah
 *
 * SPDX-License-Identifier: MIT
 */

/*=======================================================================================
 * Includes
 *=======================================================================================*/

#include <stddef.h>

#include "otelnet_opcodes.h"

/*=======================================================================================
 * Private Variables
 *=======================================================================================*/

/** @brief Commands 236..255, from EOF up. */
static const char *const s_command_names[] = {
    "EOF", "SUSP", "ABORT", "EOR", "SE",  "NOP",  "DM",   "BRK", "IP",   "AO",
    "AYT", "EC",   "EL",    "GA",  "SB",  "WILL", "WONT", "DO",  "DONT", "IAC",
};

/** @brief Options 0..49, as the IANA registry names them. */
static const char *const s_option_names[] = {
    "Binary Transmission",
    "Echo",
    "Reconnection",
    "Suppress Go Ahead",
    "Approx Message Size Negotiation",
    "Status",
    "Timing Mark",
    "Remote Controlled Trans and Echo",
    "Output Line Width",
    "Output Page Size",
    "Output Carriage-Return Disposition",
    "Output Horizontal Tab Stops",
    "Output Horizontal Tab Disposition",
    "Output Formfeed Disposition",
    "Output Vertical Tabstops",
    "Output Vertical Tab Disposition",
    "Output Linefeed Disposition",
    "Extended ASCII",
    "Logout",
    "Byte Macro",
    "Data Entry Terminal",
    "SUPDUP",
    "SUPDUP Output",
    "Send Location",
    "Terminal Type",
    "End of Record",
    "TACACS User Identification",
    "Output Marking",
    "Terminal Location Number",
    "Telnet 3270 Regime",
    "X.3 PAD",
    "Negotiate About Window Size",
    "Terminal Speed",
    "Remote Flow Control",
    "Linemode",
    "X Display Location",
    "Environment Option",
    "Authentication Option",
    "Encryption Option",
    "New Environment Option",
    "TN3270E",
    "XAUTH",
    "CHARSET",
    "Telnet Remote Serial Port (RSP)",
    "Com Port Control Option",
    "Telnet Suppress Local Echo",
    "Telnet Start TLS",
    "KERMIT",
    "SEND-URL",
    "FORWARD_X",
};

/** @brief Options 138..140. */
static const char *const s_option_names_138[] = {
    "TELOPT PRAGMA LOGON",
    "TELOPT SSPI LOGON",
    "TELOPT PRAGMA HEARTBEAT",
};

/** @brief SLC functions 1..30 (RFC 1184 section 1). */
static const char *const s_slc_names[] = {
    "SLC_SYNCH", "SLC_BRK",   "SLC_IP",    "SLC_AO",    "SLC_AYT",   "SLC_EOR",
    "SLC_ABORT", "SLC_EOF",   "SLC_SUSP",  "SLC_EC",    "SLC_EL",    "SLC_EW",
    "SLC_RP",    "SLC_LNEXT", "SLC_XON",   "SLC_XOFF",  "SLC_FORW1", "SLC_FORW2",
    "SLC_MCL",   "SLC_MCR",   "SLC_MCWL",  "SLC_MCWR",  "SLC_MCBOL", "SLC_MCEOL",
    "SLC_INSRT", "SLC_OVER",  "SLC_ECR",   "SLC_EWR",   "SLC_EBOL",  "SLC_EEOL",
};

/** @brief AUTHENTICATION types 0..15; NULL where the registry has none. */
static const char *const s_auth_type_names[] = {
    "NULL", "KERBEROS_V4", "KERBEROS_V5", "SPX",    "MINK",         "SRP", "RSA",  "SSL",
    NULL,   NULL,          "LOKI",        "SSA",    "KEA_SJ",       "KEA_SJ_INTEG",
    "DSS",  "NTLM",
};

/** @brief ENCRYPT types 0..12; NULL where the registry has none. */
static const char *const s_encrypt_type_names[] = {
    "NULL", "DES_CFB64",      "DES_OFB64",      "DES3_CFB64",    "DES3_OFB64",
    NULL,   NULL,             NULL,             "CAST5_40_CFB64", "CAST5_40_OFB64",
    "CAST128_CFB64",          "CAST128_OFB64",  "AES_CCM",
};

/*=======================================================================================
 * Private Function Prototypes
 *=======================================================================================*/

static const char *otelnet_table_name(const char *const *table, size_t count, uint8_t index);

/*=======================================================================================
 * Public Functions
 *=======================================================================================*/

const char *otelnet_command_name(uint8_t cmd) {
  const char *name = OTELNET_UNASSIGNED;

  if (cmd >= OTELNET_CMD_EOF) {
    name = s_command_names[cmd - OTELNET_CMD_EOF];
  }

  return name;
}

const char *otelnet_option_name(uint8_t opt) {
  const char *name = OTELNET_UNASSIGNED;

  if (opt < (sizeof(s_option_names) / sizeof(s_option_names[0]))) {
    name = s_option_names[opt];
  } else if (opt >= OTELNET_OPT_PRAGMA_LOGON && opt <= OTELNET_OPT_PRAGMA_HEARTBEAT) {
    name = s_option_names_138[opt - OTELNET_OPT_PRAGMA_LOGON];
  } else if (opt == OTELNET_OPT_EXOPL) {
    name = "Extended-Options-List";
  } else {
    /* Unassigned in the registry. */
  }

  return name;
}

const char *otelnet_slc_name(uint8_t function) {
  const char *name = OTELNET_UNASSIGNED;

  if (function >= OTELNET_SLC_SYNCH && function <= OTELNET_SLC_COUNT) {
    name = s_slc_names[function - OTELNET_SLC_SYNCH];
  }

  return name;
}

const char *otelnet_auth_type_name(uint8_t type) {
  return otelnet_table_name(s_auth_type_names,
                            sizeof(s_auth_type_names) / sizeof(s_auth_type_names[0]), type);
}

const char *otelnet_encrypt_type_name(uint8_t type) {
  return otelnet_table_name(s_encrypt_type_names,
                            sizeof(s_encrypt_type_names) / sizeof(s_encrypt_type_names[0]),
                            type);
}

/*=======================================================================================
 * Private Functions
 *=======================================================================================*/

/**
 * @brief The name at @p index of a table that may have gaps (NULL entries).
 *
 * @param[in] table  Names, NULL where the code is unassigned.
 * @param[in] count  Number of entries.
 * @param[in] index  The code.
 *
 * @return The name, or @c OTELNET_UNASSIGNED past the end or at a gap.
 */
static const char *otelnet_table_name(const char *const *table, size_t count, uint8_t index) {
  const char *name = OTELNET_UNASSIGNED;

  if ((size_t)index < count && table[index] != NULL) {
    name = table[index];
  }

  return name;
}

/*################################### END OF FILE ######################################*/
