/**
 * @file modopenlibcli.c
 * @brief MicroPython native module (.mpy) @c openlibcli: the OpenLibCLI engine as a
 *        dynamically loaded module (the engine is the repository's cli/).
 *
 * The same Session API as the firmware module (ports/micropython/modopenlibcli.c), with
 * one difference a native module cannot avoid: it cannot catch Python exceptions
 * (MicroPython's dynruntime has no nlr_push()). An exception raised in a transport method,
 * a command handler or the periodic callback therefore unwinds through the engine and
 * leaves the current engine call unfinished; the session should be ended (cli_done())
 * after one. The firmware module does not have this limit.
 *
 * Transport object:
 *   available() -> int    bytes waiting (any positive count), 0 for none, negative on error
 *   read() -> int         one byte, 0..255 (called only after available() > 0); anything
 *                         else, None included, ends the session
 *   write(data: bytes)    bytes written, or None for all of them; negative on error
 */

#include "py/dynruntime.h"
#include "cli.h"
#include "cli_version.h"

#if !CLI_ENABLE_COMMAND_CONTEXT
#error "openlibcli needs CLI_ENABLE_COMMAND_CONTEXT (commands with a context)"
#endif

typedef struct {
    mp_obj_base_t base;
    cli_struct_t *cli;
    cli_cmd_struct_t *cmd_pool;
    mp_obj_t transport;
    mp_obj_t userdata;
    mp_obj_t periodic_callback;
    mp_obj_t ticks_ms;    /* time.ticks_ms */
    mp_obj_t ticks_diff;  /* time.ticks_diff */
    mp_obj_t clock_last;  /* ticks_ms() at the previous clock reading */
    uint64_t clock_ms;    /* milliseconds since the session was created */
} session_t;

/* A command's context: the session and the Python handler it runs. It is referenced from
 * the command pool, which the garbage collector scans, so it lives as long as the session. */
typedef struct {
    session_t *session;
    mp_obj_t handler;
} olc_command_t;

mp_obj_full_type_t mp_type_openlibcli_session;

static mp_obj_t olc_call0(mp_obj_t fn) {
    return mp_call_function_n_kw(fn, 0, 0, NULL);
}

static mp_obj_t olc_call1(mp_obj_t fn, mp_obj_t arg) {
    return mp_call_function_n_kw(fn, 1, 0, &arg);
}

/* ── Transport ────────────────────────────────────────────────────────────────────────── */

static cli_transport_ret_t transport_available_cb(void *ctx) {
    session_t *self = (session_t *)ctx;
    mp_obj_t res = olc_call0(mp_load_attr(self->transport, MP_QSTR_available));
    mp_int_t waiting = (res == mp_const_none) ? 0 : mp_obj_get_int(res);
    cli_transport_ret_t result;

    if (waiting > 0) {
        result = 1;
    } else if (waiting < 0) {
        result = -1;
    } else {
        result = 0;
    }

    return result;
}

static cli_transport_ret_t transport_read_cb(void *ctx) {
    session_t *self = (session_t *)ctx;
    mp_obj_t res = olc_call0(mp_load_attr(self->transport, MP_QSTR_read));
    mp_int_t byte = (res == mp_const_none) ? -1 : mp_obj_get_int(res);

    return (byte >= 0 && byte <= 255) ? (cli_transport_ret_t)byte : -1;
}

static cli_transport_ret_t transport_write_cb(void *ctx, const uint8_t *buf,
                                              cli_transport_buflen_t len) {
    session_t *self = (session_t *)ctx;
    mp_obj_t data = mp_obj_new_bytes(buf, (size_t)len);
    mp_obj_t res = olc_call1(mp_load_attr(self->transport, MP_QSTR_write), data);
    mp_int_t written = (res == mp_const_none) ? (mp_int_t)len : mp_obj_get_int(res);

    return (written >= 0 && written <= (mp_int_t)len) ? (cli_transport_ret_t)written : -1;
}

/* ── Clock ────────────────────────────────────────────────────────────────────────────── */

/* Monotonic seconds for the engine: time.ticks_ms() wraps around, the sum of its steps
 * (time.ticks_diff()) does not. */
