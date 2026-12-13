/**
 * @file modopenlibcli.c
 * @brief MicroPython user C module @c openlibcli: the OpenLibCLI engine compiled into the
 *        firmware (USER_C_MODULES; the engine is the repository's cli/).
 *
 * Python is called back for the transport, the commands and the periodic callback. An
 * exception must not unwind through the engine's C frames, which would leave the engine
 * half-way through an operation, so every such call runs under nlr_push(): the engine
 * gets an error result, and the exception is raised to Python once the engine call
 * returns.
 *
 * Transport object:
 *   available() -> int    bytes waiting (any positive count), 0 for none, negative on error
 *   read() -> int         one byte, 0..255 (called only after available() > 0); anything
 *                         else, None included, ends the session
 *   write(data: bytes)    bytes written, or None for all of them; negative on error
 *                         (bytes, not str: the engine may cut text inside a UTF-8 character)
 */

#include <string.h>

#include "py/runtime.h"
#include "py/obj.h"
#include "py/objstr.h"
#include "py/mphal.h"
#include "cli.h"
#include "cli_version.h"

#if !CLI_ENABLE_COMMAND_CONTEXT
#error "openlibcli needs CLI_ENABLE_COMMAND_CONTEXT (commands with a context)"
#endif

typedef struct _mp_obj_cli_session_t {
    mp_obj_base_t base;
    cli_struct_t *cli;
    cli_cmd_struct_t *cmd_pool;
    mp_obj_t transport;
    mp_obj_t userdata;
    mp_obj_t periodic_callback;
    mp_obj_t pending_exc;    /* raised once the engine call returns; MP_OBJ_NULL: none */
    mp_uint_t clock_last_ms; /* mp_hal_ticks_ms() at the previous clock reading */
    uint64_t clock_ms;       /* milliseconds since the session was created */
} mp_obj_cli_session_t;

/* A command's context: the session and the Python handler it runs. It is referenced from
 * the command pool, which the garbage collector scans, so it lives as long as the session. */
typedef struct {
    mp_obj_cli_session_t *session;
    mp_obj_t handler;
} olc_command_t;

extern const mp_obj_type_t openlibcli_session_type;

/* ── Exceptions from Python callbacks ─────────────────────────────────────────────────── */

static void olc_keep_exception(mp_obj_cli_session_t *self, void *exc) {
    if (self->pending_exc == MP_OBJ_NULL) {
        self->pending_exc = MP_OBJ_FROM_PTR(exc);
    }
}

/* Raise the exception a callback raised during the last engine call, if any. */
static void olc_raise_pending(mp_obj_cli_session_t *self) {
    mp_obj_t exc = self->pending_exc;

    if (exc != MP_OBJ_NULL) {
        self->pending_exc = MP_OBJ_NULL;
        nlr_raise(exc);
    }
}

/* ── Transport ────────────────────────────────────────────────────────────────────────── */

static cli_transport_ret_t transport_available_cb(void *ctx) {
    mp_obj_cli_session_t *self = (mp_obj_cli_session_t *)ctx;
    cli_transport_ret_t result;
    nlr_buf_t nlr;

    if (nlr_push(&nlr) == 0) {
        mp_obj_t res = mp_call_function_0(mp_load_attr(self->transport, MP_QSTR_available));
        mp_int_t waiting = (res == mp_const_none) ? 0 : mp_obj_get_int(res);

        if (waiting > 0) {
            result = 1;
        } else if (waiting < 0) {
            result = -1;
        } else {
            result = 0;
        }
        nlr_pop();
    } else {
        olc_keep_exception(self, nlr.ret_val);
        result = -1;
    }

    return result;
}

static cli_transport_ret_t transport_read_cb(void *ctx) {
    mp_obj_cli_session_t *self = (mp_obj_cli_session_t *)ctx;
    cli_transport_ret_t result;
    nlr_buf_t nlr;

    if (nlr_push(&nlr) == 0) {
        mp_obj_t res = mp_call_function_0(mp_load_attr(self->transport, MP_QSTR_read));
        mp_int_t byte = (res == mp_const_none) ? -1 : mp_obj_get_int(res);

        result = (byte >= 0 && byte <= 255) ? (cli_transport_ret_t)byte : -1;
        nlr_pop();
    } else {
        olc_keep_exception(self, nlr.ret_val);
        result = -1;
    }

    return result;
}

