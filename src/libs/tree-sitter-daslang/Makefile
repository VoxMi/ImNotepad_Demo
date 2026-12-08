# Compiling 'tree-sitter-daslang' as a dynamic library
#

# Output directory for object files (*.o)
BUILDDIR	:= ../../../build/libs/tree-sitter-daslang
# Names of the output binary files
TARGET		:= $(BUILDDIR)/tree-sitter-daslang.so

# List of the associated object files for sources
OBJS += src/parser.o src/scanner.o
OBJS := $(addprefix $(BUILDDIR)/, $(OBJS))

# Dependency files
DEPS := $(OBJS:.o=.d)

# Default action
all: $(TARGET)

# Link all object files into a shared library
$(TARGET): $(OBJS)
	@"mkdir" -p $(dir $@)
	@echo [LD] Linking shared library $@:
	@$(CC) -shared -o "$@" $^

# Specify how to compile the *.c files
$(BUILDDIR)/%.o: %.c
	@"mkdir" -p $(dir $@)
	@echo [CC]: $<
	@$(CC) $(CFLAGS) -fPIC -I./src -c $< -o $@

# Include dependency files
-include $(DEPS)
