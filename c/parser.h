#ifndef FUN_PARSER_H
#define FUN_PARSER_H

#include "ast.h"

// Parses a whole program. On a syntax error, prints "line L, column C: Syntax error: ..." and returns NULL.
Node* parse_program(char const* const source);
#endif
