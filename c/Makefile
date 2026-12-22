CC ?= gcc
CFLAGS ?= -std=c11 -Wall -Wextra -O2

PARSE_OBJ = lexer.o ast.o parser.o main.o
FUN_OBJ = lexer.o ast.o parser.o vm.o fun.o
HEADERS = lexer.h ast.h parser.h vm.h

all: fun-parse fun

fun-parse: $(PARSE_OBJ)
	$(CC) $(CFLAGS) -o $@ $(PARSE_OBJ)

fun: $(FUN_OBJ)
	$(CC) $(CFLAGS) -o $@ $(FUN_OBJ) -lm

# The prelude is shared with the JavaScript and C++ VMs: built in as a string literal, a line per line
prelude.inc: ../js/prelude.fun
	sh embed.sh $< > $@

vm.o: vm.c prelude.inc $(HEADERS)
	$(CC) $(CFLAGS) -c vm.c

%.o: %.c $(HEADERS)
	$(CC) $(CFLAGS) -c $<

test: all
	./test.sh

clean:
	rm -f *.o prelude.inc fun-parse fun fun-parse.exe fun.exe

.PHONY: all test clean
