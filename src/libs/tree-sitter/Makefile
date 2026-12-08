# Compiling 'tree-sitter' as a static library
#

# Output directory for object files (*.o)
BUILDDIR	:= ../../../build/libs/tree-sitter
# Names of the output binary files
TARGET		:= $(BUILDDIR)/libtree-sitter.a

# Compiler flags
CFLAGS ?= -Wall -Wextra -Wshadow -Wpedantic \
		  -Werror=incompatible-pointer-types \
		  -Werror=strict-aliasing -Wstrict-aliasing=2 \
		  -O3
override CFLAGS += -std=c11 -fvisibility=hidden
override CFLAGS += -D_POSIX_C_SOURCE=200112L -D_DEFAULT_SOURCE -D_BSD_SOURCE -D_DARWIN_C_SOURCE

# collect sources
SRC := $(wildcard src/*.c)
# do not double-include amalgamation
SRC := $(filter-out src/lib.c,$(SRC))

# List of the associated object files for sources
OBJS := $(SRC:.c=.o)
OBJS := $(addprefix $(BUILDDIR)/, $(OBJS))

# Dependency files
DEPS := $(OBJS:.o=.d)

# Default action
all: $(TARGET)

# Archive all object files into a static library
$(TARGET): $(OBJS)
	@echo [AR] Archiving objects into $@:
	@$(AR) rcs "$@" $^

# Specify how to compile the *.c files
$(BUILDDIR)/%.o: %.c
	@"mkdir" -p $(dir $@)
	@echo [CC]: $<
	@$(CC) $(CFLAGS) -Isrc -I./include $(ARCH_FLAGS) -c $< -o $@

.PHONY: all

# Include dependency files
-include $(DEPS)
