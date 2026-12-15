CXX ?= g++
CXXFLAGS ?= -std=c++17 -Wall -Wextra -Wpedantic -O2
LDFLAGS ?=

TARGET ?= server
SRC_COMMON = src/SignalHandler.cpp src/TcpServer.cpp

.PHONY: all clean

all: $(TARGET)

$(TARGET): $(SRC_COMMON) src/main.cpp
	$(CXX) $(CXXFLAGS) -Isrc $^ $(LDFLAGS) -o $@

clean:
	rm -f $(TARGET)
