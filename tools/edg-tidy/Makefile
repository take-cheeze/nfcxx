ROOT := $(abspath ../..)
EDG_OUT ?= $(ROOT)/build/edg-tidy
EDG_FE_LIB := $(EDG_OUT)/cmake/src/edg-tidy-fe/libedgtidy-fe.a
EDG_SOFTFLOAT := $(wildcard $(EDG_OUT)/cmake/lib/libsoftfloat.a $(EDG_OUT)/cmake/src/edg-tidy-fe/libsoftfloat.a $(EDG_OUT)/cmake/3rd/*/libsoftfloat.a)
BIN := $(EDG_OUT)/edg-tidy

CXX ?= g++
CXXFLAGS := -O2 -std=c++17 -Wall -Wextra -Wno-unused-parameter

SRCS := main.cc config.cc tier1_checks.cc tier2_checks.cc include_cycle.cc macros.cc include_cleaner.cc fixes.cc $(wildcard ext/*.cc)
HDRS := $(wildcard *.h) include_cleaner_std.inc fixes_more.inc
CXXFLAGS += -I.
OBJS := $(patsubst %.cc,$(EDG_OUT)/obj/%.o,$(SRCS))

.PHONY: all clean

all: $(BIN)

$(EDG_OUT)/obj/%.o: %.cc $(HDRS)
	@mkdir -p $(dir $@)
	$(CXX) $(CXXFLAGS) -c $< -o $@

$(BIN): $(OBJS) $(EDG_FE_LIB)
	@mkdir -p $(dir $@)
	$(CXX) $(CXXFLAGS) $(OBJS) $(EDG_FE_LIB) $(EDG_SOFTFLOAT) -lm -lpthread $(EDG_TIDY_LDFLAGS) -o $@

clean:
	rm -rf $(EDG_OUT)/obj $(BIN)
