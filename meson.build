# OpenLibCLI — top-level Meson build
# Supports both direct build and subproject / wrap use.

project(
    'OpenLibCLI',
    'c',
    version : files('version'),
    license : 'MIT',
    license_files : ['LICENSE'],
    default_options : ['warning_level=3', 'c_std=c99'],
    meson_version : '>=1.1.0',
)

# ── Version header generation ────────────────────────────────────────────
py = import('python')
python_inst = py.find_installation('python3', required : false)
if python_inst.found()
  gen_result = run_command(python_inst, files('scripts/gen_version_header.py'), check : false)
  if gen_result.returncode() != 0
    message('gen_version_header: ' + gen_result.stderr().strip())
  else
    message(gen_result.stdout().strip().split('\n')[0])
  endif
endif

# ── Sources & include dirs ────────────────────────────────────────────────
src = files(
    'cli/cli.c',
    'cli/utils/cli_args_parse.c',
)
inc = include_directories('cli')

# ── Platform helpers ──────────────────────────────────────────────────────
cc = meson.get_compiler('c')
is_windows = host_machine.system() == 'windows'
is_linux   = host_machine.system() == 'linux'

# MSVC (and clang-cl) report the standard C functions used here (sscanf, ...) as deprecated
# in favour of their _s variants; the CMake and NMake builds turn that off the same way.
if cc.get_argument_syntax() == 'msvc'
  add_project_arguments('-D_CRT_SECURE_NO_WARNINGS', language : 'c')
endif

# ── Feature-test macros: c99 makes glibc / musl hide POSIX (nanosleep, clock_gettime,
#    lstat, mkfifo, ...) and BSD extras (flock); _DEFAULT_SOURCE restores the normal set.
#    macOS and the BSDs show everything without a macro (a POSIX level would hide
#    getpeereid() and SO_NOSIGPIPE there). ──
if is_linux
  add_project_arguments('-D_DEFAULT_SOURCE', language: 'c')
endif

# ── Library (both static + shared) ─────────────────────────────────────────
# The shared library needs -DCLI_SHARED -DBUILD_LIB_SHARED so that
# OPENLIBCLI_API in cli.h expands to __declspec(dllexport) on MSVC.
# Without exported symbols the MSVC linker skips IMPLIB generation.
# A bare-metal target (host system 'none' in the cross file) has no shared libraries:
# only the static one is built there.
if host_machine.system() == 'none'
  openlibcli_lib = static_library(meson.project_name(), src,
      include_directories : inc,
      install : true)
else
  openlibcli_lib = both_libraries(meson.project_name(), src,
      include_directories : inc,
      c_args : ['-DCLI_SHARED', '-DBUILD_LIB_SHARED'],
      install : true)
endif

# ── Dependency object (for subproject / wrap consumers) ───────────────────
openlibcli_dep = declare_dependency(
    include_directories : inc,
    link_with           : openlibcli_lib,
    version             : meson.project_version(),
)

meson.override_dependency(meson.project_name(), openlibcli_dep)

if is_windows
  ws2_dep = cc.find_library('ws2_32', required : true)
endif

# ── Public headers: include/OpenLibCLI/ (config/, utils/ as in the source tree) ──
install_headers('cli/cli.h', 'cli/cli_env_detect.h', 'cli/cli_version.h',
    subdir : 'OpenLibCLI')
install_headers('cli/config/cli_config.h', 'cli/config/cli_embedded_config.h',
    subdir : 'OpenLibCLI/config')
install_headers('cli/utils/cli_args_parse.h',
    subdir : 'OpenLibCLI/utils')

# ── Installed examples find the shared library through an rpath relative to their own
#    directory (bindir -> libdir), so they run wherever the installation is. ──
fs = import('fs')
example_rpath = ''
if not is_windows
  bindir = get_option('bindir')
  libdir = get_option('libdir')
  if fs.is_absolute(libdir) or fs.is_absolute(bindir)
    example_rpath = fs.is_absolute(libdir) ? libdir : get_option('prefix') / libdir
  else
    up = ''
    foreach part : bindir.split('/')
      if part != '' and part != '.'
        up += '../'
      endif
    endforeach
    origin = host_machine.system() == 'darwin' ? '@loader_path' : '$ORIGIN'
    example_rpath = origin / (up + libdir)
  endif
