CC ?= gcc
CFLAGS ?= -std=c11 -Wall -Wextra -O2

OBJ = lexer.o ast.o parser.o main.o

fun-parse: $(OBJ)
	$(CC) $(CFLAGS) -o $@ $(OBJ)

%.o: %.c lexer.h ast.h parser.h
	$(CC) $(CFLAGS) -c $<

test: fun-parse
	./test.sh

clean:
	rm -f $(OBJ) fun-parse fun-parse.exe

.PHONY: test clean
