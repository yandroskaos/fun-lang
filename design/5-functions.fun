// SKETCH: functions as a name, one optional type and a set of clauses
//
// The rule: a function is one name, with at most one type, and a set of clauses.
// The most specific clause that matches runs, whatever the order and whatever form added it.
//
//   'fact : {number => number} ;     gives the function its type
//   0 fact => 1 ;                    adds the clause {0 => 1}
//   'fact = {0 => 1 | n => ...} ;    adds all the clauses of the literal
//   'fact : {...} = {...} ;          both at once
//
// "fact" is the call, "'fact" is the function value: so the whole-function type and value use 'fact.

// ---------------------------------------------------------------
// Three equivalent ways to write fact
// ---------------------------------------------------------------

// 1. Type, then clauses as definitions
'fact : {number => number} ;
0 fact => 1 ;
n fact => n 1 - fact n * ;

// 2. Type and clauses as one item, name:type=value
'fact : {number => number} = {0 => 1 | n => n 1 - fact n *} ;

// 3. Types inline in each clause: before the name, the inputs; on the name, what the call leaves
0        fact:number => 1 ;
n:number fact:number => n 1 - fact n * ;

// ---------------------------------------------------------------
// Types in the head
// ---------------------------------------------------------------
// The head is a picture of the call: "n fact" on the stack, and fact:number says what that call leaves.
// After ":" everything is a type, so results are named with types, not with the inputs' names.

[x:a xs:a...] fn:{a => b} map:[b...] => [x fn .  xs fn map...] ;
[]            _           map:[]     => [] ;

a:t b:u swap:<u t> => b a ;          // several results: <u t>, two values on the stack; a list would be [u t]
x       drop:<>    => ;              // no results: <>, an empty stack segment (void)
pi:number          => 3 ;            // a constant is a definition with no inputs

n:number adder:{number => number} => {x => x n +} ;   // returns a function: the type of the call is a function type

// The same functions with whole-function types
'map   : {[a...] {a => b} => [b...]} ;
'swap  : {t u => u t} ;
'drop  : {t => <>} ;
'adder : {number => {number => number}} ;

// The same types, written as heads without a body: the type written the way definitions are written.
// Both notations stay: heads pair with clauses, {... => ...} pairs with literals (and types parameters, fn:{a => b}).
xs:[a...] fn:{a => b} map:[b...] ;
a:t b:u swap:<u t> ;

// An anonymous literal with a type: the item name:type=value, without the name
main2 => 4 :{number => number}={x => x 1 +} . show ;

// ---------------------------------------------------------------
// Without any types: everything still works at runtime
// ---------------------------------------------------------------
// Types in input patterns are matchers (they choose the clause), everything else is a promise checked before running.
// Type variables exist only before running: at runtime [x:a xs:a...] behaves like [x xs...].
x   dupU  => x x ;
x y swapU => y x ;
0 factU => 1 ;                    // the value 0 is more specific than the name n
n factU => n 1 - factU n * ;

// ---------------------------------------------------------------
// Self-reference in an anonymous literal: rec
// ---------------------------------------------------------------
// rec is the innermost function literal, and behaves like a function name: rec calls it, 'rec pushes it.
// Inside a named function, rec is the same as its name.

main => 5 {0 => 1 | n => n 1 - rec n *} . show       // 120
        [1 2 3] {x => x x *} map show ;

// ---------------------------------------------------------------
// Summary
// ---------------------------------------------------------------
//   x:t before the name        the type of an input
//   name:t in a head           the type of what the call leaves; <u t> for several, <> for none
//   'name : {S => T}           the type of the whole function
//   'name = {...}              clauses of the whole function
//   rec                        the function literal it is in
//
// To decide:
//   - one type per name: is a second "'fact : ..." an error, or another overload (a type per clause group)?
//   - clause types (fact:number) and the whole-function type: checked against each other, or either one alone?
//   - can clauses come from different forms for the same name (1 and 2 mixed)? The rule says yes.