endif

# ── Examples ──────────────────────────────────────────────────────────────
if get_option('BUILD_EXAMPLES')
  demo_src = files('examples/shared/cli_demo_setup.c')

  # Serial
  if get_option('BUILD_EXAMPLE_SERIAL')
    executable('cli_server_serial',
        'examples/win_linux/serial/cli_server_serial.c',
        'examples/win_linux/serial/cli_transport_serial.c',
        demo_src,
        include_directories : inc,
        link_with : openlibcli_lib,
        install_rpath : example_rpath,
        install : true,
    )
  endif

  # Telnet: the example, OpenLibCLI's adapter (libs/cli_transport_telnet), and of OpenTelnet
  # (libs/opentelnet, a git submodule) the server role's files and the socket port
  if get_option('BUILD_EXAMPLE_TELNET')
    if not fs.exists('libs/opentelnet/src/otelnet_core.c')
      error('BUILD_EXAMPLE_TELNET needs OpenTelnet, the git submodule libs/opentelnet: ' +
            'run git submodule update --init')
    endif
    telnet_deps = []
    if is_windows
      telnet_deps += ws2_dep
    endif
    otelnet_src = files(
        'libs/opentelnet/src/otelnet_opcodes.c',
        'libs/opentelnet/src/otelnet_core.c',
        'libs/opentelnet/src/otelnet_server.c',
        'libs/opentelnet/src/otelnet_opt_echo.c',
        'libs/opentelnet/src/otelnet_opt_sga.c',
        'libs/opentelnet/src/otelnet_opt_naws.c',
        'libs/opentelnet/src/otelnet_opt_tm.c',
        'libs/opentelnet/src/otelnet_opt_status.c',
        'libs/opentelnet/ports/socket/otelnet_socket.c',
    )
    executable('cli_server_telnet',
        'examples/win_linux/telnet/cli_server_telnet.c',
        'libs/cli_transport_telnet/cli_transport_telnet.c',
        otelnet_src,
        demo_src,
        include_directories : [inc, include_directories('libs/cli_transport_telnet',
            'libs/opentelnet/src', 'libs/opentelnet/ports/socket')],
        link_with : openlibcli_lib,
        install_rpath : example_rpath,
        dependencies : telnet_deps,
        install : true,
    )
  endif

  # TCP
  if get_option('BUILD_EXAMPLE_TCP')
    tcp_deps = []
    if is_windows
      tcp_deps += ws2_dep
    endif
    executable('cli_server_tcp',
        'examples/win_linux/tcp/cli_server_tcp.c',
        'examples/win_linux/tcp/cli_transport_tcp.c',
        demo_src,
        include_directories : inc,
        link_with : openlibcli_lib,
        install_rpath : example_rpath,
        dependencies : tcp_deps,
        install : true,
    )
  endif

  # Pipe
  if get_option('BUILD_EXAMPLE_PIPE')
    pipe_deps = []
    if is_windows
      pipe_deps += cc.find_library('advapi32', required : true)
    else
      pipe_deps += dependency('threads', required : true)
    endif
    executable('cli_server_pipe',
        'examples/win_linux/pipe/cli_server_pipe.c',
        'examples/win_linux/pipe/cli_transport_pipe.c',
        demo_src,
        include_directories : inc,
        link_with : openlibcli_lib,
        install_rpath : example_rpath,
        dependencies : pipe_deps,
        install : true,
    )
  endif

  # UNIX socket (every POSIX host: Linux, macOS, the BSDs; as in CMake and the Makefile)
  if not is_windows and get_option('BUILD_EXAMPLE_UNIX_SOCKET')
    executable('cli_server_unix_socket',
        'examples/linux/unix_socket/cli_server_unix_socket.c',
        'examples/linux/unix_socket/cli_transport_unix_socket.c',
        demo_src,
        include_directories : inc,
        link_with : openlibcli_lib,
        install_rpath : example_rpath,
        dependencies : dependency('threads', required : true),
        install : true,
    )
  endif
endif
