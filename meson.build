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
lib_args = ['-DBUILDING_MESON_LIBRARY', '-Wall', '-g', '-lstatic', '-pthread']

# To resolve our libraries.
lib_path = meson.current_source_dir() / 'lib/x86_64-linux'
libuv = cc.find_library('uv_stat', dirs : lib_path)
sqlite = cc.find_library('sqlite3', dirs : lib_path)
raylib = cc.find_library('raylib', dirs : lib_path)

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

    # Memory
    'src/mem/alloc.c',
    'src/mem/arena.c',
    'src/mem/lifetime.c',

    # For async operations and tasks.
    'src/task/thread.c',
    'src/task/runtime.c',

    # For types and type management
    'src/types/reflect.c',
    'src/types/string.c',

    # Linking entry point.
    'src/entry.c',
]

# Building the entire thing.
static_library(
    'lmk_rt', sources,
    install : true,
    c_args : lib_args,
    include_directories : incdir,
    dependencies : [libuv, sqlite, raylib]
)