static cli_transport_ret_t transport_write_cb(void *ctx, const uint8_t *buf,
                                              cli_transport_buflen_t len) {
    mp_obj_cli_session_t *self = (mp_obj_cli_session_t *)ctx;
    cli_transport_ret_t result;
    nlr_buf_t nlr;

    if (nlr_push(&nlr) == 0) {
        mp_obj_t data = mp_obj_new_bytes(buf, (size_t)len);
        mp_obj_t res = mp_call_function_1(mp_load_attr(self->transport, MP_QSTR_write), data);
        mp_int_t written = (res == mp_const_none) ? (mp_int_t)len : mp_obj_get_int(res);

        result = (written >= 0 && written <= (mp_int_t)len) ? (cli_transport_ret_t)written : -1;
        nlr_pop();
    } else {
        olc_keep_exception(self, nlr.ret_val);
        result = -1;
    }

    return result;
}

/* ── Clock ────────────────────────────────────────────────────────────────────────────── */

/* Monotonic seconds for the engine: mp_hal_ticks_ms() wraps around, the sum of its steps
 * (taken modulo the width of mp_uint_t) does not. */
static uint32_t olc_clock_seconds(void *ctx) {
    mp_obj_cli_session_t *self = (mp_obj_cli_session_t *)ctx;
    mp_uint_t now = mp_hal_ticks_ms();

    self->clock_ms += (mp_uint_t)(now - self->clock_last_ms);
    self->clock_last_ms = now;

    return (uint32_t)(self->clock_ms / 1000U);
}

/* ── Engine callbacks ─────────────────────────────────────────────────────────────────── */

static int8_t periodic_trampoline(cli_struct_t *cli) {
    mp_obj_cli_session_t *self = (mp_obj_cli_session_t *)cli_get_userdata(cli);
    int8_t rc = CLI_OK;
    nlr_buf_t nlr;

    if (self != NULL && self->periodic_callback != mp_const_none) {
        if (nlr_push(&nlr) == 0) {
            mp_obj_t res = mp_call_function_1(self->periodic_callback, MP_OBJ_FROM_PTR(self));

            rc = (res == mp_const_none) ? CLI_OK : (int8_t)mp_obj_get_int(res);
            nlr_pop();
        } else {
            olc_keep_exception(self, nlr.ret_val);
            rc = CLI_ERR;
        }
    }

    return rc;
}

/* Every command runs here; its context says which Python handler to call. */
static int8_t command_trampoline(cli_struct_t *cli, const char *cmd, cli_argc_t argc,
                                 const char *argv[], void *context) {
    olc_command_t *command = (olc_command_t *)context;
    mp_obj_cli_session_t *self = command->session;
    int8_t rc;
    nlr_buf_t nlr;

    (void)cli;
    if (nlr_push(&nlr) == 0) {
        mp_obj_t call_args[4];
        mp_obj_t res;

        call_args[0] = MP_OBJ_FROM_PTR(self);
        call_args[1] = mp_obj_new_str(cmd, strlen(cmd));
        call_args[2] = mp_obj_new_int(argc);
        call_args[3] = mp_obj_new_list(0, NULL);
        for (cli_argc_t i = 0; i < argc; i++) {
            mp_obj_list_append(call_args[3], mp_obj_new_str(argv[i], strlen(argv[i])));
        }
        res = mp_call_function_n_kw(command->handler, 4, 0, call_args);
        rc = (res == mp_const_none) ? CLI_OK : (int8_t)mp_obj_get_int(res);
        nlr_pop();
    } else {
        olc_keep_exception(self, nlr.ret_val);
        rc = CLI_ERR;
    }

    return rc;
}

/* ── Session(hostname, transport, cmd_pool_size=64) ───────────────────────────────────── */

static mp_obj_t session_make_new(const mp_obj_type_t *type, size_t n_args, size_t n_kw,
                                 const mp_obj_t *args) {
    mp_obj_cli_session_t *self;
    const char *hostname;
    mp_int_t pool_size = 64;
    cli_transport_struct_t transport;

    mp_arg_check_num(n_args, n_kw, 2, 3, false);
    hostname = mp_obj_str_get_str(args[0]);
    if (n_args >= 3) {
        pool_size = mp_obj_get_int(args[2]);
    }
    if (pool_size <= 0) {
        mp_raise_ValueError(MP_ERROR_TEXT("cmd_pool_size must be positive"));
    }

    self = mp_obj_malloc(mp_obj_cli_session_t, type);
    self->transport = args[1];
    self->userdata = mp_const_none;
    self->periodic_callback = mp_const_none;
    self->pending_exc = MP_OBJ_NULL;
    self->cli = m_new0(cli_struct_t, 1);
    self->cmd_pool = m_new0(cli_cmd_struct_t, (size_t)pool_size);

    (void)memset(&transport, 0, sizeof(transport));
    transport.kind = CLI_TRANSPORT_SERIAL;
    transport.available = transport_available_cb;
    transport.read = transport_read_cb;
    transport.write = transport_write_cb;
    transport.ctx = self;

    cli_init(self->cli, hostname, &transport, NULL, self->cmd_pool, (cli_poolsize_t)pool_size);
    cli_set_userdata(self->cli, self);
    cli_set_exit_root_policy(self->cli, CLI_EXIT_ROOT_POLICY_RESET_SESSION);
    cli_set_quit_policy(self->cli, CLI_QUIT_POLICY_RESET_SESSION);
    self->clock_last_ms = mp_hal_ticks_ms();
    self->clock_ms = 0U;
    cli_set_time_source(self->cli, olc_clock_seconds, self);

    return MP_OBJ_FROM_PTR(self);
}

