CXX ?= g++
CXXFLAGS ?= -std=c++23 -Wall -Wextra -O2

PARSE_OBJ = lexer.o ast.o parser.o main.o
FUN_OBJ = lexer.o ast.o parser.o vm.o fun.o
HEADERS = lexer.hpp ast.hpp parser.hpp vm.hpp

all: fun-parse fun

fun-parse: $(PARSE_OBJ)
	$(CXX) $(CXXFLAGS) -o $@ $(PARSE_OBJ)

fun: $(FUN_OBJ)
	$(CXX) $(CXXFLAGS) -o $@ $(FUN_OBJ)

# The prelude is shared with the JavaScript VM: built in as a raw string literal
prelude.inc: ../js/prelude.fun
	{ printf 'R"fun('; cat $<; printf ')fun"'; } > $@

vm.o: vm.cpp prelude.inc $(HEADERS)
	$(CXX) $(CXXFLAGS) -c vm.cpp

%.o: %.cpp $(HEADERS)
	$(CXX) $(CXXFLAGS) -c $<

test: all
	./test.sh

clean:
	rm -f *.o prelude.inc fun-parse fun fun-parse.exe fun.exe

.PHONY: all test clean
