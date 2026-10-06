CXX      ?= clang++
CXXFLAGS := -std=c++20 -O3 -march=native -fno-omit-frame-pointer -Wall -Wextra -Werror -pthread
BUILD := build

all: $(BUILD)/lock_free_execution $(BUILD)/lock_free_execution_tsan

$(BUILD)/lock_free_execution: src/lock_free_execution.cpp src/portfolio.h src/mpmc_queue.h | $(BUILD)
	$(CXX) $(CXXFLAGS) -o $@ $<

$(BUILD)/lock_free_execution_tsan: src/lock_free_execution.cpp src/portfolio.h src/mpmc_queue.h | $(BUILD)
	$(CXX) $(CXXFLAGS) -O1 -fsanitize=thread -o $@ $<

$(BUILD):
	mkdir -p $(BUILD)

clean:
	rm -rf $(BUILD)

.PHONY: all clean