/* ── Lifecycle ────────────────────────────────────────────────────────────────────────── */

static mp_obj_t session_cli_start(mp_obj_t self_in) {
    mp_obj_cli_session_t *self = MP_OBJ_TO_PTR(self_in);

    cli_start(self->cli);
    olc_raise_pending(self);
    return mp_const_none;
}
static MP_DEFINE_CONST_FUN_OBJ_1(session_cli_start_obj, session_cli_start);

static mp_obj_t session_cli_session_engine(mp_obj_t self_in) {
    mp_obj_cli_session_t *self = MP_OBJ_TO_PTR(self_in);
    int8_t rc = cli_session_engine(self->cli);

    olc_raise_pending(self);
    return mp_obj_new_int(rc);
}
static MP_DEFINE_CONST_FUN_OBJ_1(session_cli_session_engine_obj, session_cli_session_engine);

static mp_obj_t session_cli_done(mp_obj_t self_in) {
    mp_obj_cli_session_t *self = MP_OBJ_TO_PTR(self_in);

    cli_done(self->cli);
    olc_raise_pending(self);
    return mp_const_none;
}
static MP_DEFINE_CONST_FUN_OBJ_1(session_cli_done_obj, session_cli_done);

/* The memory is the garbage collector's: freeing a session is ending it. */
static MP_DEFINE_CONST_FUN_OBJ_1(session_cli_free_obj, session_cli_done);

static mp_obj_t session_cli_get_session_state(mp_obj_t self_in) {
    mp_obj_cli_session_t *self = MP_OBJ_TO_PTR(self_in);

    return mp_obj_new_int(cli_get_session_state(self->cli));
}
static MP_DEFINE_CONST_FUN_OBJ_1(session_cli_get_session_state_obj, session_cli_get_session_state);

/* ── Commands ─────────────────────────────────────────────────────────────────────────── */

static mp_obj_t session_cli_add_builtin_commands(mp_obj_t self_in) {
    mp_obj_cli_session_t *self = MP_OBJ_TO_PTR(self_in);
    int8_t rc = cli_add_builtin_cmds(self->cli);

    olc_raise_pending(self);
    return mp_obj_new_int(rc);
}
static MP_DEFINE_CONST_FUN_OBJ_1(session_cli_add_builtin_commands_obj,
                                 session_cli_add_builtin_commands);

/* cli_add_command(parent, name, handler, privilege, mode, help): handler(session, cmd, argc,
 * argv) -> int or None (CLI_OK); None for a submenu without a handler. help may be None. */
static mp_obj_t session_cli_add_command(size_t n_args, const mp_obj_t *args) {
    mp_obj_cli_session_t *self = MP_OBJ_TO_PTR(args[0]);
    cli_cmd_handle_t parent = (cli_cmd_handle_t)mp_obj_get_int(args[1]);
    const char *name = mp_obj_str_get_str(args[2]);
    mp_obj_t handler = args[3];
    cli_priv_t privilege = (cli_priv_t)mp_obj_get_int(args[4]);
    cli_mode_t mode = (cli_mode_t)mp_obj_get_int(args[5]);
    const char *help = (args[6] == mp_const_none) ? NULL : mp_obj_str_get_str(args[6]);
    cli_cmd_handle_t handle;

    (void)n_args;
    if (handler == mp_const_none) {
        handle = cli_add_command(self->cli, parent, name, NULL, privilege, mode, help);
    } else {
        olc_command_t *command;

        if (!mp_obj_is_callable(handler)) {
            mp_raise_TypeError(MP_ERROR_TEXT("handler must be callable or None"));
        }
        command = m_new_obj(olc_command_t);
        command->session = self;
        command->handler = handler;
        handle = cli_add_command_ctx(self->cli, parent, name, command_trampoline, command,
                                     privilege, mode, help);
    }
    olc_raise_pending(self); /* a full pool is reported through the transport */
    return mp_obj_new_int(handle);
}
static MP_DEFINE_CONST_FUN_OBJ_VAR_BETWEEN(session_cli_add_command_obj, 7, 7,
                                           session_cli_add_command);

