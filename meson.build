# Our project defnition.
project(
    'runtime', 'c',
    version : '1.0.0',
    default_options : ['warning_level=3', 'c_std=gnu18']
)

# First, for our compiler and target language.
cc = meson.get_compiler('c')
incdir = include_directories(['./include', '/usr/local/include/'])

# These arguments are only used to build the shared library
# not the executables that use the library.
lib_args = ['-DBUILDING_MESON_LIBRARY', '-Wall', '-g', '-pthread']

# To resolve our libraries.
lib_path = meson.current_source_dir() / 'lib'
# The bundled archive is a Mach-O arm64 library. Never select it for
# another ABI, even when it happens to appear first on the search path.
if host_machine.system() == 'darwin' and host_machine.cpu_family() == 'aarch64'
    libuv = cc.find_library('uv', dirs : lib_path)
else
    libuv = dependency('libuv')
endif

# Our sourcemap
sources = [
    # Internals.
    'src/internal/error.c',
    'src/internal/mem.c',
    'src/internal/string.c',
    'src/internal/thread.c',

    # I/O.
    'src/io/console.c',
    'src/io/http.c',
    'src/io/libuv.c',
    'src/io/options.c',
    'src/io/system.c',
    'src/io/library.c',
    'src/io/objects.c',
    'src/io/events.c',

    # High-level I/O abstractions.
    'src/io/landmark_console.c',
    'src/io/landmark_dns.c',
    'src/io/landmark_fs.c',
    'src/io/landmark_tcp.c',
    'src/io/landmark_udp.c',

    # Memory
    'src/mem/alloc.c',
    'src/mem/arena.c',
    'src/mem/region.c',
    'src/mem/lifetime.c',

    # For async operations and tasks.
    'src/task/thread.c',
    'src/task/runtime.c',
    'src/task/context.c',
    'src/task/result.c',
    'src/task/coordination.c',
    'src/task/process.c',
    'src/task/worker.c',
    'src/task/dedicated.c',
    'src/task/failure.c',

    # For types and type management
    'src/types/reflect.c',
    'src/types/string.c',
    'src/types/values.c',
    'src/types/simd.c',
    'src/types/number.c',
    'src/types/regex.c',

    # Linking entry point.
    'src/entry.c',
]

# Optional modules use system providers only. The package compiler selects
# these same sources when the generated program reaches a provider call.
providers = []
if host_machine.system() == 'darwin'
    sources += ['src/types/digest.c']
else
    crypto = dependency('libcrypto', required : false)
    if crypto.found()
        sources += ['src/types/digest.c']
        providers += [crypto]
    endif
endif
tls = dependency('openssl', version : '>=3.0', required : false)
if tls.found()
    sources += ['src/io/tls.c']
    providers += [tls]
endif
http2 = dependency('libnghttp2', version : '>=1.64', required : false)
if http2.found()
    sources += ['src/io/http2.c']
    providers += [http2]
endif
xml = dependency('libxml-2.0', required : false)
if xml.found()
    sources += ['src/types/markup.c']
    providers += [xml]
endif

# Building the entire thing.
lmk_rt = static_library(
    'lmk_rt', sources,
    install : true,
    c_args : lib_args,
    include_directories : incdir,
    dependencies : [libuv] + providers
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

simd_test = executable('test_simd', 'tests/simd.c',
    include_directories : incdir,
    link_with : lmk_rt,
    dependencies : example_deps,
)
test('SIMD lanes and ASCII ranges', simd_test)
benchmark('ASCII prefix scanning', simd_test, args : ['--benchmark'])

math = cc.find_library('m', required : false)
# The standalone benchmark bypasses the sanitizer-aware scheduler.
if get_option('b_sanitize') == 'none'
    context_bench = executable('bench_context', 'tests/context.c', 'src/task/context.c',
        include_directories : incdir,
        dependencies : [math],
    )
    benchmark('checked stack switch round trips', context_bench)
endif

tasks_test = executable('test_tasks', 'tests/tasks.c',
    include_directories : incdir,
    link_with : lmk_rt,
    dependencies : example_deps + [math],
)
test('task continuations', tasks_test, timeout : 15)

test('native timers and redirected output', find_program('python3'),
    args : [files('tests/timers.py'), timers_example],
    timeout : 25,
)

events_test = executable('test_events', 'tests/events.c',
    include_directories : incdir,
    link_with : lmk_rt,
    dependencies : example_deps,
)
test('timers, readiness and cancellation', events_test, timeout : 15)

io_test = executable('test_io', 'tests/io.c',
    include_directories : incdir,
    link_with : lmk_rt,
    dependencies : example_deps,
)
test('I/O cancellation, terminal and worker callbacks', find_program('python3'),
    args : [files('tests/io.py'), io_test],
    timeout : 20,
)

region_test = executable('test_regions', 'tests/regions.c',
    include_directories : incdir,
    link_with : lmk_rt,
    dependencies : example_deps,
)
test('lifetime ownership and parked tasks', region_test, timeout : 20)

# Keep provider instrumentation in a separate process. OpenSSL hooks must
# be installed before the first digest operation and cannot be shared.
if host_machine.system() == 'darwin' or crypto.found()
    provider_bench = executable('bench_provider', 'tests/provider.c',
        include_directories : incdir,
        link_with : lmk_rt,
        dependencies : example_deps + providers,
    )
    benchmark('seeded lookup allocations', provider_bench)
endif

scale_bench = executable('bench_scale', 'tests/scale.c',
    include_directories : incdir,
    link_with : lmk_rt,
    dependencies : example_deps,
)
benchmark('lifetime ledgers, retention and parked stacks', scale_bench)

fairness_test = executable('test_fairness', 'tests/fairness.c',
    include_directories : incdir,
    link_with : lmk_rt,
    dependencies : example_deps,
)
test('CPU checkpoints, timers and descriptor readiness', fairness_test, timeout : 10)

test('native and managed lifetime boundaries', find_program('python3'),
    args : [files('tests/ownership.py'), region_test])
test('small task stacks', tasks_test, env : ['LMK_TASK_STACK_KB=64'], args : ['64'])
test('invalid stack configuration uses default', tasks_test,
    env : ['LMK_TASK_STACK_KB=8'], args : ['256'])

lookup_bench = executable('bench_lookup', 'tests/lookup.c',
    include_directories : incdir,
    link_with : lmk_rt,
    dependencies : example_deps,
)
benchmark('interior pointer lookup locality', lookup_bench)
