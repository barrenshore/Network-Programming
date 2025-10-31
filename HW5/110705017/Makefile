CXX = g++
CXXFLAGS = -std=c++17 -Wall -pedantic -pthread -lboost_system

.PHONY: all clean

all: socks_server pj5.cgi

socks_server: socks_server.cpp
	$(CXX) $^ -o $@ $(CXXFLAGS)

pj5.cgi: console.cpp
	$(CXX) $^ -o $@ $(CXXFLAGS)

clean:
	rm -f socks_server pj5.cgi *.o