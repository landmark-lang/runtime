# define the C compiler to use
CC = zig cc

# Our archiver
AR = zig ar

# The Windows target
TARGET_WINDOWS=x86_64-windows

# The Linux target
TARGET_LINUX=x86_64-linux-musl

# define any compile-time flags
CFLAGS = -Wall -g

# define any directories containing header files other than /usr/include
INCLUDES = -I/usr/local/include -I./include

# define library paths in addition to /usr/lib
LFLAGS = -L/usr/lib  -L./lib

# define any libraries to link into executable:
LIBS = 

# define the C source files
SRCS = $(shell find src/ -maxdepth 4 -type f -regex ".*\.c")

# define the C object files 
OBJS = $(SRCS:.c=.o)

# The final library is as follows.
MAIN = ../util/lmk_rt/librt_lmk.$(TARGET).a

#
# The following part of the makefile is generic; it can be used to 
# build any executable just by changing the definitions above and by
# deleting dependencies appended to the file from 'make depend'
ifeq ($(BUILD),debug)
# Debug
CFLAGS += -DNDEBUG -D_GLIBCXX_DEBUG
LDFLAGS += -s
else
# Release mode
CFLAGS += -O3
LDFLAGS +=
endif

.PHONY: depend clean clear win_amd64_d linux_amd64_d win_amd64 linux_amd64

all:    $(MAIN)
	@echo  Landmark runtime has been built

$(MAIN): $(OBJS) 
	$(AR) rs $@ $^

.c.o:
	$(CC) $(CFLAGS) $(INCLUDES) -c $<  -o $@ --target=$(TARGET)

clean:
	$(RM) $(OBJS) **~ vgcore.* perf.data* ../**/main.lib ../**/*.pdb

clear:
	clear

win_amd64_d:
	make TARGET=x86_64-windows BUILD=debug

linux_amd64_d:
	make TARGET=x86_64-linux-musl BUILD=debug

win_amd64:
	make TARGET=x86_64-windows BUILD=release

linux_amd64:
	make TARGET=x86_64-linux-musl BUILD=release

# DO NOT DELETE THIS LINE -- make depend needs it
