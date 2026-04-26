# Our project defnition.
project(
    'runtime', 'c',
    version : '1.0.0',
    default_options : ['warning_level=3', 'c_std=c18']
)

# First, for our compiler and target language.
cc = meson.get_compiler('c')
incdir = include_directories(['include', '/usr/local/include/'])

# These arguments are only used to build the shared library
# not the executables that use the library.
lib_args = ['-DBUILDING_MESON_LIBRARY', '-Wall', '-g', '-lstatic']

# To resolve our libraries.
lib_path = meson.current_source_dir() / 'lib/x86_64-linux'
libuv = cc.find_library('uv_stat', dirs : lib_path)
sqlite = cc.find_library('sqlite3', dirs : lib_path)
raylib = cc.find_library('raylib', dirs : lib_path)

# Building the entire thing.
shared_library(
    'lmk_rt', 'src/entry.c',
    install : true,
    c_args : lib_args,
    include_directories : incdir,
    dependencies : [libuv, sqlite, raylib]
)
