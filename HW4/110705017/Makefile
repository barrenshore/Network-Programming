# Makefile for HTTP Server, Console CGI, and CGI Server (Windows)

# Compiler and linker flags
CXX = g++
CXXFLAGS = -std=c++17 -Wall -Wextra
LDFLAGS = -lboost_system -lpthread

# Windows-specific flags for Part 2
WIN_CXXFLAGS = -std=c++14
WIN_LDFLAGS = -lws2_32 -lwsock32 -lboost_filesystem -lboost_system

# Target executables
HTTP_SERVER = http_server
CONSOLE_CGI = console.cgi
CGI_SERVER = cgi_server.exe

# Source files
HTTP_SERVER_SRC = http_server.cpp
CONSOLE_CGI_SRC = console.cpp
CGI_SERVER_SRC = cgi_server.cpp

# Default target
all: part1 part2

# Part 1 target - builds Linux targets
part1: $(HTTP_SERVER) $(CONSOLE_CGI)

# HTTP Server build rule
$(HTTP_SERVER): $(HTTP_SERVER_SRC)
	$(CXX) $(CXXFLAGS) -o $@ $< $(LDFLAGS)

# Console CGI build rule
$(CONSOLE_CGI): $(CONSOLE_CGI_SRC)
	$(CXX) $(CXXFLAGS) -o $@ $<

# Part 2 target - builds Windows CGI server
part2: $(CGI_SERVER)

# CGI Server build rule for Windows
$(CGI_SERVER): $(CGI_SERVER_SRC)
	$(CXX) $(WIN_CXXFLAGS) -o $@ $< $(WIN_LDFLAGS)

# Clean rule
clean:
	rm -f $(HTTP_SERVER) $(CONSOLE_CGI) $(CGI_SERVER)

# Phony targets
.PHONY: all part1 part2 clean
