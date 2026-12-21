#pragma once

#include <expected>
#include <string>
#include <string_view>

#include "ast.hpp"

namespace fun {

// Parses a whole program, or returns "line L, column C: Syntax error: ..." for the first error.
// The tree copies what it needs: src can go away afterwards.
std::expected<NodePtr, std::string> parse_program(std::string_view src);

}  // namespace fun
