// fun-parse: parses a program in the redesigned fun and prints its syntax tree.
//   fun-parse file.fun        prints one S-expression per definition
//   fun-parse -q file.fun     prints nothing, only syntax errors (exit code 1)

#include <fstream>
#include <iostream>
#include <iterator>
#include <span>
#include <string>
#include <string_view>

#include "parser.hpp"

int main(int argc, char **argv) {
    std::span<char *> args(argv + 1, static_cast<std::size_t>(argc - 1));
    const bool quiet = !args.empty() && std::string_view(args[0]) == "-q";
    if (quiet)
        args = args.subspan(1);
    if (args.size() != 1) {
        std::cerr << "usage: fun-parse [-q] file.fun\n";
        return 2;
    }

    std::ifstream in(args[0], std::ios::binary);
    if (!in) {
        std::cerr << "can't read " << args[0] << '\n';
        return 2;
    }
    const std::string src{std::istreambuf_iterator<char>(in), {}};

    const auto program = fun::parse_program(src);
    if (!program) {
        std::cout << program.error() << '\n';
        return 1;
    }
    if (!quiet)
        fun::print(std::cout, program->get());
    return 0;
}