/* ── Output ───────────────────────────────────────────────────────────────────────────── */

static mp_obj_t session_cli_print(mp_obj_t self_in, mp_obj_t msg_in) {
    mp_obj_cli_session_t *self = MP_OBJ_TO_PTR(self_in);
    int written = cli_print(self->cli, "%s", mp_obj_str_get_str(msg_in));

    olc_raise_pending(self);
    return mp_obj_new_int(written);
}
static MP_DEFINE_CONST_FUN_OBJ_2(session_cli_print_obj, session_cli_print);

/* cli_write(text): the same as cli_print(text). */
static MP_DEFINE_CONST_FUN_OBJ_2(session_cli_write_obj, session_cli_print);

static mp_obj_t session_cli_println(mp_obj_t self_in, mp_obj_t msg_in) {
    mp_obj_cli_session_t *self = MP_OBJ_TO_PTR(self_in);
    int written = cli_println(self->cli, "%s", mp_obj_str_get_str(msg_in));

    olc_raise_pending(self);
    return mp_obj_new_int(written);
}
static MP_DEFINE_CONST_FUN_OBJ_2(session_cli_println_obj, session_cli_println);

static mp_obj_t session_cli_error(mp_obj_t self_in, mp_obj_t msg_in) {
    mp_obj_cli_session_t *self = MP_OBJ_TO_PTR(self_in);
    int written = cli_error(self->cli, "%s", mp_obj_str_get_str(msg_in));

    olc_raise_pending(self);
    return mp_obj_new_int(written);
}
static MP_DEFINE_CONST_FUN_OBJ_2(session_cli_error_obj, session_cli_error);

/* ── Configuration ────────────────────────────────────────────────────────────────────── */

static mp_obj_t session_cli_set_hostname(mp_obj_t self_in, mp_obj_t hostname_in) {
    mp_obj_cli_session_t *self = MP_OBJ_TO_PTR(self_in);
    int8_t rc = cli_set_hostname(self->cli, mp_obj_str_get_str(hostname_in));

    olc_raise_pending(self);
    return mp_obj_new_int(rc);
}
static MP_DEFINE_CONST_FUN_OBJ_2(session_cli_set_hostname_obj, session_cli_set_hostname);

static mp_obj_t session_cli_set_banner(mp_obj_t self_in, mp_obj_t banner_in) {
    mp_obj_cli_session_t *self = MP_OBJ_TO_PTR(self_in);

    return mp_obj_new_int(cli_set_banner(self->cli, mp_obj_str_get_str(banner_in)));
}
static MP_DEFINE_CONST_FUN_OBJ_2(session_cli_set_banner_obj, session_cli_set_banner);

static mp_obj_t session_cli_set_enable_secret(mp_obj_t self_in, mp_obj_t secret_in) {
    mp_obj_cli_session_t *self = MP_OBJ_TO_PTR(self_in);

    return mp_obj_new_int(cli_set_enable_secret(self->cli, mp_obj_str_get_str(secret_in)));
}
static MP_DEFINE_CONST_FUN_OBJ_2(session_cli_set_enable_secret_obj,
                                 session_cli_set_enable_secret);

static mp_obj_t session_cli_set_mode_name(mp_obj_t self_in, mp_obj_t mode_in, mp_obj_t name_in) {
    mp_obj_cli_session_t *self = MP_OBJ_TO_PTR(self_in);
    int8_t rc = cli_set_mode_name(self->cli, (cli_mode_t)mp_obj_get_int(mode_in),
                                  mp_obj_str_get_str(name_in));

    olc_raise_pending(self);
    return mp_obj_new_int(rc);
}
static MP_DEFINE_CONST_FUN_OBJ_3(session_cli_set_mode_name_obj, session_cli_set_mode_name);

static mp_obj_t session_cli_set_idle_timeout(mp_obj_t self_in, mp_obj_t seconds_in) {
    mp_obj_cli_session_t *self = MP_OBJ_TO_PTR(self_in);

    cli_set_idle_timeout(self->cli, (uint32_t)mp_obj_get_int(seconds_in));
    return mp_const_none;
}
static MP_DEFINE_CONST_FUN_OBJ_2(session_cli_set_idle_timeout_obj, session_cli_set_idle_timeout);

static mp_obj_t session_cli_set_idle_timeout_mode(mp_obj_t self_in, mp_obj_t mode_in) {
    mp_obj_cli_session_t *self = MP_OBJ_TO_PTR(self_in);

    cli_set_idle_timeout_mode(self->cli, (cli_idle_timeout_mode_enum_t)mp_obj_get_int(mode_in));
    return mp_const_none;
}
static MP_DEFINE_CONST_FUN_OBJ_2(session_cli_set_idle_timeout_mode_obj,
                                 session_cli_set_idle_timeout_mode);

