# You will need GLFW (http://www.glfw.org):
# Linux:
#   apt-get install libglfw3-dev
#

# Source files (*.c *.cpp *.h)
SRCDIR		:= src
# Output directory for binary files
TARGETDIR	:= bin
# Output directory for object files (*.o)
BUILDDIR	:= build
# Names of the output binary files
TARGET		:= $(TARGETDIR)/imnotepad_demo

# Search the library named library when linking
LIBS := -lGL -lglfw -ltree-sitter

# Flags of target architecture
# ARCHFLAGS := 

# Compiler flags
CFLAGS := $(ARCHFLAGS) \
		  -std=c11 \
		  -Wno-implicit-function-declaration \
		  -Wno-int-conversion \
		  -Wno-unused-function \
		  -ffunction-sections \
		  -fdata-sections \
		  -O3

CXXFLAGS = $(ARCHFLAGS) \
		   -std=c++17 \
		   -Wall -Wformat -Wfatal-errors \
		   -Wno-unused-function \
		   -ffunction-sections \
		   -fdata-sections \
		   `pkg-config --cflags glfw3` \
		   -O3

# Linker flags
LDFLAGS := $(ARCHFLAGS) \
		   $(LIBS) \
		   -L$(BUILDDIR)/libs/tree-sitter

# Precompiler definitions
DEFS := -D_GNU_SOURCE

export CFLAGS CXXFLAGS

# Helper function for recursively searching directories
rdir = $(sort $(dir $(wildcard $(1:=/*))) $(foreach d,$(wildcard $(1:=/*)),$(call rdir, $d)))
# Helper function for recursively searching for files of a given extension
rwildcard = $(foreach d,$(wildcard $(1:=/*)),$(call rwildcard,$d,$2) $(filter $(subst *,%,$2),$d))

# Special include directories
INCLUDE := $(foreach d, $(call rdir, $(SRCDIR)), $(addprefix -I./, $d))

# List of the source files (*.c and *.s)
SRCS := $(call rwildcard, $(SRCDIR),*.c *.cpp *.s)
SRCS := $(filter-out $(SRCDIR)/libs/tree-sitter/%, $(SRCS))
SRCS := $(filter-out $(SRCDIR)/libs/tree-sitter-cpp/%, $(SRCS))
SRCS := $(filter-out $(SRCDIR)/libs/tree-sitter-daslang/%, $(SRCS))
SRCS := $(filter-out $(SRCDIR)/libs/tree-sitter-glsl/%, $(SRCS))

# List of the associated object files for sources
OBJS =	$(patsubst $(SRCDIR)/%.c, $(BUILDDIR)/%.o, $(filter %.c,$(SRCS))) \
		$(patsubst $(SRCDIR)/%.cpp, $(BUILDDIR)/%.o, $(filter %.cpp,$(SRCS))) \
		$(patsubst $(SRCDIR)/%.s, $(BUILDDIR)/%.o, $(filter %.s,$(SRCS)))

# Dependency files
DEPS := $(OBJS:.o=.d)

# Default action
all: makedir tree-sitter tree-sitter-cpp tree-sitter-daslang tree-sitter-glsl $(TARGET)

# Specify how to compile the target
$(TARGET): $(OBJS)
	@echo [LD]: $^
	@$(CXX) -o $@ $(OBJS) $(LDFLAGS)

# Specify how to compile the *.c files
$(BUILDDIR)/%.o: $(SRCDIR)/%.c
	@"mkdir" -p $(dir $@)
	@echo [CC]: $<
	@$(CC) $(CFLAGS) $(DEFS) $(INCLUDE) -I./src $(ARCH_FLAGS) -c $< -o $@

# Specify how to compile the *.cpp files
$(BUILDDIR)/%.o: $(SRCDIR)/%.cpp
	@"mkdir" -p $(dir $@)
	@echo [CXX]: $<
	@$(CXX) $(CXXFLAGS) $(DEFS) $(INCLUDE) -I./src $(ARCH_FLAGS) -c $< -o $@

print:
	@echo $(SRCS)

# Create necessary directories
makedir:
	@"mkdir" -p $(TARGETDIR)
	@"mkdir" -p $(TARGETDIR)/resources/grammars
	@"mkdir" -p $(BUILDDIR)

# Build tree-sitter
tree-sitter:
	$(MAKE) -C src/libs/tree-sitter

# Build tree-sitter-cpp
tree-sitter-cpp:
	$(MAKE) -C src/libs/tree-sitter-cpp
	@"printf" "[CP]: "
	@"cp" -fv ./$(BUILDDIR)/libs/tree-sitter-cpp/tree-sitter-cpp.so ./$(TARGETDIR)/resources/grammars/cpp.so

# Build tree-sitter-daslang
tree-sitter-daslang:
	$(MAKE) -C src/libs/tree-sitter-daslang
	@"printf" "[CP]: "
	@"cp" -fv ./$(BUILDDIR)/libs/tree-sitter-daslang/tree-sitter-daslang.so ./$(TARGETDIR)/resources/grammars/daslang.so

# Build tree-sitter-glsl
tree-sitter-glsl:
	$(MAKE) -C src/libs/tree-sitter-glsl
	@"printf" "[CP]: "
	@"cp" -fv ./$(BUILDDIR)/libs/tree-sitter-glsl/tree-sitter-glsl.so ./$(TARGETDIR)/resources/grammars/glsl.so

# Remove binaries
clean:
	@"rm" -fr $(BUILDDIR)

.PHONY: all makedir tree-sitter tree-sitter-cpp tree-sitter-daslang tree-sitter-glsl

# Include dependency files
-include $(DEPS)
