#pragma once

#include <stdexcept>
#include <string_view>

namespace fun {

// A syntax error, an error while loading, or a runtime error, with its position in the message
struct FunError : std::runtime_error {
    using std::runtime_error::runtime_error;
};

// Loads the prelude (js/prelude.fun, built in) and a program, then runs main
void run_program(std::string_view src);

}  // namespace fun
