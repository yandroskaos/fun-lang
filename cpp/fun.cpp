// fun: runs a program in the redesigned fun.
//   fun file.fun        runs main; errors print as "line L, column C: ..." with exit code 1

#include <fstream>
#include <iostream>
#include <iterator>
#include <string>

#include "vm.hpp"

int main(int argc, char **argv) {
    if (argc != 2) {
        std::cerr << "usage: fun file.fun\n";
        return 2;
    }
    std::ifstream in(argv[1], std::ios::binary);
    if (!in) {
        std::cerr << "can't read " << argv[1] << '\n';
        return 2;
    }
    const std::string src{std::istreambuf_iterator<char>(in), {}};
    try {
        fun::run_program(src);
    } catch (const fun::FunError &e) {
        std::cout << e.what() << '\n';
        return 1;
    }
    return 0;
}