static mp_obj_t session_cli_set_exit_root_policy(mp_obj_t self_in, mp_obj_t policy_in) {
    mp_obj_cli_session_t *self = MP_OBJ_TO_PTR(self_in);

    cli_set_exit_root_policy(self->cli, (cli_exit_root_policy_enum_t)mp_obj_get_int(policy_in));
    return mp_const_none;
}
static MP_DEFINE_CONST_FUN_OBJ_2(session_cli_set_exit_root_policy_obj,
                                 session_cli_set_exit_root_policy);

static mp_obj_t session_cli_set_quit_policy(mp_obj_t self_in, mp_obj_t policy_in) {
    mp_obj_cli_session_t *self = MP_OBJ_TO_PTR(self_in);

    cli_set_quit_policy(self->cli, (cli_quit_policy_enum_t)mp_obj_get_int(policy_in));
    return mp_const_none;
}
static MP_DEFINE_CONST_FUN_OBJ_2(session_cli_set_quit_policy_obj, session_cli_set_quit_policy);

static mp_obj_t session_cli_set_ansi_supported(mp_obj_t self_in, mp_obj_t enabled_in) {
    mp_obj_cli_session_t *self = MP_OBJ_TO_PTR(self_in);

    cli_set_ansi_supported(self->cli, mp_obj_is_true(enabled_in));
    return mp_const_none;
}
static MP_DEFINE_CONST_FUN_OBJ_2(session_cli_set_ansi_supported_obj,
                                 session_cli_set_ansi_supported);

static mp_obj_t session_cli_set_terminal_width(mp_obj_t self_in, mp_obj_t columns_in) {
    mp_obj_cli_session_t *self = MP_OBJ_TO_PTR(self_in);

    cli_set_terminal_width(self->cli, (uint16_t)mp_obj_get_int(columns_in));
    olc_raise_pending(self); /* the line being edited may be redrawn */
    return mp_const_none;
}
static MP_DEFINE_CONST_FUN_OBJ_2(session_cli_set_terminal_width_obj,
                                 session_cli_set_terminal_width);

static mp_obj_t session_cli_get_terminal_width(mp_obj_t self_in) {
    mp_obj_cli_session_t *self = MP_OBJ_TO_PTR(self_in);

    return mp_obj_new_int(cli_get_terminal_width(self->cli));
}
static MP_DEFINE_CONST_FUN_OBJ_1(session_cli_get_terminal_width_obj,
                                 session_cli_get_terminal_width);

static mp_obj_t session_cli_set_periodic_cb(mp_obj_t self_in, mp_obj_t cb_in) {
    mp_obj_cli_session_t *self = MP_OBJ_TO_PTR(self_in);

    if (cb_in != mp_const_none && !mp_obj_is_callable(cb_in)) {
        mp_raise_TypeError(MP_ERROR_TEXT("callback must be callable or None"));
    }
    self->periodic_callback = cb_in;
    cli_set_periodic_cb(self->cli, (cb_in == mp_const_none) ? NULL : periodic_trampoline);
    return mp_const_none;
}
static MP_DEFINE_CONST_FUN_OBJ_2(session_cli_set_periodic_cb_obj, session_cli_set_periodic_cb);

static mp_obj_t session_cli_set_periodic_interval(mp_obj_t self_in, mp_obj_t seconds_in) {
    mp_obj_cli_session_t *self = MP_OBJ_TO_PTR(self_in);

    cli_set_periodic_interval(self->cli, (uint32_t)mp_obj_get_int(seconds_in));
    return mp_const_none;
}
static MP_DEFINE_CONST_FUN_OBJ_2(session_cli_set_periodic_interval_obj,
                                 session_cli_set_periodic_interval);

static mp_obj_t session_cli_set_userdata(mp_obj_t self_in, mp_obj_t data_in) {
    mp_obj_cli_session_t *self = MP_OBJ_TO_PTR(self_in);

    self->userdata = data_in; /* the engine's own user data stays this session */
    return mp_const_none;
}
static MP_DEFINE_CONST_FUN_OBJ_2(session_cli_set_userdata_obj, session_cli_set_userdata);

static mp_obj_t session_cli_get_userdata(mp_obj_t self_in) {
    mp_obj_cli_session_t *self = MP_OBJ_TO_PTR(self_in);

    return self->userdata;
}
static MP_DEFINE_CONST_FUN_OBJ_1(session_cli_get_userdata_obj, session_cli_get_userdata);

/* ── Authentication ───────────────────────────────────────────────────────────────────── */