static uint32_t olc_clock_seconds(void *ctx) {
    session_t *self = (session_t *)ctx;
    mp_obj_t now = olc_call0(self->ticks_ms);
    mp_obj_t diff_args[2] = { now, self->clock_last };
    mp_int_t step = mp_obj_get_int(mp_call_function_n_kw(self->ticks_diff, 2, 0, diff_args));

    if (step > 0) {
        self->clock_ms += (uint64_t)step;
    }
    self->clock_last = now;

    return (uint32_t)(self->clock_ms / 1000U);
}

/* ── Engine callbacks ─────────────────────────────────────────────────────────────────── */

static int8_t periodic_trampoline(cli_struct_t *cli) {
    session_t *self = (session_t *)cli_get_userdata(cli);
    int8_t rc = CLI_OK;

    if (self != NULL && self->periodic_callback != mp_const_none) {
        mp_obj_t res = olc_call1(self->periodic_callback, MP_OBJ_FROM_PTR(self));

        rc = (res == mp_const_none) ? CLI_OK : (int8_t)mp_obj_get_int(res);
    }

    return rc;
}

/* Every command runs here; its context says which Python handler to call. */
static int8_t command_trampoline(cli_struct_t *cli, const char *cmd, cli_argc_t argc,
                                 const char *argv[], void *context) {
    olc_command_t *command = (olc_command_t *)context;
    mp_obj_t call_args[4];
    mp_obj_t res;

    (void)cli;
    call_args[0] = MP_OBJ_FROM_PTR(command->session);
    call_args[1] = mp_obj_new_str(cmd, strlen(cmd));
    call_args[2] = mp_obj_new_int(argc);
    call_args[3] = mp_obj_new_list(0, NULL);
    for (cli_argc_t i = 0; i < argc; i++) {
        mp_obj_list_append(call_args[3], mp_obj_new_str(argv[i], strlen(argv[i])));
    }
    res = mp_call_function_n_kw(command->handler, 4, 0, call_args);

    return (res == mp_const_none) ? CLI_OK : (int8_t)mp_obj_get_int(res);
}

/* ── Session(hostname, transport, cmd_pool_size=64) ───────────────────────────────────── */

static mp_obj_t session_make_new(const mp_obj_type_t *type, size_t n_args, size_t n_kw,
                                 const mp_obj_t *args) {
    session_t *self;
    const char *hostname;
    mp_int_t pool_size = 64;
    mp_obj_t time_module;
    cli_transport_struct_t transport;

    mp_arg_check_num(n_args, n_kw, 2, 3, false);
    hostname = mp_obj_str_get_str(args[0]);
    if (n_args >= 3) {
        pool_size = mp_obj_get_int(args[2]);
    }
    if (pool_size <= 0) {
        mp_raise_ValueError(MP_ERROR_TEXT("cmd_pool_size must be positive"));
    }

    self = mp_obj_malloc(session_t, type);
    self->transport = args[1];
    self->userdata = mp_const_none;
    self->periodic_callback = mp_const_none;
    self->cli = m_malloc(sizeof(cli_struct_t));
    self->cmd_pool = m_malloc(sizeof(cli_cmd_struct_t) * (size_t)pool_size);
    (void)memset(self->cli, 0, sizeof(cli_struct_t));
    (void)memset(self->cmd_pool, 0, sizeof(cli_cmd_struct_t) * (size_t)pool_size);

    time_module = mp_import_name(MP_QSTR_time, mp_const_none, MP_OBJ_NEW_SMALL_INT(0));
    self->ticks_ms = mp_load_attr(time_module, MP_QSTR_ticks_ms);
    self->ticks_diff = mp_load_attr(time_module, MP_QSTR_ticks_diff);
    self->clock_last = olc_call0(self->ticks_ms);
    self->clock_ms = 0U;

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
    cli_set_time_source(self->cli, olc_clock_seconds, self);

    return MP_OBJ_FROM_PTR(self);
}

/* ── Lifecycle ────────────────────────────────────────────────────────────────────────── */

static mp_obj_t session_cli_start(mp_obj_t self_in) {
    session_t *self = MP_OBJ_TO_PTR(self_in);

    cli_start(self->cli);
    return mp_const_none;
}
static MP_DEFINE_CONST_FUN_OBJ_1(session_cli_start_obj, session_cli_start);

