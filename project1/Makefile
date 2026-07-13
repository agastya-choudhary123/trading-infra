CXX      ?= clang++
CXXFLAGS := -std=c++20 -O3 -march=native -fno-omit-frame-pointer -Wall -Wextra -Werror -pthread
LDLIBS   ?=

BUILD := build

all: $(BUILD)/market_data_feed $(BUILD)/feed_generator

$(BUILD)/market_data_feed: src/market_data_feed.cpp src/protocol.h src/order_book.h src/ring_buffer.h | $(BUILD)
	$(CXX) $(CXXFLAGS) -o $@ $< $(LDLIBS)

$(BUILD)/feed_generator: src/feed_generator.cpp src/protocol.h | $(BUILD)
	$(CXX) $(CXXFLAGS) -o $@ $<

$(BUILD):
	mkdir -p $(BUILD)

clean:
	rm -rf $(BUILD)

.PHONY: all clean
