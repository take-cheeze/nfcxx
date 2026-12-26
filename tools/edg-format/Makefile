ROOT := $(abspath ../..)
EDG_OUT ?= $(ROOT)/build/edg-format
EDG_FE_LIB := $(EDG_OUT)/cmake/src/edg-format-fe/libedgformat-fe.a
EDG_SOFTFLOAT := $(wildcard $(EDG_OUT)/cmake/lib/libsoftfloat.a $(EDG_OUT)/cmake/src/edg-format-fe/libsoftfloat.a $(EDG_OUT)/cmake/3rd/*/libsoftfloat.a)
BIN := $(EDG_OUT)/edg-format

CXX ?= g++
CXXFLAGS := -O2 -std=c++17 -Wall -Wextra -Wno-unused-parameter -flto

SRCS := main.cc style.cc token.cc unwrapped_line.cc annotator.cc formatter.cc
HDRS := $(wildcard *.h)
OBJS := $(patsubst %.cc,$(EDG_OUT)/obj/%.o,$(SRCS))

.PHONY: all clean

all: $(BIN)

$(EDG_OUT)/obj/%.o: %.cc $(HDRS)
	@mkdir -p $(dir $@)
	$(CXX) $(CXXFLAGS) -c $< -o $@

$(BIN): $(OBJS) $(EDG_FE_LIB)
	@mkdir -p $(dir $@)
	$(CXX) $(CXXFLAGS) $(OBJS) $(EDG_FE_LIB) $(EDG_SOFTFLOAT) -lm -lpthread -o $@

clean:
	rm -rf $(EDG_OUT)/obj $(BIN)