static mp_obj_t session_cli_session_engine(mp_obj_t self_in) {
    session_t *self = MP_OBJ_TO_PTR(self_in);

    return mp_obj_new_int(cli_session_engine(self->cli));
}
static MP_DEFINE_CONST_FUN_OBJ_1(session_cli_session_engine_obj, session_cli_session_engine);

static mp_obj_t session_cli_done(mp_obj_t self_in) {
    session_t *self = MP_OBJ_TO_PTR(self_in);

    cli_done(self->cli);
    return mp_const_none;
}
static MP_DEFINE_CONST_FUN_OBJ_1(session_cli_done_obj, session_cli_done);

/* The memory is the garbage collector's: freeing a session is ending it. */
static MP_DEFINE_CONST_FUN_OBJ_1(session_cli_free_obj, session_cli_done);

static mp_obj_t session_cli_get_session_state(mp_obj_t self_in) {
    session_t *self = MP_OBJ_TO_PTR(self_in);

    return mp_obj_new_int(cli_get_session_state(self->cli));
}
static MP_DEFINE_CONST_FUN_OBJ_1(session_cli_get_session_state_obj, session_cli_get_session_state);

/* ── Commands ─────────────────────────────────────────────────────────────────────────── */

static mp_obj_t session_cli_add_builtin_commands(mp_obj_t self_in) {
    session_t *self = MP_OBJ_TO_PTR(self_in);

    return mp_obj_new_int(cli_add_builtin_cmds(self->cli));
}
static MP_DEFINE_CONST_FUN_OBJ_1(session_cli_add_builtin_commands_obj,
                                 session_cli_add_builtin_commands);

/* cli_add_command(parent, name, handler, privilege, mode, help): handler(session, cmd, argc,
 * argv) -> int or None (CLI_OK); None for a submenu without a handler. help may be None. */
static mp_obj_t session_cli_add_command(size_t n_args, const mp_obj_t *args) {
    session_t *self = MP_OBJ_TO_PTR(args[0]);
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
        olc_command_t *command = m_malloc(sizeof(olc_command_t));

        command->session = self;
        command->handler = handler;
        handle = cli_add_command_ctx(self->cli, parent, name, command_trampoline, command,
                                     privilege, mode, help);
    }

    return mp_obj_new_int(handle);
}
static MP_DEFINE_CONST_FUN_OBJ_VAR_BETWEEN(session_cli_add_command_obj, 7, 7,
                                           session_cli_add_command);

/* ── Output ───────────────────────────────────────────────────────────────────────────── */

static mp_obj_t session_cli_print(mp_obj_t self_in, mp_obj_t msg_in) {
    session_t *self = MP_OBJ_TO_PTR(self_in);

    return mp_obj_new_int(cli_print(self->cli, "%s", mp_obj_str_get_str(msg_in)));
}
static MP_DEFINE_CONST_FUN_OBJ_2(session_cli_print_obj, session_cli_print);

/* cli_write(text): the same as cli_print(text). */
static MP_DEFINE_CONST_FUN_OBJ_2(session_cli_write_obj, session_cli_print);

static mp_obj_t session_cli_println(mp_obj_t self_in, mp_obj_t msg_in) {
    session_t *self = MP_OBJ_TO_PTR(self_in);

    return mp_obj_new_int(cli_println(self->cli, "%s", mp_obj_str_get_str(msg_in)));
}
static MP_DEFINE_CONST_FUN_OBJ_2(session_cli_println_obj, session_cli_println);

static mp_obj_t session_cli_error(mp_obj_t self_in, mp_obj_t msg_in) {
    session_t *self = MP_OBJ_TO_PTR(self_in);

    return mp_obj_new_int(cli_error(self->cli, "%s", mp_obj_str_get_str(msg_in)));
}
static MP_DEFINE_CONST_FUN_OBJ_2(session_cli_error_obj, session_cli_error);

/* ── Configuration ────────────────────────────────────────────────────────────────────── */

static mp_obj_t session_cli_set_hostname(mp_obj_t self_in, mp_obj_t hostname_in) {
    session_t *self = MP_OBJ_TO_PTR(self_in);

    return mp_obj_new_int(cli_set_hostname(self->cli, mp_obj_str_get_str(hostname_in)));
}
static MP_DEFINE_CONST_FUN_OBJ_2(session_cli_set_hostname_obj, session_cli_set_hostname);