static mp_obj_t session_cli_add_user(size_t n_args, const mp_obj_t *args) {
    mp_obj_cli_session_t *self = MP_OBJ_TO_PTR(args[0]);
    int8_t rc = cli_add_user(self->cli, mp_obj_str_get_str(args[1]), mp_obj_str_get_str(args[2]),
                             (cli_priv_t)mp_obj_get_int(args[3]));

    (void)n_args;
    return mp_obj_new_int(rc);
}
static MP_DEFINE_CONST_FUN_OBJ_VAR_BETWEEN(session_cli_add_user_obj, 4, 4, session_cli_add_user);

static mp_obj_t session_cli_require_authorization(mp_obj_t self_in, mp_obj_t require_in) {
    mp_obj_cli_session_t *self = MP_OBJ_TO_PTR(self_in);

    cli_require_authorization(self->cli, mp_obj_is_true(require_in));
    return mp_const_none;
}
static MP_DEFINE_CONST_FUN_OBJ_2(session_cli_require_authorization_obj,
                                 session_cli_require_authorization);

static mp_obj_t session_cli_set_auth_failure_mode(mp_obj_t self_in, mp_obj_t mode_in) {
    mp_obj_cli_session_t *self = MP_OBJ_TO_PTR(self_in);

    cli_set_auth_failure_mode(self->cli, (cli_auth_failure_mode_enum_t)mp_obj_get_int(mode_in));
    return mp_const_none;
}
static MP_DEFINE_CONST_FUN_OBJ_2(session_cli_set_auth_failure_mode_obj,
                                 session_cli_set_auth_failure_mode);

/* ── Mode / Privilege ─────────────────────────────────────────────────────────────────── */

static mp_obj_t session_cli_set_mode(mp_obj_t self_in, mp_obj_t mode_in) {
    mp_obj_cli_session_t *self = MP_OBJ_TO_PTR(self_in);
    int8_t rc = cli_set_mode(self->cli, (cli_mode_t)mp_obj_get_int(mode_in));

    olc_raise_pending(self); /* the mode change may redraw the prompt */
    return mp_obj_new_int(rc);
}
static MP_DEFINE_CONST_FUN_OBJ_2(session_cli_set_mode_obj, session_cli_set_mode);

static mp_obj_t session_cli_set_privilege(mp_obj_t self_in, mp_obj_t priv_in) {
    mp_obj_cli_session_t *self = MP_OBJ_TO_PTR(self_in);

    cli_set_privilege(self->cli, (cli_priv_t)mp_obj_get_int(priv_in));
    olc_raise_pending(self);
    return mp_const_none;
}
static MP_DEFINE_CONST_FUN_OBJ_2(session_cli_set_privilege_obj, session_cli_set_privilege);

static mp_obj_t session_cli_get_mode(mp_obj_t self_in) {
    mp_obj_cli_session_t *self = MP_OBJ_TO_PTR(self_in);

    return mp_obj_new_int(cli_get_mode(self->cli));
}
static MP_DEFINE_CONST_FUN_OBJ_1(session_cli_get_mode_obj, session_cli_get_mode);

/* ── Type and module ──────────────────────────────────────────────────────────────────── */

