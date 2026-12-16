/**
 * @file otelnet_opcodes.h
 * @brief Telnet codes and their names: commands, NVT codes, every option of the IANA
 *        "Telnet Options" registry, and the sub-codes of the options.
 *
 * Each value is checked against its RFC's text and the IANA registry (last updated
 * 2022-03-16); CASES.md cites the source of each group. The lookups read constant tables
 * and never return NULL: a code with no name gives "UNASSIGNED".
 *
 * @copyright Copyright (c) 2026 thesourcebuild and Muhammad Hassaan Shah
 *
 * SPDX-License-Identifier: MIT
 */

#ifndef OTELNET_OPCODES_H
#define OTELNET_OPCODES_H

/* C++ detection */
#ifdef __cplusplus
extern "C" {
#endif

/*=======================================================================================
 * Includes
 *=======================================================================================*/

#include <stdint.h>

/*=======================================================================================
 * Public Defines
 *=======================================================================================*/

/** @defgroup OTelnet_Commands Commands (RFC 854; EOR RFC 885; EOF, SUSP, ABORT RFC 1184)
 *  @{
 */
#define OTELNET_CMD_EOF   236U /**< End of file (RFC 1184). */
#define OTELNET_CMD_SUSP  237U /**< Suspend the current process (RFC 1184). */
#define OTELNET_CMD_ABORT 238U /**< Abort the process (RFC 1184). */
#define OTELNET_CMD_EOR   239U /**< End of record (RFC 885). */
#define OTELNET_CMD_SE    240U /**< End of subnegotiation parameters. */
#define OTELNET_CMD_NOP   241U /**< No operation. */
#define OTELNET_CMD_DM    242U /**< Data Mark, the data stream portion of a Synch. */
#define OTELNET_CMD_BRK   243U /**< NVT character BRK. */
#define OTELNET_CMD_IP    244U /**< Interrupt Process. */
#define OTELNET_CMD_AO    245U /**< Abort Output. */
#define OTELNET_CMD_AYT   246U /**< Are You There. */
#define OTELNET_CMD_EC    247U /**< Erase Character. */
#define OTELNET_CMD_EL    248U /**< Erase Line. */
#define OTELNET_CMD_GA    249U /**< Go Ahead. */
#define OTELNET_CMD_SB    250U /**< Start of subnegotiation. */
#define OTELNET_CMD_WILL  251U /**< WILL (option code). */
#define OTELNET_CMD_WONT  252U /**< WON'T (option code). */
#define OTELNET_CMD_DO    253U /**< DO (option code). */
#define OTELNET_CMD_DONT  254U /**< DON'T (option code). */
#define OTELNET_CMD_IAC   255U /**< Interpret As Command; data byte 255 when doubled. */
/** @} */

/** @defgroup OTelnet_NVT NVT codes (RFC 854)
 *  @{
 */
#define OTELNET_NVT_NUL 0x00U /**< Null. */
#define OTELNET_NVT_BEL 0x07U /**< Bell. */
#define OTELNET_NVT_BS  0x08U /**< Back space. */
#define OTELNET_NVT_HT  0x09U /**< Horizontal tab. */
#define OTELNET_NVT_LF  0x0AU /**< Line feed. */
#define OTELNET_NVT_VT  0x0BU /**< Vertical tab. */
#define OTELNET_NVT_FF  0x0CU /**< Form feed. */
#define OTELNET_NVT_CR  0x0DU /**< Carriage return. */
/** @} */

/** @defgroup OTelnet_Options Options (IANA "Telnet Options" registry)
 *  @{
 */
#define OTELNET_OPT_BINARY              0U   /**< Binary Transmission (RFC 856). */
#define OTELNET_OPT_ECHO                1U   /**< Echo (RFC 857). */
#define OTELNET_OPT_RCP                 2U   /**< Reconnection (NIC 15391 of 1973). */
#define OTELNET_OPT_SGA                 3U   /**< Suppress Go Ahead (RFC 858). */
#define OTELNET_OPT_NAMS                4U   /**< Approx Message Size Negotiation. */
#define OTELNET_OPT_STATUS              5U   /**< Status (RFC 859). */
#define OTELNET_OPT_TM                  6U   /**< Timing Mark (RFC 860). */
#define OTELNET_OPT_RCTE                7U   /**< Remote Controlled Trans and Echo (RFC 726). */
#define OTELNET_OPT_NAOL                8U   /**< Output Line Width. */
#define OTELNET_OPT_NAOP                9U   /**< Output Page Size. */
#define OTELNET_OPT_NAOCRD              10U  /**< Output Carriage-Return Disposition (RFC 652). */
#define OTELNET_OPT_NAOHTS              11U  /**< Output Horizontal Tab Stops (RFC 653). */
#define OTELNET_OPT_NAOHTD              12U  /**< Output Horizontal Tab Disposition (RFC 654). */
#define OTELNET_OPT_NAOFFD              13U  /**< Output Formfeed Disposition (RFC 655). */
#define OTELNET_OPT_NAOVTS              14U  /**< Output Vertical Tabstops (RFC 656). */
#define OTELNET_OPT_NAOVTD              15U  /**< Output Vertical Tab Disposition (RFC 657). */
#define OTELNET_OPT_NAOLFD              16U  /**< Output Linefeed Disposition (RFC 658). */
#define OTELNET_OPT_XASCII              17U  /**< Extended ASCII (RFC 698). */
#define OTELNET_OPT_LOGOUT              18U  /**< Logout (RFC 727). */
#define OTELNET_OPT_BM                  19U  /**< Byte Macro (RFC 735). */
#define OTELNET_OPT_DET                 20U  /**< Data Entry Terminal (RFC 1043, RFC 732). */
#define OTELNET_OPT_SUPDUP              21U  /**< SUPDUP (RFC 736, RFC 734). */
#define OTELNET_OPT_SUPDUP_OUTPUT       22U  /**< SUPDUP Output (RFC 749). */
#define OTELNET_OPT_SNDLOC              23U  /**< Send Location (RFC 779). */
#define OTELNET_OPT_TTYPE               24U  /**< Terminal Type (RFC 1091). */
#define OTELNET_OPT_EOR                 25U  /**< End of Record (RFC 885). */
#define OTELNET_OPT_TUID                26U  /**< TACACS User Identification (RFC 927). */
#define OTELNET_OPT_OUTMRK              27U  /**< Output Marking (RFC 933). */
#define OTELNET_OPT_TTYLOC              28U  /**< Terminal Location Number (RFC 946). */
#define OTELNET_OPT_3270REGIME          29U  /**< Telnet 3270 Regime (RFC 1041). */
#define OTELNET_OPT_X3PAD               30U  /**< X.3 PAD (RFC 1053). */
#define OTELNET_OPT_NAWS                31U  /**< Negotiate About Window Size (RFC 1073). */
#define OTELNET_OPT_TSPEED              32U  /**< Terminal Speed (RFC 1079). */
#define OTELNET_OPT_LFLOW               33U  /**< Remote Flow Control (RFC 1372). */
#define OTELNET_OPT_LINEMODE            34U  /**< Linemode (RFC 1184). */
#define OTELNET_OPT_XDISPLOC            35U  /**< X Display Location (RFC 1096). */
#define OTELNET_OPT_ENVIRON             36U  /**< Environment Option (RFC 1408). */
#define OTELNET_OPT_AUTHENTICATION      37U  /**< Authentication Option (RFC 2941). */
#define OTELNET_OPT_ENCRYPT             38U  /**< Encryption Option (RFC 2946). */
#define OTELNET_OPT_NEW_ENVIRON         39U  /**< New Environment Option (RFC 1572). */
#define OTELNET_OPT_TN3270E             40U  /**< TN3270E (RFC 2355). */
#define OTELNET_OPT_XAUTH               41U  /**< XAUTH (Rob Earhart). */
#define OTELNET_OPT_CHARSET             42U  /**< CHARSET (RFC 2066). */
#define OTELNET_OPT_RSP                 43U  /**< Telnet Remote Serial Port (Robert Barnes). */
#define OTELNET_OPT_COM_PORT            44U  /**< Com Port Control Option (RFC 2217). */
#define OTELNET_OPT_SUPPRESS_LOCAL_ECHO 45U  /**< Telnet Suppress Local Echo (Wirt Atmar). */
#define OTELNET_OPT_START_TLS           46U  /**< Telnet Start TLS (Michael Boe). */
#define OTELNET_OPT_KERMIT              47U  /**< KERMIT (RFC 2840). */
#define OTELNET_OPT_SEND_URL            48U  /**< SEND-URL (David Croft). */
#define OTELNET_OPT_FORWARD_X           49U  /**< FORWARD_X (Jeffrey Altman). */
#define OTELNET_OPT_PRAGMA_LOGON        138U /**< TELOPT PRAGMA LOGON (Steve McGregory). */
#define OTELNET_OPT_SSPI_LOGON          139U /**< TELOPT SSPI LOGON (Steve McGregory). */
#define OTELNET_OPT_PRAGMA_HEARTBEAT    140U /**< TELOPT PRAGMA HEARTBEAT (Steve McGregory). */
#define OTELNET_OPT_EXOPL               255U /**< Extended-Options-List (RFC 861). */
/** @} */

/** @defgroup OTelnet_Opt_Mud The MUD community's options
 *  @brief Not in the IANA registry, so otelnet_option_name() doesn't name them.
 *  @{
 */
#define OTELNET_OPT_MSSP 70U  /**< MUD Server Status Protocol (otelnet_opt_mssp.h). */
#define OTELNET_OPT_ZMP  93U  /**< Zenith MUD Protocol (otelnet_opt_zmp.h). */
#define OTELNET_OPT_GMCP 201U /**< Generic MUD Communication Protocol (otelnet_opt_gmcp.h). */
/** @} */

/** @defgroup OTelnet_Sub_Mssp MSSP's codes
 *  @{
 */
#define OTELNET_MSSP_VAR 1U /**< A variable's name follows. */
#define OTELNET_MSSP_VAL 2U /**< One of its values follows. */
/** @} */

/** @defgroup OTelnet_Sub_IsSend IS / SEND / INFO (RFC 859, 1079, 1091, 1096, 1572)
 *  @brief The first payload byte of STATUS, TSPEED, TTYPE, XDISPLOC and NEW-ENVIRON blocks.
 *  @{
 */
#define OTELNET_SB_IS   0U /**< The sender states its value. */
#define OTELNET_SB_SEND 1U /**< The sender asks for the value. */
#define OTELNET_SB_INFO 2U /**< NEW-ENVIRON: a value changed (RFC 1572). */
/** @} */

/** @defgroup OTelnet_Sub_Environ NEW-ENVIRON types (RFC 1572)
 *  @{
 */
#define OTELNET_ENV_VAR     0U /**< A well-known variable's name follows. */
#define OTELNET_ENV_VALUE   1U /**< The variable's value follows. */
#define OTELNET_ENV_ESC     2U /**< The next byte is literal. */
#define OTELNET_ENV_USERVAR 3U /**< A user-defined variable's name follows. */
/** @} */

/** @defgroup OTelnet_Sub_Charset CHARSET sub-commands (RFC 2066)
 *  @{
 */
#define OTELNET_CHARSET_REQUEST         1U
#define OTELNET_CHARSET_ACCEPTED        2U
#define OTELNET_CHARSET_REJECTED        3U
#define OTELNET_CHARSET_TTABLE_IS       4U
#define OTELNET_CHARSET_TTABLE_REJECTED 5U
#define OTELNET_CHARSET_TTABLE_ACK      6U
#define OTELNET_CHARSET_TTABLE_NAK      7U
/** @} */

/** @defgroup OTelnet_Sub_Lflow TOGGLE-FLOW-CONTROL sub-commands (RFC 1372)
 *  @{
 */
#define OTELNET_LFLOW_OFF         0U
#define OTELNET_LFLOW_ON          1U
#define OTELNET_LFLOW_RESTART_ANY 2U
#define OTELNET_LFLOW_RESTART_XON 3U
/** @} */

/** @defgroup OTelnet_Sub_Linemode LINEMODE sub-options, MODE bits and SLC (RFC 1184)
 *  @{
 */
#define OTELNET_LM_MODE        1U /**< MODE sub-option. */
#define OTELNET_LM_FORWARDMASK 2U /**< FORWARDMASK sub-option. */
#define OTELNET_LM_SLC         3U /**< SLC sub-option. */

#define OTELNET_LM_MODE_EDIT     0x01U /**< The client edits lines locally. */
#define OTELNET_LM_MODE_TRAPSIG  0x02U /**< The client traps signals. */
#define OTELNET_LM_MODE_ACK      0x04U /**< Acknowledges a MODE. */
#define OTELNET_LM_MODE_SOFT_TAB 0x08U /**< The client expands tabs. */
#define OTELNET_LM_MODE_LIT_ECHO 0x10U /**< The client echoes non-printables literally. */

#define OTELNET_SLC_SYNCH  1U  /**< Synch. */
#define OTELNET_SLC_BRK    2U  /**< Break. */
#define OTELNET_SLC_IP     3U  /**< Interrupt Process. */
#define OTELNET_SLC_AO     4U  /**< Abort Output. */
#define OTELNET_SLC_AYT    5U  /**< Are You There. */
#define OTELNET_SLC_EOR    6U  /**< End of Record. */
#define OTELNET_SLC_ABORT  7U  /**< Abort. */
#define OTELNET_SLC_EOF    8U  /**< End of File. */
#define OTELNET_SLC_SUSP   9U  /**< Suspend. */
#define OTELNET_SLC_EC     10U /**< Erase Character. */
#define OTELNET_SLC_EL     11U /**< Erase Line. */
#define OTELNET_SLC_EW     12U /**< Erase Word. */
#define OTELNET_SLC_RP     13U /**< Reprint Line. */
#define OTELNET_SLC_LNEXT  14U /**< Literal Next. */
#define OTELNET_SLC_XON    15U /**< Start Output. */
#define OTELNET_SLC_XOFF   16U /**< Stop Output. */
#define OTELNET_SLC_FORW1  17U /**< Forwarding character 1. */
#define OTELNET_SLC_FORW2  18U /**< Forwarding character 2. */
#define OTELNET_SLC_MCL    19U /**< Move cursor one character left. */
#define OTELNET_SLC_MCR    20U /**< Move cursor one character right. */
#define OTELNET_SLC_MCWL   21U /**< Move cursor one word left. */
#define OTELNET_SLC_MCWR   22U /**< Move cursor one word right. */
#define OTELNET_SLC_MCBOL  23U /**< Move cursor to the beginning of the line. */
#define OTELNET_SLC_MCEOL  24U /**< Move cursor to the end of the line. */
#define OTELNET_SLC_INSRT  25U /**< Enter insert mode. */
#define OTELNET_SLC_OVER   26U /**< Enter overstrike mode. */
#define OTELNET_SLC_ECR    27U /**< Erase character to the right. */
#define OTELNET_SLC_EWR    28U /**< Erase word to the right. */
#define OTELNET_SLC_EBOL   29U /**< Erase to the beginning of the line. */
#define OTELNET_SLC_EEOL   30U /**< Erase to the end of the line. */
#define OTELNET_SLC_COUNT  30U /**< Highest SLC function code. */

#define OTELNET_SLC_NOSUPPORT  0U    /**< Level: not supported. */
#define OTELNET_SLC_CANTCHANGE 1U    /**< Level: supported, value fixed. */
#define OTELNET_SLC_VALUE      2U    /**< Level: supported, value changeable. */
#define OTELNET_SLC_DEFAULT    3U    /**< Level: use the default value. */
#define OTELNET_SLC_LEVELBITS  0x03U /**< Mask of the level in the modifier byte. */
#define OTELNET_SLC_ACK        0x80U /**< Flag: acknowledges a value. */
#define OTELNET_SLC_FLUSHIN    0x40U /**< Flag: flush input when the function is used. */
#define OTELNET_SLC_FLUSHOUT   0x20U /**< Flag: flush output when the function is used. */
/** @} */

/** @defgroup OTelnet_Sub_ComPort COM-PORT-OPTION commands and values (RFC 2217)
 *  @brief The access server's replies are the client's command plus
 *         @c OTELNET_CPC_SERVER_OFFSET. SIGNATURE's codes 0 and 100 come from pyserial and
 *         common practice: RFC 2217's table gives "text" for both.
 *  @{
 */
#define OTELNET_CPC_SIGNATURE           0U
#define OTELNET_CPC_SET_BAUDRATE        1U
#define OTELNET_CPC_SET_DATASIZE        2U
#define OTELNET_CPC_SET_PARITY          3U
#define OTELNET_CPC_SET_STOPSIZE        4U
#define OTELNET_CPC_SET_CONTROL         5U
#define OTELNET_CPC_NOTIFY_LINESTATE    6U
#define OTELNET_CPC_NOTIFY_MODEMSTATE   7U
#define OTELNET_CPC_FLOWCONTROL_SUSPEND 8U
#define OTELNET_CPC_FLOWCONTROL_RESUME  9U
#define OTELNET_CPC_SET_LINESTATE_MASK  10U
#define OTELNET_CPC_SET_MODEMSTATE_MASK 11U
#define OTELNET_CPC_PURGE_DATA          12U
#define OTELNET_CPC_SERVER_OFFSET       100U

#define OTELNET_CPC_REQUEST 0U /**< SET-BAUDRATE, -DATASIZE, -PARITY, -STOPSIZE: query. */

#define OTELNET_CPC_PARITY_NONE  1U
#define OTELNET_CPC_PARITY_ODD   2U
#define OTELNET_CPC_PARITY_EVEN  3U
#define OTELNET_CPC_PARITY_MARK  4U
#define OTELNET_CPC_PARITY_SPACE 5U

#define OTELNET_CPC_STOPSIZE_1   1U
#define OTELNET_CPC_STOPSIZE_2   2U
#define OTELNET_CPC_STOPSIZE_1_5 3U

#define OTELNET_CPC_CONTROL_FLOW_REQUEST         0U
#define OTELNET_CPC_CONTROL_FLOW_NONE            1U
#define OTELNET_CPC_CONTROL_FLOW_XONXOFF         2U
#define OTELNET_CPC_CONTROL_FLOW_HARDWARE        3U
#define OTELNET_CPC_CONTROL_BREAK_REQUEST        4U
#define OTELNET_CPC_CONTROL_BREAK_ON             5U
#define OTELNET_CPC_CONTROL_BREAK_OFF            6U
#define OTELNET_CPC_CONTROL_DTR_REQUEST          7U
#define OTELNET_CPC_CONTROL_DTR_ON               8U
#define OTELNET_CPC_CONTROL_DTR_OFF              9U
#define OTELNET_CPC_CONTROL_RTS_REQUEST          10U
#define OTELNET_CPC_CONTROL_RTS_ON               11U
#define OTELNET_CPC_CONTROL_RTS_OFF              12U
#define OTELNET_CPC_CONTROL_INFLOW_REQUEST       13U
#define OTELNET_CPC_CONTROL_INFLOW_NONE          14U
#define OTELNET_CPC_CONTROL_INFLOW_XONXOFF       15U
#define OTELNET_CPC_CONTROL_INFLOW_HARDWARE      16U
#define OTELNET_CPC_CONTROL_FLOW_DCD             17U
#define OTELNET_CPC_CONTROL_INFLOW_DTR           18U
#define OTELNET_CPC_CONTROL_FLOW_DSR             19U

#define OTELNET_CPC_LINESTATE_TIMEOUT 0x80U /**< Time-out error. */
#define OTELNET_CPC_LINESTATE_TSRE    0x40U /**< Transfer shift register empty. */
#define OTELNET_CPC_LINESTATE_THRE    0x20U /**< Transfer holding register empty. */
#define OTELNET_CPC_LINESTATE_BREAK   0x10U /**< Break-detect error. */
#define OTELNET_CPC_LINESTATE_FRAMING 0x08U /**< Framing error. */
#define OTELNET_CPC_LINESTATE_PARITY  0x04U /**< Parity error. */
#define OTELNET_CPC_LINESTATE_OVERRUN 0x02U /**< Overrun error. */
#define OTELNET_CPC_LINESTATE_DATA    0x01U /**< Data ready. */

#define OTELNET_CPC_MODEMSTATE_CD    0x80U /**< Receive line signal detect (carrier). */
#define OTELNET_CPC_MODEMSTATE_RI    0x40U /**< Ring indicator. */
#define OTELNET_CPC_MODEMSTATE_DSR   0x20U /**< Data-set-ready signal state. */
#define OTELNET_CPC_MODEMSTATE_CTS   0x10U /**< Clear-to-send signal state. */
#define OTELNET_CPC_MODEMSTATE_DCD   0x08U /**< Delta receive line signal detect. */
#define OTELNET_CPC_MODEMSTATE_TERI  0x04U /**< Trailing-edge ring detector. */
#define OTELNET_CPC_MODEMSTATE_DDSR  0x02U /**< Delta data-set-ready. */
#define OTELNET_CPC_MODEMSTATE_DCTS  0x01U /**< Delta clear-to-send. */

#define OTELNET_CPC_PURGE_RX   1U /**< Purge the access server's receive buffer. */
#define OTELNET_CPC_PURGE_TX   2U /**< Purge the access server's transmit buffer. */
#define OTELNET_CPC_PURGE_BOTH 3U /**< Purge both. */
/** @} */

/** @defgroup OTelnet_Sub_Auth AUTHENTICATION codes (RFC 2941 and the IANA registry)
 *  @brief Named only: OpenTelnet refuses the option.
 *  @{
 */
#define OTELNET_AUTH_IS    0U
#define OTELNET_AUTH_SEND  1U
#define OTELNET_AUTH_REPLY 2U
#define OTELNET_AUTH_NAME  3U

#define OTELNET_AUTH_TYPE_NULL         0U
#define OTELNET_AUTH_TYPE_KERBEROS_V4  1U
#define OTELNET_AUTH_TYPE_KERBEROS_V5  2U
#define OTELNET_AUTH_TYPE_SPX          3U
#define OTELNET_AUTH_TYPE_MINK         4U
#define OTELNET_AUTH_TYPE_SRP          5U
#define OTELNET_AUTH_TYPE_RSA          6U
#define OTELNET_AUTH_TYPE_SSL          7U
#define OTELNET_AUTH_TYPE_LOKI         10U
#define OTELNET_AUTH_TYPE_SSA          11U
#define OTELNET_AUTH_TYPE_KEA_SJ       12U
#define OTELNET_AUTH_TYPE_KEA_SJ_INTEG 13U
#define OTELNET_AUTH_TYPE_DSS          14U
#define OTELNET_AUTH_TYPE_NTLM         15U

#define OTELNET_AUTH_KRB4_AUTH           0U /**< KERBEROS_V4 (RFC 1411). */
#define OTELNET_AUTH_KRB4_REJECT         1U
#define OTELNET_AUTH_KRB4_ACCEPT         2U
#define OTELNET_AUTH_KRB4_CHALLENGE      3U
#define OTELNET_AUTH_KRB4_RESPONSE       4U
#define OTELNET_AUTH_KRB4_FORWARD        5U
#define OTELNET_AUTH_KRB4_FORWARD_ACCEPT 6U
#define OTELNET_AUTH_KRB4_FORWARD_REJECT 7U
#define OTELNET_AUTH_KRB4_EXP            8U
#define OTELNET_AUTH_KRB4_PARAMS         9U

#define OTELNET_AUTH_KRB5_AUTH           0U /**< KERBEROS_V5 (RFC 2942). */
#define OTELNET_AUTH_KRB5_REJECT         1U
#define OTELNET_AUTH_KRB5_ACCEPT         2U
#define OTELNET_AUTH_KRB5_RESPONSE       3U
#define OTELNET_AUTH_KRB5_FORWARD        4U
#define OTELNET_AUTH_KRB5_FORWARD_ACCEPT 5U
#define OTELNET_AUTH_KRB5_FORWARD_REJECT 6U

#define OTELNET_AUTH_SRP_AUTH      0U /**< SRP (RFC 2944). */
#define OTELNET_AUTH_SRP_REJECT    1U
#define OTELNET_AUTH_SRP_ACCEPT    2U
#define OTELNET_AUTH_SRP_CHALLENGE 3U
#define OTELNET_AUTH_SRP_RESPONSE  4U
#define OTELNET_AUTH_SRP_EXP       8U
#define OTELNET_AUTH_SRP_PARAMS    9U

#define OTELNET_AUTH_KEA_CERTA_RA                1U /**< KEA_SJ, KEA_SJ_INTEG (RFC 2951). */
#define OTELNET_AUTH_KEA_CERTB_RB_IVB_NONCEB     2U
#define OTELNET_AUTH_KEA_IVA_RESPONSEB_NONCEA    3U
#define OTELNET_AUTH_KEA_RESPONSEA               4U

#define OTELNET_AUTH_DSS_INITIALIZE     1U /**< DSS (RFC 2943). */
#define OTELNET_AUTH_DSS_TOKENBA        2U
#define OTELNET_AUTH_DSS_CERTA_TOKENAB  3U
#define OTELNET_AUTH_DSS_CERTB_TOKENBA2 4U
/** @} */

/** @defgroup OTelnet_Sub_Encrypt ENCRYPT codes (RFC 2946 and the IANA registry)
 *  @brief Named only: OpenTelnet refuses the option.
 *  @{
 */
#define OTELNET_ENCRYPT_IS            0U
#define OTELNET_ENCRYPT_SUPPORT       1U
#define OTELNET_ENCRYPT_REPLY         2U
#define OTELNET_ENCRYPT_START         3U
#define OTELNET_ENCRYPT_END           4U
#define OTELNET_ENCRYPT_REQUEST_START 5U
#define OTELNET_ENCRYPT_REQUEST_END   6U
#define OTELNET_ENCRYPT_ENC_KEYID     7U
#define OTELNET_ENCRYPT_DEC_KEYID     8U

#define OTELNET_ENCRYPT_TYPE_NULL           0U
#define OTELNET_ENCRYPT_TYPE_DES_CFB64      1U
#define OTELNET_ENCRYPT_TYPE_DES_OFB64      2U
#define OTELNET_ENCRYPT_TYPE_DES3_CFB64     3U
#define OTELNET_ENCRYPT_TYPE_DES3_OFB64     4U
#define OTELNET_ENCRYPT_TYPE_CAST5_40_CFB64 8U
#define OTELNET_ENCRYPT_TYPE_CAST5_40_OFB64 9U
#define OTELNET_ENCRYPT_TYPE_CAST128_CFB64  10U
#define OTELNET_ENCRYPT_TYPE_CAST128_OFB64  11U
#define OTELNET_ENCRYPT_TYPE_AES_CCM        12U

#define OTELNET_ENCRYPT_CFB64_IV     1U /**< The CFB64 types (RFC 2952, 2947, 2950). */
#define OTELNET_ENCRYPT_CFB64_IV_OK  2U
#define OTELNET_ENCRYPT_CFB64_IV_BAD 3U
#define OTELNET_ENCRYPT_OFB64_IV     1U /**< The OFB64 types (RFC 2953, 2948, 2949). */
#define OTELNET_ENCRYPT_OFB64_IV_OK  2U
#define OTELNET_ENCRYPT_OFB64_IV_BAD 3U
/** @} */

/** @brief The name the lookups give a code that has none. */
#define OTELNET_UNASSIGNED "UNASSIGNED"

/*=======================================================================================
 * Public Function Prototypes
 *=======================================================================================*/

/**
 * @brief A command's mnemonic ("IAC", "WILL", "EOR", ...).
 * @param[in] cmd  Command byte.
 * @return Its name, or @c OTELNET_UNASSIGNED for 0..235.
 */
const char *otelnet_command_name(uint8_t cmd);

/**
 * @brief An option's name in the IANA registry ("Binary Transmission", "Echo", ...).
 * @param[in] opt  Option code.
 * @return Its name, or @c OTELNET_UNASSIGNED for 50..137 and 141..254.
 */
const char *otelnet_option_name(uint8_t opt);

/**
 * @brief An SLC function's name ("SLC_IP", ...), RFC 1184 section 1.
 * @param[in] function  SLC function code.
 * @return Its name, or @c OTELNET_UNASSIGNED outside 1..30.
 */
const char *otelnet_slc_name(uint8_t function);

/**
 * @brief An AUTHENTICATION type's name in the IANA registry ("KERBEROS_V5", ...).
 * @param[in] type  Authentication type.
 * @return Its name, or @c OTELNET_UNASSIGNED for 8, 9 and above 15.
 */
const char *otelnet_auth_type_name(uint8_t type);

/**
 * @brief An ENCRYPT type's name in the IANA registry ("DES_CFB64", ...).
 * @param[in] type  Encryption type.
 * @return Its name, or @c OTELNET_UNASSIGNED for 5..7 and above 12.
 */
const char *otelnet_encrypt_type_name(uint8_t type);

#ifdef __cplusplus
}
#endif

#endif /* OTELNET_OPCODES_H */

/*################################### END OF FILE ######################################*/
