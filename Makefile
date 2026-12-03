CXX ?= g++
CXXFLAGS ?= -std=c++17 -Wall -Wextra -Wpedantic -pthread -O2
LDFLAGS ?=

ifeq ($(OS),Windows_NT)
LDFLAGS += -static
TARGET ?= lab1_monitor.exe
else
TARGET ?= lab1_monitor
endif

SRC_COMMON = src/Event.cpp src/Monitor.cpp src/Producer.cpp src/Consumer.cpp

.PHONY: all clean

all: $(TARGET)

$(TARGET): $(SRC_COMMON) src/main.cpp
	$(CXX) $(CXXFLAGS) -Isrc $^ $(LDFLAGS) -o $@

clean:
	rm -f lab1_monitor lab1_monitor.exe
