// SKETCH: list and object builders (possible because lists are data, see 2-code-or-data.fun)
//
// In a body, a list literal runs its contents, and everything the code leaves becomes the list.
// "[" marks the stack height; at "]" everything above the mark is wrapped into one list.
//
//   [1 2 3]        builds [1 2 3]    literals push themselves: plain literals mean what they mean today
//   [1 2 +]        builds [3]
//   [x x]          builds [5 5]      with x = 5
//   []             builds []
//   [[1 2 +] 4]    builds [[3] 4]    builders nest
//
// The pairing of brackets: [ ... ] runs now and collects the values, { ... } keeps the code for later.
//
// In a body, "..." takes the list on top of the stack and pushes its items: the mirror of patterns.
//   [x xs...] in a pattern takes a list apart; [x xs...] in a body puts it back together.

xs ys concat => [xs... ys...] ;

[]        reverse => [] ;
[x xs...] reverse => [xs reverse... x] ;

[]        _  map => [] ;
[x xs...] fn map => [x fn .  xs fn map...] ;

// One branch leaves x, the other nothing: what ends up in the list is just what the code leaves
[]        _  filter => [] ;
[x xs...] fn filter => [x fn . {x} {} if  xs fn filter...] ;

// 0 n range builds [0 1 ... n-1]: while i < n, leave i and the rest of the range; then nothing
i n range => [i n < {i  i 1 + n range...} {} if] ;

// Objects work the same way: each field runs its code until the next "key="
()      _  mapTree => () ;
(v l r) fn mapTree => (v= v fn .  l= l fn mapTree  r= r fn mapTree) ;

// Spreading an object inside an object builder: the mirror of (a rest...) in patterns
(a rest...) incrementA => (a= a 1 +  rest...) ;

main => [1 2] [3] concat show
        [1 2 3] reverse show
        [1 2 3] {x => x 10 *} map show
        [1 2 3 4] {2 % 0 ==} filter show
        0 5 range show
        (a=1 b=2) incrementA show ;

// ---------------------------------------------------------------
// Corner cases
// ---------------------------------------------------------------
//
// 1. Taking values from below the mark is an error: "1 [2 +]" doesn't build [3].
//    [x f], with f taking two values, fails when running (and before running if f has a type).
//
// 2. Operators in data: "[+]" now runs "+". A list holding an operator needs "'+",
//    as "'sq" for functions (today operators can't be quoted). Operator patterns become ['+].
//
// 3. Function names call, variables push: [sq] calls sq, ['sq] holds the function, [f] holds the value of f.
//    (Today [f] runs f when the quotation is applied.)
//
// 4. Recursion inside a builder isn't a tail call: [x fn . xs fn map...] keeps one mark per level,
//    as "::" does today. A loop written with a builder doesn't run in constant space.
//
// 5. Types when the number of values left varies: in filter one branch leaves x and the other nothing,
//    so the result widens to [a...] instead of a fixed tuple.
//
// 6. Objects: each field must leave exactly one value ((a= ) and (a= 1 2) are errors),
//    a key can't repeat ((a=1 a=2)), and (rest... b=2) spreads an object.
//
// 7. "..." on something that isn't a list is a type error; on an object, only inside an object builder.
//
// 8. Function literals are data: [{x => x} 'sq] is a list of two functions.
//
// 2 and 3 change the meaning of code that works today; the rest need clear errors.
