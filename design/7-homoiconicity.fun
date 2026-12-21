// SKETCH, OPEN DISCUSSION: homoiconicity, with code {...} and data [...] kept apart
//
// The price of separating [ ] and { }: in Joy or Factor a quotation *is* a list, so code is data for free.
// Here code and data are different types. The proposal: get homoiconicity back explicitly, with lossless
// conversions written with the same mirrored syntax as everything else. Nothing here is decided.

// ---------------------------------------------------------------
// Already there: quasiquotation
// ---------------------------------------------------------------
// The value of n is put into the code when adder runs: Lisp's `(+ x ,n), with the variable as the unquote.
n adder => {x => x n +} ;

// ---------------------------------------------------------------
// Data into code: "..." inside { }
// ---------------------------------------------------------------
// Spreads a list's items as code. Each item becomes the code that "does" it:
//   5, "hi", #red, [1 2], (a=1)   pushes it
//   'sq                           calls sq           (a function in code position is called)
//   '+                            applies +
//   {x => ...}                    calls it
// To push a function from spliced code, wrap it: {'sq} is code that pushes sq.
ops compile => {ops...} ;

// ---------------------------------------------------------------
// Code into data: "..." in a pattern
// ---------------------------------------------------------------
// The mirror: {ops...} builds code, the pattern {items...} takes it apart, as [x xs...] does for lists.
{items...} decompile => items ;

main => [1 '+] compile show          // {1 +}
        5 [1 '+] compile . show      // 6
        {2 sq} decompile show ;      // [2 'sq]

// ---------------------------------------------------------------
// Two levels
// ---------------------------------------------------------------
// 1. Code with no inputs ({1 +}): its data form is just a list. Joy-style, cheap, covers most metaprogramming.
// 2. Code with clauses ({x => x 1 +}): needs a data form for clauses, patterns and names, for example
//      [(#clause inputs=[#x] body=[#x 1 '+])]
//    with names as tags. That's what macros would need; level 1 would be its special case
//    "one clause, no inputs".

// ---------------------------------------------------------------
// Open edges
// ---------------------------------------------------------------
// - Typing: compile is {[any...] => {S => T}}; the effect of the result is unknown before running,
//   so the checker treats it as something callable it can't see into.
// - Closures: {x => x n +} with n = 5 decompiles with 5 put in; the name n is gone.
// - Named functions: does 'sq decompile give its clauses? Useful for debugging, but every function's
//   source becomes inspectable.
// - eval of a string is parsing: a separate question, left out.