static const mp_rom_map_elem_t session_locals_dict_table[] = {
    { MP_ROM_QSTR(MP_QSTR_cli_start), MP_ROM_PTR(&session_cli_start_obj) },
    { MP_ROM_QSTR(MP_QSTR_cli_session_engine), MP_ROM_PTR(&session_cli_session_engine_obj) },
    { MP_ROM_QSTR(MP_QSTR_cli_done), MP_ROM_PTR(&session_cli_done_obj) },
    { MP_ROM_QSTR(MP_QSTR_cli_free), MP_ROM_PTR(&session_cli_free_obj) },
    { MP_ROM_QSTR(MP_QSTR_cli_get_session_state), MP_ROM_PTR(&session_cli_get_session_state_obj) },
    { MP_ROM_QSTR(MP_QSTR_cli_add_builtin_commands), MP_ROM_PTR(&session_cli_add_builtin_commands_obj) },
    { MP_ROM_QSTR(MP_QSTR_cli_add_command), MP_ROM_PTR(&session_cli_add_command_obj) },
    { MP_ROM_QSTR(MP_QSTR_cli_print), MP_ROM_PTR(&session_cli_print_obj) },
    { MP_ROM_QSTR(MP_QSTR_cli_write), MP_ROM_PTR(&session_cli_write_obj) },
    { MP_ROM_QSTR(MP_QSTR_cli_println), MP_ROM_PTR(&session_cli_println_obj) },
    { MP_ROM_QSTR(MP_QSTR_cli_error), MP_ROM_PTR(&session_cli_error_obj) },
    { MP_ROM_QSTR(MP_QSTR_cli_set_hostname), MP_ROM_PTR(&session_cli_set_hostname_obj) },
    { MP_ROM_QSTR(MP_QSTR_cli_set_banner), MP_ROM_PTR(&session_cli_set_banner_obj) },
    { MP_ROM_QSTR(MP_QSTR_cli_set_enable_secret), MP_ROM_PTR(&session_cli_set_enable_secret_obj) },
    { MP_ROM_QSTR(MP_QSTR_cli_set_mode_name), MP_ROM_PTR(&session_cli_set_mode_name_obj) },
    { MP_ROM_QSTR(MP_QSTR_cli_set_idle_timeout), MP_ROM_PTR(&session_cli_set_idle_timeout_obj) },
    { MP_ROM_QSTR(MP_QSTR_cli_set_idle_timeout_mode), MP_ROM_PTR(&session_cli_set_idle_timeout_mode_obj) },
    { MP_ROM_QSTR(MP_QSTR_cli_set_exit_root_policy), MP_ROM_PTR(&session_cli_set_exit_root_policy_obj) },
    { MP_ROM_QSTR(MP_QSTR_cli_set_quit_policy), MP_ROM_PTR(&session_cli_set_quit_policy_obj) },
    { MP_ROM_QSTR(MP_QSTR_cli_set_ansi_supported), MP_ROM_PTR(&session_cli_set_ansi_supported_obj) },
    { MP_ROM_QSTR(MP_QSTR_cli_set_terminal_width), MP_ROM_PTR(&session_cli_set_terminal_width_obj) },
    { MP_ROM_QSTR(MP_QSTR_cli_get_terminal_width), MP_ROM_PTR(&session_cli_get_terminal_width_obj) },
    { MP_ROM_QSTR(MP_QSTR_cli_set_periodic_cb), MP_ROM_PTR(&session_cli_set_periodic_cb_obj) },
    { MP_ROM_QSTR(MP_QSTR_cli_set_periodic_interval), MP_ROM_PTR(&session_cli_set_periodic_interval_obj) },
    { MP_ROM_QSTR(MP_QSTR_cli_set_userdata), MP_ROM_PTR(&session_cli_set_userdata_obj) },
    { MP_ROM_QSTR(MP_QSTR_cli_get_userdata), MP_ROM_PTR(&session_cli_get_userdata_obj) },
    { MP_ROM_QSTR(MP_QSTR_cli_add_user), MP_ROM_PTR(&session_cli_add_user_obj) },
    { MP_ROM_QSTR(MP_QSTR_cli_require_authorization), MP_ROM_PTR(&session_cli_require_authorization_obj) },
    { MP_ROM_QSTR(MP_QSTR_cli_set_auth_failure_mode), MP_ROM_PTR(&session_cli_set_auth_failure_mode_obj) },
    { MP_ROM_QSTR(MP_QSTR_cli_set_mode), MP_ROM_PTR(&session_cli_set_mode_obj) },
    { MP_ROM_QSTR(MP_QSTR_cli_set_privilege), MP_ROM_PTR(&session_cli_set_privilege_obj) },
    { MP_ROM_QSTR(MP_QSTR_cli_get_mode), MP_ROM_PTR(&session_cli_get_mode_obj) },
};
static MP_DEFINE_CONST_DICT(session_locals_dict, session_locals_dict_table);

MP_DEFINE_CONST_OBJ_TYPE(
    openlibcli_session_type,
    MP_QSTR_Session,
    MP_TYPE_FLAG_NONE,
    make_new, session_make_new,
    locals_dict, &session_locals_dict
    );

static MP_DEFINE_STR_OBJ(openlibcli_engine_version_obj, CLI_VERSION_STRING);

