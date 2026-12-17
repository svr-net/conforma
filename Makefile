# Direct compiler build without CMake. Zero external dependencies.
#
#   make                 # build/make/conforma and build/make/test_conforma with g++
#   make CXX=clang++     # same with clang
#   make test            # build and run the test binary
#
# Equivalent single commands (what this Makefile runs, minus the object caching):
#   g++ -std=c++20 -O2 -Wall -Wextra -Wpedantic -pthread -Iinclude -Isrc \
#       src/common.cpp src/geometry.cpp src/quantum.cpp src/actor.cpp src/lexer.cpp \
#       src/parser.cpp src/typecheck.cpp src/ir.cpp src/engine.cpp src/interop.cpp \
#       src/bench.cpp src/main.cpp -o conforma
CXX      ?= g++
CXXSTD   ?= -std=c++20
CXXFLAGS ?= -O2
WARN     := -Wall -Wextra -Wpedantic
BUILD    ?= build/make
EXAMPLES := $(abspath examples)

LIB_SRCS  := $(filter-out src/main.cpp,$(wildcard src/*.cpp))
TEST_SRCS := $(wildcard tests/*.cpp)
LIB_OBJS  := $(LIB_SRCS:%.cpp=$(BUILD)/%.o)
TEST_OBJS := $(TEST_SRCS:%.cpp=$(BUILD)/%.o)
FLAGS     := $(CXXSTD) $(CXXFLAGS) $(WARN) -pthread -Iinclude -Isrc -Itests \
             -DCONFORMA_EXAMPLES_DIR='"$(EXAMPLES)"'

.PHONY: all test clean
all: $(BUILD)/conforma $(BUILD)/test_conforma

$(BUILD)/%.o: %.cpp
	@mkdir -p $(dir $@)
	$(CXX) $(FLAGS) -MMD -MP -c $< -o $@

$(BUILD)/conforma: $(LIB_OBJS) $(BUILD)/src/main.o
	$(CXX) $(FLAGS) $^ -o $@

$(BUILD)/test_conforma: $(LIB_OBJS) $(TEST_OBJS)
	$(CXX) $(FLAGS) $^ -o $@

test: $(BUILD)/test_conforma
	$(BUILD)/test_conforma

clean:
	rm -rf $(BUILD)

-include $(LIB_OBJS:.o=.d) $(TEST_OBJS:.o=.d) $(BUILD)/src/main.d
