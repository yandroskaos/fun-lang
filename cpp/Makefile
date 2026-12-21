CXX ?= g++
CXXFLAGS ?= -std=c++23 -Wall -Wextra -O2

OBJ = lexer.o ast.o parser.o main.o

fun-parse: $(OBJ)
	$(CXX) $(CXXFLAGS) -o $@ $(OBJ)

%.o: %.cpp lexer.hpp ast.hpp parser.hpp
	$(CXX) $(CXXFLAGS) -c $<

test: fun-parse
	./test.sh

clean:
	rm -f $(OBJ) fun-parse fun-parse.exe

.PHONY: test clean
