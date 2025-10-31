.PHONY: all clean copy
BIN = ../bin
PROGRAMS = noop number removetag removetag0

CC = g++

CXXFLAGS = --std=c++17 -O3

all: $(BIN) $(PROGRAMS) copy

$(BIN):
	mkdir -p $@

$(PROGRAMS): %: %.cpp
	$(CC) $(CXXFLAGS) $< -o $(BIN)/$@

copy:
	cp /bin/ls /bin/cat $(BIN)/

clean:
	cd $(BIN)/ && rm -f $(PROGRAMS)