CXX ?= g++
CXXFLAGS ?= -std=c++17 -O2 -pthread -Wall -Wextra -Wno-unused-parameter
PG_CFLAGS ?= -I/usr/include/postgresql
PG_LIBS ?= -lpq

all: westaar-server

westaar-server: server.cpp vendor/httplib.h vendor/json.hpp
	$(CXX) $(CXXFLAGS) $(PG_CFLAGS) server.cpp -o westaar-server $(PG_LIBS)

run: westaar-server
	PORT=8080 DATA_DIR=./data PUBLIC_DIR=./public ./westaar-server

clean:
	rm -f westaar-server

.PHONY: all run clean