/* The engine's own values (cli.h, cli_version.h), so they cannot drift from it. */
static const mp_rom_map_elem_t openlibcli_globals_table[] = {
    { MP_ROM_QSTR(MP_QSTR___name__), MP_ROM_QSTR(MP_QSTR_openlibcli) },
    { MP_ROM_QSTR(MP_QSTR_Session), MP_ROM_PTR(&openlibcli_session_type) },
    { MP_ROM_QSTR(MP_QSTR_ENGINE_VERSION), MP_ROM_PTR(&openlibcli_engine_version_obj) },
    { MP_ROM_QSTR(MP_QSTR_CLI_OK), MP_ROM_INT(CLI_OK) },
    { MP_ROM_QSTR(MP_QSTR_CLI_ERR), MP_ROM_INT(CLI_ERR) },
    { MP_ROM_QSTR(MP_QSTR_CLI_ERR_QUIT), MP_ROM_INT(CLI_ERR_QUIT) },
    { MP_ROM_QSTR(MP_QSTR_CLI_ERR_AUTH), MP_ROM_INT(CLI_ERR_AUTH) },
    { MP_ROM_QSTR(MP_QSTR_CLI_CMD_ROOT), MP_ROM_INT(CLI_CMD_ROOT) },
    { MP_ROM_QSTR(MP_QSTR_CLI_CMD_BUILTIN), MP_ROM_INT(CLI_CMD_BUILTIN) },
    { MP_ROM_QSTR(MP_QSTR_CLI_CMD_INVALID), MP_ROM_INT(CLI_CMD_INVALID) },
    { MP_ROM_QSTR(MP_QSTR_PRIV_USER), MP_ROM_INT(CLI_PRIV_USER) },
    { MP_ROM_QSTR(MP_QSTR_PRIV_PRIVILEGED), MP_ROM_INT(CLI_PRIV_PRIVILEGED) },
    { MP_ROM_QSTR(MP_QSTR_MODE_ANY), MP_ROM_INT(CLI_MODE_ANY) },
    { MP_ROM_QSTR(MP_QSTR_MODE_EXEC), MP_ROM_INT(CLI_MODE_EXEC) },
    { MP_ROM_QSTR(MP_QSTR_MODE_ENABLE), MP_ROM_INT(CLI_MODE_ENABLE) },
    { MP_ROM_QSTR(MP_QSTR_MODE_CONFIG), MP_ROM_INT(CLI_MODE_CONFIG) },
    { MP_ROM_QSTR(MP_QSTR_MODE_USER_BASE), MP_ROM_INT(CLI_MODE_USER_BASE) },
    { MP_ROM_QSTR(MP_QSTR_SESSION_INIT), MP_ROM_INT(CLI_SESSION_INIT) },
    { MP_ROM_QSTR(MP_QSTR_SESSION_SHOW_BANNER), MP_ROM_INT(CLI_SESSION_SHOW_BANNER) },
    { MP_ROM_QSTR(MP_QSTR_SESSION_RUN), MP_ROM_INT(CLI_SESSION_RUN) },
    { MP_ROM_QSTR(MP_QSTR_SESSION_STOP), MP_ROM_INT(CLI_SESSION_STOP) },
    { MP_ROM_QSTR(MP_QSTR_EXIT_ROOT_POLICY_CLOSE_SESSION), MP_ROM_INT(CLI_EXIT_ROOT_POLICY_CLOSE_SESSION) },
    { MP_ROM_QSTR(MP_QSTR_EXIT_ROOT_POLICY_RESET_SESSION), MP_ROM_INT(CLI_EXIT_ROOT_POLICY_RESET_SESSION) },
    { MP_ROM_QSTR(MP_QSTR_EXIT_ROOT_POLICY_IGNORE), MP_ROM_INT(CLI_EXIT_ROOT_POLICY_IGNORE) },
    { MP_ROM_QSTR(MP_QSTR_QUIT_POLICY_CLOSE_SESSION), MP_ROM_INT(CLI_QUIT_POLICY_CLOSE_SESSION) },
    { MP_ROM_QSTR(MP_QSTR_QUIT_POLICY_RESET_SESSION), MP_ROM_INT(CLI_QUIT_POLICY_RESET_SESSION) },
    { MP_ROM_QSTR(MP_QSTR_QUIT_POLICY_IGNORE), MP_ROM_INT(CLI_QUIT_POLICY_IGNORE) },
    { MP_ROM_QSTR(MP_QSTR_IDLE_TIMEOUT_MODE_CLOSE), MP_ROM_INT(CLI_IDLE_TIMEOUT_POLICY_CLOSE) },
    { MP_ROM_QSTR(MP_QSTR_IDLE_TIMEOUT_MODE_RESET_SESSION), MP_ROM_INT(CLI_IDLE_TIMEOUT_POLICY_RESET_SESSION) },
    { MP_ROM_QSTR(MP_QSTR_IDLE_TIMEOUT_MODE_IGNORE), MP_ROM_INT(CLI_IDLE_TIMEOUT_POLICY_IGNORE) },
    { MP_ROM_QSTR(MP_QSTR_AUTH_FAILURE_MODE_CLOSE), MP_ROM_INT(CLI_AUTH_FAILURE_MODE_CLOSE) },
    { MP_ROM_QSTR(MP_QSTR_AUTH_FAILURE_MODE_LOCKOUT), MP_ROM_INT(CLI_AUTH_FAILURE_MODE_LOCKOUT) },
};
static MP_DEFINE_CONST_DICT(openlibcli_globals, openlibcli_globals_table);

const mp_obj_module_t openlibcli_user_cmodule = {
    .base = { &mp_type_module },
    .globals = (mp_obj_dict_t *)&openlibcli_globals,
};

MP_REGISTER_MODULE(MP_QSTR_openlibcli, openlibcli_user_cmodule);
