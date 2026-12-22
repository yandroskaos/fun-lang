#ifndef FUN_VM_H
#define FUN_VM_H

// Loads the prelude (js/prelude.fun, built in) and a program, then runs main. A syntax error, an error while
// loading or a runtime error prints "line L, column C: ..." and exits with code 1.
void run_program(char const* const source);
#endif
