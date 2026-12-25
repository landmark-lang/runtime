# Our project defnition.
project(
    'runtime', 'c',
    version : '1.0.0',
    default_options : ['warning_level=3', 'c_std=gnu18']
)

# First, for our compiler and target language.
cc = meson.get_compiler('c')
incdir = include_directories(['include', '/usr/local/include/'])

# These arguments are only used to build the shared library
# not the executables that use the library.
lib_args = ['-DBUILDING_MESON_LIBRARY', '-Wall', '-g', '-pthread']

# To resolve our libraries.
lib_path = meson.current_source_dir() / 'lib'
libuv = cc.find_library('uv', dirs : lib_path)

# Our sourcemap
sources = [
    # Internals.
    'src/internal/error.c',
    'src/internal/mem.c',
    'src/internal/string.c',
    'src/internal/thread.c',

    # I/O.
    'src/io/console.c',
    'src/io/libuv.c',

    # High-level I/O abstractions.
    'src/io/landmark_console.c',
    'src/io/landmark_dns.c',
    'src/io/landmark_fs.c',
    'src/io/landmark_tcp.c',
    'src/io/landmark_udp.c',

    # Memory
    'src/mem/alloc.c',
    'src/mem/arena.c',
    'src/mem/lifetime.c',

    # For async operations and tasks.
    'src/task/thread.c',
    'src/task/runtime.c',
    'src/task/result.c',

    # For types and type management
    'src/types/reflect.c',
    'src/types/string.c',
    'src/types/values.c',
    'src/types/regex.c',

    # Linking entry point.
    'src/entry.c',
]

# Building the entire thing.
lmk_rt = static_library(
    'lmk_rt', sources,
    install : true,
    c_args : lib_args,
    include_directories : incdir,
    dependencies : [libuv]
)

# -------------------------------------------------------------------------
# Example executables
# Each example defines lmk_main() and links against the runtime library.
# The runtime's entry.c supplies main(), so examples must NOT define their
# own main() — they only define lmk_main(lmk_Environment* env).
# -------------------------------------------------------------------------

example_args      = ['-Wall', '-g', '-pthread']
example_link_args = []
example_deps = [libuv]

executable(
    'example_console_streaming',
    'examples/console_streaming/main.c',
    c_args : example_args,
    link_args : example_link_args,
    include_directories : incdir,
    link_with : lmk_rt,
    dependencies : example_deps,
)

executable(
    'example_dns_resolution',
    'examples/dns_resolution/main.c',
    c_args : example_args,
    link_args : example_link_args,
    include_directories : incdir,
    link_with : lmk_rt,
    dependencies : example_deps,
)

executable(
    'example_tcp_echo_server',
    'examples/tcp_echo_server/main.c',
    c_args : example_args,
    link_args : example_link_args,
    include_directories : incdir,
    link_with : lmk_rt,
    dependencies : example_deps,
)

executable(
    'example_udp_echo_server',
    'examples/udp_echo_server/main.c',
    c_args : example_args,
    link_args : example_link_args,
    include_directories : incdir,
    link_with : lmk_rt,
    dependencies : example_deps,
)

timers_example = executable(
    'example_non_blocking_timers',
    'examples/non_blocking_timers/main.c',
    c_args : example_args,
    link_args : example_link_args,
    include_directories : incdir,
    link_with : lmk_rt,
    dependencies : example_deps,
)

values_test = executable('test_values', 'tests/values.c',
    include_directories : incdir,
    link_with : lmk_rt,
    dependencies : example_deps,
)
test('runtime values', values_test)

tasks_test = executable('test_tasks', 'tests/tasks.c',
    include_directories : incdir,
    link_with : lmk_rt,
    dependencies : example_deps,
)
test('task continuations', tasks_test, timeout : 15)

test('native timers and redirected output', find_program('python3'),
    args : [files('tests/timers.py'), timers_example],
    timeout : 25,
)