static mp_obj_t session_cli_set_banner(mp_obj_t self_in, mp_obj_t banner_in) {
    session_t *self = MP_OBJ_TO_PTR(self_in);

    return mp_obj_new_int(cli_set_banner(self->cli, mp_obj_str_get_str(banner_in)));
}
static MP_DEFINE_CONST_FUN_OBJ_2(session_cli_set_banner_obj, session_cli_set_banner);

static mp_obj_t session_cli_set_enable_secret(mp_obj_t self_in, mp_obj_t secret_in) {
    session_t *self = MP_OBJ_TO_PTR(self_in);

    return mp_obj_new_int(cli_set_enable_secret(self->cli, mp_obj_str_get_str(secret_in)));
}
static MP_DEFINE_CONST_FUN_OBJ_2(session_cli_set_enable_secret_obj,
                                 session_cli_set_enable_secret);

static mp_obj_t session_cli_set_mode_name(mp_obj_t self_in, mp_obj_t mode_in, mp_obj_t name_in) {
    session_t *self = MP_OBJ_TO_PTR(self_in);

    return mp_obj_new_int(cli_set_mode_name(self->cli, (cli_mode_t)mp_obj_get_int(mode_in),
                                            mp_obj_str_get_str(name_in)));
}
static MP_DEFINE_CONST_FUN_OBJ_3(session_cli_set_mode_name_obj, session_cli_set_mode_name);

static mp_obj_t session_cli_set_idle_timeout(mp_obj_t self_in, mp_obj_t seconds_in) {
    session_t *self = MP_OBJ_TO_PTR(self_in);

    cli_set_idle_timeout(self->cli, (uint32_t)mp_obj_get_int(seconds_in));
    return mp_const_none;
}
static MP_DEFINE_CONST_FUN_OBJ_2(session_cli_set_idle_timeout_obj, session_cli_set_idle_timeout);

static mp_obj_t session_cli_set_idle_timeout_mode(mp_obj_t self_in, mp_obj_t mode_in) {
    session_t *self = MP_OBJ_TO_PTR(self_in);

    cli_set_idle_timeout_mode(self->cli, (cli_idle_timeout_mode_enum_t)mp_obj_get_int(mode_in));
    return mp_const_none;
}
static MP_DEFINE_CONST_FUN_OBJ_2(session_cli_set_idle_timeout_mode_obj,
                                 session_cli_set_idle_timeout_mode);

static mp_obj_t session_cli_set_exit_root_policy(mp_obj_t self_in, mp_obj_t policy_in) {
    session_t *self = MP_OBJ_TO_PTR(self_in);

    cli_set_exit_root_policy(self->cli, (cli_exit_root_policy_enum_t)mp_obj_get_int(policy_in));
    return mp_const_none;
}
static MP_DEFINE_CONST_FUN_OBJ_2(session_cli_set_exit_root_policy_obj,
                                 session_cli_set_exit_root_policy);

static mp_obj_t session_cli_set_quit_policy(mp_obj_t self_in, mp_obj_t policy_in) {
    session_t *self = MP_OBJ_TO_PTR(self_in);

    cli_set_quit_policy(self->cli, (cli_quit_policy_enum_t)mp_obj_get_int(policy_in));
    return mp_const_none;
}
static MP_DEFINE_CONST_FUN_OBJ_2(session_cli_set_quit_policy_obj, session_cli_set_quit_policy);

static mp_obj_t session_cli_set_ansi_supported(mp_obj_t self_in, mp_obj_t enabled_in) {
    session_t *self = MP_OBJ_TO_PTR(self_in);

    cli_set_ansi_supported(self->cli, mp_obj_is_true(enabled_in));
    return mp_const_none;
}
static MP_DEFINE_CONST_FUN_OBJ_2(session_cli_set_ansi_supported_obj,
                                 session_cli_set_ansi_supported);

static mp_obj_t session_cli_set_terminal_width(mp_obj_t self_in, mp_obj_t columns_in) {
    session_t *self = MP_OBJ_TO_PTR(self_in);

    cli_set_terminal_width(self->cli, (uint16_t)mp_obj_get_int(columns_in));
    return mp_const_none;
}
static MP_DEFINE_CONST_FUN_OBJ_2(session_cli_set_terminal_width_obj,
                                 session_cli_set_terminal_width);

