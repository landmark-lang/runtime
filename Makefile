# define the C compiler to use
CC = gcc

# define any compile-time flags
CFLAGS = -Wall -g

# define any directories containing header files other than /usr/include
INCLUDES = -I/usr/local/include -I./include -I../src/include

# define library paths in addition to /usr/lib
LFLAGS = -L/usr/lib  -L./lib

# define any libraries to link into executable:
LIBS = 

# define the C source files
SRCS = $(shell find src/ -maxdepth 4 -type f -regex ".*\.c")

# define the C object files 
OBJS = $(SRCS:.c=.o)

# define the executable file 
MAIN = ../bin/lmk

#
# The following part of the makefile is generic; it can be used to 
# build any executable just by changing the definitions above and by
# deleting dependencies appended to the file from 'make depend'
#

ifeq ($(BUILD),debug)
# Debug
CFLAGS += -O3 -DNDEBUG -D_GLIBCXX_DEBUG
LDFLAGS +=
else
# Release mode
CFLAGS += -O3 -DNDEBUG -D_GLIBCXX_DEBUG
LDFLAGS += -s
endif

.PHONY: depend clean

all:    $(MAIN)
	@echo  Landmark compiler has been built

$(MAIN): $(OBJS) 
	$(CC) $(CFLAGS) $(INCLUDES) -o $(MAIN) $(OBJS) $(LFLAGS) $(LIBS)

.c.o:
	$(CC) $(CFLAGS) $(INCLUDES) -c $<  -o $@

clean:
	$(RM) $(OBJS) **~  vgcore.*

depend: $(SRCS)
	makedepend $(INCLUDES) $^

# DO NOT DELETE THIS LINE -- make depend needs it