static mp_obj_t session_cli_get_terminal_width(mp_obj_t self_in) {
    session_t *self = MP_OBJ_TO_PTR(self_in);

    return mp_obj_new_int(cli_get_terminal_width(self->cli));
}
static MP_DEFINE_CONST_FUN_OBJ_1(session_cli_get_terminal_width_obj,
                                 session_cli_get_terminal_width);

static mp_obj_t session_cli_set_periodic_cb(mp_obj_t self_in, mp_obj_t cb_in) {
    session_t *self = MP_OBJ_TO_PTR(self_in);

    self->periodic_callback = cb_in;
    cli_set_periodic_cb(self->cli, (cb_in == mp_const_none) ? NULL : periodic_trampoline);
    return mp_const_none;
}
static MP_DEFINE_CONST_FUN_OBJ_2(session_cli_set_periodic_cb_obj, session_cli_set_periodic_cb);

static mp_obj_t session_cli_set_periodic_interval(mp_obj_t self_in, mp_obj_t seconds_in) {
    session_t *self = MP_OBJ_TO_PTR(self_in);

    cli_set_periodic_interval(self->cli, (uint32_t)mp_obj_get_int(seconds_in));
    return mp_const_none;
}
static MP_DEFINE_CONST_FUN_OBJ_2(session_cli_set_periodic_interval_obj,
                                 session_cli_set_periodic_interval);

static mp_obj_t session_cli_set_userdata(mp_obj_t self_in, mp_obj_t data_in) {
    session_t *self = MP_OBJ_TO_PTR(self_in);

    self->userdata = data_in; /* the engine's own user data stays this session */
    return mp_const_none;
}
static MP_DEFINE_CONST_FUN_OBJ_2(session_cli_set_userdata_obj, session_cli_set_userdata);

static mp_obj_t session_cli_get_userdata(mp_obj_t self_in) {
    session_t *self = MP_OBJ_TO_PTR(self_in);

    return self->userdata;
}
static MP_DEFINE_CONST_FUN_OBJ_1(session_cli_get_userdata_obj, session_cli_get_userdata);

/* ── Authentication ───────────────────────────────────────────────────────────────────── */

static mp_obj_t session_cli_add_user(size_t n_args, const mp_obj_t *args) {
    session_t *self = MP_OBJ_TO_PTR(args[0]);

    (void)n_args;
    return mp_obj_new_int(cli_add_user(self->cli, mp_obj_str_get_str(args[1]),
                                       mp_obj_str_get_str(args[2]),
                                       (cli_priv_t)mp_obj_get_int(args[3])));
}
static MP_DEFINE_CONST_FUN_OBJ_VAR_BETWEEN(session_cli_add_user_obj, 4, 4, session_cli_add_user);

static mp_obj_t session_cli_require_authorization(mp_obj_t self_in, mp_obj_t require_in) {
    session_t *self = MP_OBJ_TO_PTR(self_in);

    cli_require_authorization(self->cli, mp_obj_is_true(require_in));
    return mp_const_none;
}
static MP_DEFINE_CONST_FUN_OBJ_2(session_cli_require_authorization_obj,
                                 session_cli_require_authorization);

static mp_obj_t session_cli_set_auth_failure_mode(mp_obj_t self_in, mp_obj_t mode_in) {
    session_t *self = MP_OBJ_TO_PTR(self_in);

    cli_set_auth_failure_mode(self->cli, (cli_auth_failure_mode_enum_t)mp_obj_get_int(mode_in));
    return mp_const_none;
}
static MP_DEFINE_CONST_FUN_OBJ_2(session_cli_set_auth_failure_mode_obj,
                                 session_cli_set_auth_failure_mode);

/* ── Mode / Privilege ─────────────────────────────────────────────────────────────────── */

static mp_obj_t session_cli_set_mode(mp_obj_t self_in, mp_obj_t mode_in) {
    session_t *self = MP_OBJ_TO_PTR(self_in);

    return mp_obj_new_int(cli_set_mode(self->cli, (cli_mode_t)mp_obj_get_int(mode_in)));
}
static MP_DEFINE_CONST_FUN_OBJ_2(session_cli_set_mode_obj, session_cli_set_mode);

static mp_obj_t session_cli_set_privilege(mp_obj_t self_in, mp_obj_t priv_in) {
    session_t *self = MP_OBJ_TO_PTR(self_in);

    cli_set_privilege(self->cli, (cli_priv_t)mp_obj_get_int(priv_in));
    return mp_const_none;
}
static MP_DEFINE_CONST_FUN_OBJ_2(session_cli_set_privilege_obj, session_cli_set_privilege);

static mp_obj_t session_cli_get_mode(mp_obj_t self_in) {
    session_t *self = MP_OBJ_TO_PTR(self_in);

    return mp_obj_new_int(cli_get_mode(self->cli));
}
static MP_DEFINE_CONST_FUN_OBJ_1(session_cli_get_mode_obj, session_cli_get_mode);

/* ── Module entry ─────────────────────────────────────────────────────────────────────── */

/* The QSTR names are written out: the natmod build finds them in the source text. */
#define SESSION_METHOD_COUNT 32
mp_map_elem_t session_locals_dict_table[SESSION_METHOD_COUNT];
static MP_DEFINE_CONST_DICT(session_locals_dict, session_locals_dict_table);

mp_obj_t mpy_init(mp_obj_fun_bc_t *self, size_t n_args, size_t n_kw, mp_obj_t *args) {
    MP_DYNRUNTIME_INIT_ENTRY

    const mp_map_elem_t methods[SESSION_METHOD_COUNT] = {
        { MP_OBJ_NEW_QSTR(MP_QSTR_cli_start), MP_OBJ_FROM_PTR(&session_cli_start_obj) },
        { MP_OBJ_NEW_QSTR(MP_QSTR_cli_session_engine), MP_OBJ_FROM_PTR(&session_cli_session_engine_obj) },
        { MP_OBJ_NEW_QSTR(MP_QSTR_cli_done), MP_OBJ_FROM_PTR(&session_cli_done_obj) },
        { MP_OBJ_NEW_QSTR(MP_QSTR_cli_free), MP_OBJ_FROM_PTR(&session_cli_free_obj) },
        { MP_OBJ_NEW_QSTR(MP_QSTR_cli_get_session_state), MP_OBJ_FROM_PTR(&session_cli_get_session_state_obj) },
        { MP_OBJ_NEW_QSTR(MP_QSTR_cli_add_builtin_commands), MP_OBJ_FROM_PTR(&session_cli_add_builtin_commands_obj) },
        { MP_OBJ_NEW_QSTR(MP_QSTR_cli_add_command), MP_OBJ_FROM_PTR(&session_cli_add_command_obj) },
        { MP_OBJ_NEW_QSTR(MP_QSTR_cli_print), MP_OBJ_FROM_PTR(&session_cli_print_obj) },
        { MP_OBJ_NEW_QSTR(MP_QSTR_cli_write), MP_OBJ_FROM_PTR(&session_cli_write_obj) },
        { MP_OBJ_NEW_QSTR(MP_QSTR_cli_println), MP_OBJ_FROM_PTR(&session_cli_println_obj) },
        { MP_OBJ_NEW_QSTR(MP_QSTR_cli_error), MP_OBJ_FROM_PTR(&session_cli_error_obj) },
        { MP_OBJ_NEW_QSTR(MP_QSTR_cli_set_hostname), MP_OBJ_FROM_PTR(&session_cli_set_hostname_obj) },
        { MP_OBJ_NEW_QSTR(MP_QSTR_cli_set_banner), MP_OBJ_FROM_PTR(&session_cli_set_banner_obj) },
        { MP_OBJ_NEW_QSTR(MP_QSTR_cli_set_enable_secret), MP_OBJ_FROM_PTR(&session_cli_set_enable_secret_obj) },
        { MP_OBJ_NEW_QSTR(MP_QSTR_cli_set_mode_name), MP_OBJ_FROM_PTR(&session_cli_set_mode_name_obj) },
        { MP_OBJ_NEW_QSTR(MP_QSTR_cli_set_idle_timeout), MP_OBJ_FROM_PTR(&session_cli_set_idle_timeout_obj) },
        { MP_OBJ_NEW_QSTR(MP_QSTR_cli_set_idle_timeout_mode), MP_OBJ_FROM_PTR(&session_cli_set_idle_timeout_mode_obj) },
        { MP_OBJ_NEW_QSTR(MP_QSTR_cli_set_exit_root_policy), MP_OBJ_FROM_PTR(&session_cli_set_exit_root_policy_obj) },
        { MP_OBJ_NEW_QSTR(MP_QSTR_cli_set_quit_policy), MP_OBJ_FROM_PTR(&session_cli_set_quit_policy_obj) },
        { MP_OBJ_NEW_QSTR(MP_QSTR_cli_set_ansi_supported), MP_OBJ_FROM_PTR(&session_cli_set_ansi_supported_obj) },
        { MP_OBJ_NEW_QSTR(MP_QSTR_cli_set_terminal_width), MP_OBJ_FROM_PTR(&session_cli_set_terminal_width_obj) },
        { MP_OBJ_NEW_QSTR(MP_QSTR_cli_get_terminal_width), MP_OBJ_FROM_PTR(&session_cli_get_terminal_width_obj) },
        { MP_OBJ_NEW_QSTR(MP_QSTR_cli_set_periodic_cb), MP_OBJ_FROM_PTR(&session_cli_set_periodic_cb_obj) },
        { MP_OBJ_NEW_QSTR(MP_QSTR_cli_set_periodic_interval), MP_OBJ_FROM_PTR(&session_cli_set_periodic_interval_obj) },
        { MP_OBJ_NEW_QSTR(MP_QSTR_cli_set_userdata), MP_OBJ_FROM_PTR(&session_cli_set_userdata_obj) },
        { MP_OBJ_NEW_QSTR(MP_QSTR_cli_get_userdata), MP_OBJ_FROM_PTR(&session_cli_get_userdata_obj) },
        { MP_OBJ_NEW_QSTR(MP_QSTR_cli_add_user), MP_OBJ_FROM_PTR(&session_cli_add_user_obj) },
        { MP_OBJ_NEW_QSTR(MP_QSTR_cli_require_authorization), MP_OBJ_FROM_PTR(&session_cli_require_authorization_obj) },
        { MP_OBJ_NEW_QSTR(MP_QSTR_cli_set_auth_failure_mode), MP_OBJ_FROM_PTR(&session_cli_set_auth_failure_mode_obj) },
        { MP_OBJ_NEW_QSTR(MP_QSTR_cli_set_mode), MP_OBJ_FROM_PTR(&session_cli_set_mode_obj) },
        { MP_OBJ_NEW_QSTR(MP_QSTR_cli_set_privilege), MP_OBJ_FROM_PTR(&session_cli_set_privilege_obj) },
        { MP_OBJ_NEW_QSTR(MP_QSTR_cli_get_mode), MP_OBJ_FROM_PTR(&session_cli_get_mode_obj) },
    };

    for (size_t i = 0; i < SESSION_METHOD_COUNT; i++) {
        session_locals_dict_table[i] = methods[i];
    }

    mp_type_openlibcli_session.base.type = (void *)&mp_type_type;
    mp_type_openlibcli_session.flags = MP_TYPE_FLAG_NONE;
    mp_type_openlibcli_session.name = MP_QSTR_Session;
    MP_OBJ_TYPE_SET_SLOT(&mp_type_openlibcli_session, make_new, session_make_new, 0);
    MP_OBJ_TYPE_SET_SLOT(&mp_type_openlibcli_session, locals_dict, (void *)&session_locals_dict, 1);

    /* The engine's own values (cli.h, cli_version.h), so they cannot drift from it. */
    mp_store_global(MP_QSTR_Session, MP_OBJ_FROM_PTR(&mp_type_openlibcli_session));
    mp_store_global(MP_QSTR_ENGINE_VERSION,
                    mp_obj_new_str(CLI_VERSION_STRING, strlen(CLI_VERSION_STRING)));
    mp_store_global(MP_QSTR_CLI_OK, mp_obj_new_int(CLI_OK));
    mp_store_global(MP_QSTR_CLI_ERR, mp_obj_new_int(CLI_ERR));
    mp_store_global(MP_QSTR_CLI_ERR_QUIT, mp_obj_new_int(CLI_ERR_QUIT));
    mp_store_global(MP_QSTR_CLI_ERR_AUTH, mp_obj_new_int(CLI_ERR_AUTH));
    mp_store_global(MP_QSTR_CLI_CMD_ROOT, mp_obj_new_int(CLI_CMD_ROOT));
    mp_store_global(MP_QSTR_CLI_CMD_BUILTIN, mp_obj_new_int(CLI_CMD_BUILTIN));
    mp_store_global(MP_QSTR_CLI_CMD_INVALID, mp_obj_new_int(CLI_CMD_INVALID));
    mp_store_global(MP_QSTR_PRIV_USER, mp_obj_new_int(CLI_PRIV_USER));
    mp_store_global(MP_QSTR_PRIV_PRIVILEGED, mp_obj_new_int(CLI_PRIV_PRIVILEGED));
    mp_store_global(MP_QSTR_MODE_ANY, mp_obj_new_int(CLI_MODE_ANY));
    mp_store_global(MP_QSTR_MODE_EXEC, mp_obj_new_int(CLI_MODE_EXEC));
    mp_store_global(MP_QSTR_MODE_ENABLE, mp_obj_new_int(CLI_MODE_ENABLE));
    mp_store_global(MP_QSTR_MODE_CONFIG, mp_obj_new_int(CLI_MODE_CONFIG));
    mp_store_global(MP_QSTR_MODE_USER_BASE, mp_obj_new_int(CLI_MODE_USER_BASE));
    mp_store_global(MP_QSTR_SESSION_INIT, mp_obj_new_int(CLI_SESSION_INIT));
    mp_store_global(MP_QSTR_SESSION_SHOW_BANNER, mp_obj_new_int(CLI_SESSION_SHOW_BANNER));
    mp_store_global(MP_QSTR_SESSION_RUN, mp_obj_new_int(CLI_SESSION_RUN));
    mp_store_global(MP_QSTR_SESSION_STOP, mp_obj_new_int(CLI_SESSION_STOP));
    mp_store_global(MP_QSTR_EXIT_ROOT_POLICY_CLOSE_SESSION,
                    mp_obj_new_int(CLI_EXIT_ROOT_POLICY_CLOSE_SESSION));
    mp_store_global(MP_QSTR_EXIT_ROOT_POLICY_RESET_SESSION,
                    mp_obj_new_int(CLI_EXIT_ROOT_POLICY_RESET_SESSION));
    mp_store_global(MP_QSTR_EXIT_ROOT_POLICY_IGNORE, mp_obj_new_int(CLI_EXIT_ROOT_POLICY_IGNORE));
    mp_store_global(MP_QSTR_QUIT_POLICY_CLOSE_SESSION, mp_obj_new_int(CLI_QUIT_POLICY_CLOSE_SESSION));
    mp_store_global(MP_QSTR_QUIT_POLICY_RESET_SESSION, mp_obj_new_int(CLI_QUIT_POLICY_RESET_SESSION));
    mp_store_global(MP_QSTR_QUIT_POLICY_IGNORE, mp_obj_new_int(CLI_QUIT_POLICY_IGNORE));
    mp_store_global(MP_QSTR_IDLE_TIMEOUT_MODE_CLOSE, mp_obj_new_int(CLI_IDLE_TIMEOUT_POLICY_CLOSE));
    mp_store_global(MP_QSTR_IDLE_TIMEOUT_MODE_RESET_SESSION,
                    mp_obj_new_int(CLI_IDLE_TIMEOUT_POLICY_RESET_SESSION));
    mp_store_global(MP_QSTR_IDLE_TIMEOUT_MODE_IGNORE, mp_obj_new_int(CLI_IDLE_TIMEOUT_POLICY_IGNORE));
    mp_store_global(MP_QSTR_AUTH_FAILURE_MODE_CLOSE, mp_obj_new_int(CLI_AUTH_FAILURE_MODE_CLOSE));
    mp_store_global(MP_QSTR_AUTH_FAILURE_MODE_LOCKOUT, mp_obj_new_int(CLI_AUTH_FAILURE_MODE_LOCKOUT));

    MP_DYNRUNTIME_INIT_EXIT
}
