# Redesign sketches

Exploration on the `redesign` branch. The `.fun` files here are **sketches**: nothing runs them yet. They exist to compare how each decision reads.

## Common ground (in every sketch)

- **Four kinds of brackets, one meaning each:**

  | Brackets | What | Value | Type |
  |---|---|---|---|
  | `[ ]` | list | `[1 2 +]` (builds `[3]`) | `[number...]`, `[t u]` |
  | `( )` | object | `(name="Ann" age=30)` | `(name:string age:number)` |
  | `{ }` | function | `{x => x 1 +}`, `{2 *}` | `{number => number}` |
  | `< >` | a group of several things: values on the stack, or a generic's type inputs | none: it isn't a value | `<u t>`, `<>` for none (void), `tree<number>` |

  Lists, objects and functions have types that look like their literals. A group of stack values can't be pushed as one thing, so it only has a type, with brackets used nowhere else. `[ … ]` runs now and collects the values, and `{ … }` keeps the code for later. A function literal without a top-level `=>` takes no inputs: `{2 *}`, `{"negative"}`. `<` and `>` are also operators; the parser splits tokens that start with `>` inside types (see the grammar entry), so `swap:<u t>=>` and `tree<maybe<t>>` need no spaces.
- **Literals, one per type:** `5`, `"hi"`, `true`, `#red` (a tag), `[1 2]`, `(a=1)`, and function literals `{x => x x *}`.
- **The founding item is `name:type=value`**, and every part is optional. A bare name is a name, and a bare literal or structure is a value. `:` only introduces types and `=` only introduces values, so type names aren't reserved.
- **One arrow, `=>`,** for definitions (`n fact => ...`), function literals and function types.
- **The most specific definition runs**, whatever the order. If two definitions can't be compared but could match the same values, that's an error before running.
- **Types:**
  - `number`, `string`, `boolean`, `list`, `object`, `function`, `any`
  - `[t...]` for a list of t, `[t u]` for a tuple, `(k:t)` for a record, `{S => T}` for a function
  - `<u t>` for several values on the stack, and `<>` for none (what `void` was)
  - `T | U` for a union, `tree<t>` for a generic alias, `type` for the type of types
  - lowercase names in a type are single values, capitalized names are parts of the stack

## Leaning towards

These read best so far. None of them is final.

- **Lists are data, and only `{ ... }` runs.** Lists can then be **builders**: `[1 2 +]` builds `[3]`, and `...` in a body spreads a list, mirroring the patterns. Objects work the same way: `(v= v fn .  l= l fn map)`. A field's code runs until the next `key=` or `name...`, both seen with two tokens of lookahead, so `rest...` can go anywhere. **`rest...` means the rest**: it adds only the keys the builder doesn't write itself, so `(a= a 1 +  rest...)` and `(rest...  a= a 1 +)` are the same object, and written keys always win. Between spreads, the later one wins: `(p... q...)` has every key of `p` and `q`, and a shared key comes from `q`. To choose, write the key: `(p... q...  x= p .x)`. It mirrors `(a rest...)` in patterns, where `rest` holds the keys the pattern doesn't name. `rest` isn't reserved: any name works, as in patterns. Code before the first key can also leave objects to spread, `(p .pos...  x= v)`, as `xs reverse...` does in lists; after a key it would belong to that field. See `2-code-or-data.fun` and `4-list-builder.fun`.
- **Object patterns are closed, as list patterns are.** `[x]` matches exactly one item and `(x)` exactly one key; `...` says "and possibly more" everywhere: `(x _...)`, `(x rest...)`. In object types, `r...` stands for the other keys: `'setX : {(x:a r...) b => (x:b r...)} ;`.
- **`.x` reads a field**: `p .x`, `p .pos .x`. It's the built-in shorthand for the getter `{(x:a _...) => a}`, and `'.x` is that function as a value: `points '.x map`. A setter needs no shorthand: `(o...  x= v)` replaces or adds `x`, because written keys win. Keys known only at runtime use verbs, not syntax: computed keys have no pattern to mirror. `.x` is a token, `.` stuck to a name like `'f` and `#tag`; `. x`, with a space, is still apply. See `9-accessors.fun`.
- **Value semantics is a principle.** A list or an object never changes after it's made: `set` and `(o... x= v)` give new values, `==` compares structure, and patterns take values apart. **An object is a set of keys, each with a value**: `(x=1 y=2)` and `(y=2 x=1)` are `==`, and patterns and `get` don't see an order. The order keys were written in is kept only for `show`, so a record prints as it was written: `(#person name="Ana" address=…)`. Keys known only at runtime use verbs. **A list is a table from indices to values, and an object one from strings to values, so the same verbs serve both**: `l i get` and `o "x" get` leave the value or `#none`, `l i v set` replaces an item (the index must be in the list) and `o "x" v set` adds or replaces a key, as `(o... x= v)` does. `has` tells whether a value is there, which matters when a field holds `#none` itself; `o keys` lists the keys sorted by their bytes, so equal objects give equal lists, and `o sort` is the same object shown with its keys in that order, for when equal objects must also print the same; and `o "x" remove` takes one out. `.x` stays strict: a missing field is an error, because `.x` is for shapes the program knows and `get` for data, where absence is normal. **Updates are in place when nothing else can see them.** The program can't tell the difference: a value only one reference can reach is updated where it is, and any other is copied. A body is straight-line code, so the last read of a name is known before running and moves the value instead of sharing it; reading a name earlier, putting a value inside a list or an object, taking a view of a list (`[x xs...]`) or reading a name from a closure marks the value shared, and it stays shared. So a board passed along a loop, `b i v set`, is updated in place, and keeping the old one around makes the update copy, with the same result. Persistent structures (32-way tries) can still come later for shared values, without changing the semantics.
- **A function is one name, with at most one type, and a set of clauses.** Every form adds to it: `'fact : type ;`, `0 fact => 1 ;`, `'fact = {0 => 1 ; n => ...} ;`. These are equivalent. See `5-functions.fun`.
- **`fact` is the call, and `'fact` is the function value.** So the whole-function type goes on `'fact`, and in a head `fact:number` types what the call leaves. `<u t>` means several values, and `<>` means none.
- **`'` binds a verb, and a plain name binds a noun, everywhere.** A verb calls when named and pushes with `'`; a noun pushes when named and calls with `.`. So `'fact = {…}` binds a top-level verb, and `'fn` in a pattern a local one: `[x xs...] 'fn map => [x fn  xs 'fn map...] ;`. A plain `fn` in a pattern is still a noun (`fn .` calls it). `'fn:{a => b}` types the function, as `'fact : {…}` does. At runtime, a `'fn` pattern only matches functions. `'x` for a noun is an error. The defined name in a head, `n fact => …`, is always a verb, so it needs no `'`. See `5-functions.fun`.
- **Constants are verbs with no inputs**: `pi => 3.14159 ;`, typed `pi:number` or `'pi : {=> number}`. Calling one pushes what it leaves, which is what a constant does, so every top-level name is a verb and there are no top-level nouns. It runs every time it's named, like any verb (`main` has effects); an optimizer may compute a pure one once.
- **`rec` is the function literal it's in.** It behaves like a function name: `rec` calls it and `'rec` pushes it.
- **A function's type is a set of signatures**, as its value is a set of clauses. Each clause belongs to the signature whose inputs it fits, chosen by the same most-specific rule. A clause that fits no signature is an error, and so are two ambiguous signatures. That's how `map` works over lists, objects and functions.
- **Every type that applies must hold.** A clause with its own head type (`fact:number`), under a whole-function type, is checked against both.
- **Operators are words like any other, and clauses can be native.** `'+` pushes one and `[1 '+]` holds one. Some clauses are written in Fun, others are native (C, asm…), declared with the founding item: `'sqrt : {number => number} = (#native lib="libm" name="sqrt") ;`. The built-in operators can be declared this way in a prelude written in Fun. Programs add clauses to any word, operators included, such as `+` for vectors, under the usual rules. A native clause must have a signature, its inputs and results are both checked at runtime at the boundary, and only values that can cross are allowed: numbers, strings, booleans, tags, and lists and objects of those. See `8-native.fun`. The prelude's IO verbs are native too: `show` prints a value and a newline, and `read : {=> string | #eof}` reads one line from standard input, leaving `#eof` when the input ends. See `10-tictactoe.fun`.
- **`->` names values in the middle of a body.** `-> p` takes the top value and binds it with the pattern `p`, and `-> <p q>` takes several, the last pattern being the top, as in heads: `l n count2 => n 3 % -> i   l i get 1 + -> v   l i v set ;`. What follows is any pattern: `-> [x xs...]`, `-> (x y)`, `-> 'f`, `-> n:number`. The names last until the end of the body, or of the bracket the `->` is in. It means `{p => rest} .`, a literal applied to the stack, so it adds no idea of its own; it only spares the nesting, and the stack never needs to be deep. A name already bound in the clause can't be bound again: a name means one thing throughout its clause. There's nothing to fall back on when the values don't match, since part of the body has run, so that's an error; choosing between cases is still done with clauses. `->` is the only symbol that's syntax in a body, and `<` after it opens a group, as in types.
- **Builders aren't tail calls, and that's accepted.** For constant space, use an accumulator: `xs [acc... x fn .] fn mapAcc`.
- **A name repeated in the patterns means the same value**, compared with `==`: `n n range => [] ;`, `x x same => true ;`. It's more specific than distinct names.
- **Type aliases are items: `point:type = (x:number y:number) ;`.** There's no keyword, aliases are structural, and their names only live where types live. Unions use `|`, which means nothing else: `number | string`. Generic aliases take a group of types in `< >`: `tree<t>:type = #leaf | (#node v:t l:tree<t> r:tree<t>) ;`. See `6-aliases-and-tags.fun`.
- **Nominal-ness lives in the values, as tags.** `#red` is a literal equal only to itself. Enums are unions of tags, and a tagged object has a tag as its first item: `(#circle r=2)`. Same fields with different tags are different types, and removing the types leaves the tags in the values, so the founding principle holds.
- **At runtime, a type matcher checks everything bounded by the type, without iterating over repetitions.** `c:circle` checks the tag and the field `r`, while `xs:[number...]` only checks that it's a list. The cost depends on the type, never on the data.
- **Exhaustiveness is checked when a function has a signature.** Before running, its clauses must cover every value the signature accepts: each alternative of a union (`#none` and `#some`), `true` and `false`, `[]` and non-empty lists, and every combination when there are several inputs. Numbers and strings need a name or `_` to complete their literals. A missing case is an error. Without a signature nothing is checked. See `6-aliases-and-tags.fun`.
- **Function literals can have several clauses, separated by `;`**, `{0 => 1 ; n => ...}`, and the most specific one runs. That replaces `if` in many places. It's the same clause list as named definitions, which end with `;`. In a literal with several clauses, every clause has `=>`; a literal without `=>` is a single block of code with no inputs.
- **`-` stuck to a digit is a negative number**: `-1`, `-0.5`. With a space, `a b -` still subtracts.
- **The grammar is LL.** Most of it is LL(1), and object builders need LL(2) to tell `key=` from a name. The exception is `{` in a body: `{x y =>` and `{x y +}` look alike until `=>` or `}`, so the parser reads the items with a cover grammar that accepts both, then reinterprets them as patterns if `=>` follows, as JavaScript does for arrow functions. **Closing `>` in types is split, as C++11 does for `>>` in templates.** The lexer stays greedy and context-free, so `>>`, `>=` and `>=>` are single tokens (a run of symbols is a name). In type position, when the parser expects `>` and the token starts with `>`, it takes only the `>` and lexes the rest again: `>=>` becomes `>` and `=>`, `>>` becomes `>` and `>`. The scanner is lazy, so rescanning is easy. Outside types nothing changes: `>=` is still the comparison, and names like `<+>` keep working. Types never contain comparisons, so nothing inside `< >` ever needs parentheses.

## Founding principle: types are optional

The core language is untyped: everything must work at runtime with all type information removed (`swap`, `map`, `fact`, literals, `rec`, builders). `:` plays two roles:

1. **Declarations and result types are promises.** This covers `'map : …`, `xs fn map:[b...] ;` and `fact:number`. Removing them never changes what a program does, only what is checked.
2. **A type in an input pattern is a matcher.** `n:number twice` and `s:string twice` choose the clause by type, just as `0 fact` chooses by value. Removing it changes the program, in the same way that removing the `0` would.

Rules that follow from this:
- **Most-specific matching uses only runtime values and their outer types**, never type variables or declarations.
- **The checker only rejects programs.** It never makes one run, and an untyped program is never rejected for lacking types.
- **Type variables (`a`, `b`, `S`, `T`) exist only before running.** At runtime, `[x:a xs:a...]` behaves like `[x xs...]`. "All items have the same type" is checked only before running.

## Two notations for types, and both are needed

| | Value (the code) | Type |
|---|---|---|
| **Named, in clauses** | `xs fn map => body ;` | `xs:[a...] fn:{a => b} map:[b...] ;` (a head without a body) |
| **As a literal** | `'map = {xs fn => body} ;` | `'map : {[a...] {a => b} => [b...]} ;` |

One converts mechanically into the other: drop the value names, and move the result after `=>`. Literals need the second notation: a parameter that holds a function (`fn:{a => b}`) has no head, and an anonymous literal is typed with the item form without a name: `:{number => number}={x => x 1 +}`.

## Open discussions

Whole topics with a proposal on the table, but nothing agreed yet.

- **Layers.** A small untyped Core (Forth with quotations as lists, immutable values and local slots), with Fun, types and notations as layers defined by translation into it. See `layers.md`.
- **Homoiconicity.** Separating `[ ]` (data) and `{ }` (code) loses Joy's "a quotation is a list". The proposal is to get it back explicitly, with lossless conversions in the same mirrored syntax:
  - quasiquotation already exists: `n adder => {x => x n +}`
  - `ops compile => {ops...}` turns a list into code, where a function in code position is called
  - the pattern `{items...} decompile => items` turns code into a list

  There are two levels. The first is code with no inputs, where the data form is a list, which is cheap. The second is code with clauses, which needs a data form with tags for names, as macros would. Open edges: typing `compile`, closures losing their names, whether named functions can be decompiled, and `eval` of strings. See `7-homoiconicity.fun`.

  **The tension with closures.** In `{f}`, a variable holding a function pushes it, but a function spliced into code would be called, so `{f}` and `{[f]...}` would differ. The root cause: code has two items for a function (`sq` calls, `'sq` pushes) and data only one value. The options:
  - **A. Nouns and verbs.** Operators act, every other value pushes, and `sq` is shorthand for `'sq .`. It's uniform, but a call takes two items in data: `[2 'sq '.]`. Since operators became ordinary words, A gets simpler: `.` is the only verb, and `+` is shorthand for `'+ .` too. With verbs in patterns, A covers local functions too: every verb, global or local, is shorthand for its `'` form followed by `.`.
  - **B. Functions in code position are called.** It's simple, but it breaks "variables push".
  - **C. A separate "call" literal, like Factor's words** (`` `sq ``). Code stays readable as data, but it adds a literal that only exists for metaprogramming.
  - **D. No raw splicing, only composing functions.** It avoids the question, but there's no decompiling.

  Underneath it is the question of how much homoiconicity we need: for rare macros and code generation, C or D may be enough; as the language's identity, A is the honest model.

## Threads to keep thinking about

- **Clauses that differ only in type, and specificity.** Is `n:number` more specific than `x`? Yes. Is `[x:number...]` more specific than `[x xs...]`? They aren't comparable: one requires numbers, the other at least one item. Both match `[1 2]`, so they're ambiguous. Closed patterns settle part of it: `(x)` and `(x y)` don't overlap, and `(x y r...)` is more specific than `(x r...)` as `[x y xs...]` is than `[x xs...]`. Types inside structures still need rules.
- **Closures.** `n adder => {x => x n +}` puts `n` in when `adder` runs, as quotations do today. A variable holding a function, inside a literal, pushes it (`{f .}` calls it); how that fits with splicing is part of the homoiconicity discussion.
- **Types worked out for untyped code.** Inputs come from the patterns, and results from simulating the body. Recursion needs a starting guess, or a declared type to stop it.
- **Equality of functions.** Is `{x => x} {x => x} ==` true? Comparing code is fragile. Probably only the same named function, or never.
- **The `:` operator** (set a field) is no longer needed once objects are builders. `::` is gone: `:` starts a type in the new grammar, and `[x xs...]` builds the list.
- **Tags across modules.** Two modules that both use `#circle` share the tag. If modules come, tags could be qualified by module.
- **Is `void` still needed?** `<>` says the same thing. Keep `void` as a readable name for `<>`, or have only one?
- **Symbolic names.** Operators are words, so can programs define new ones, such as `<+>`? The scanner already reads operator-like names of two or more characters as names.
- **Callbacks.** Fun functions passed to native code.
- **Loading native code.** Where do `lib` and `name` resolve: a C library, a WebAssembly module, the interpreter itself?
- **Errors inside builders.** A position plus the stack works today. Inside a builder, the error should also say which builder is open.

## A type per definition, before running

With a type per definition (option B), the definition that runs brings its own type, so `map` can work over lists, objects and functions, each with its own type. Static analysis can follow the same idea:

- **Checking a definition** is local: its body against its own type, as `->` does now.
- **At a call**, the checker picks the definitions that could run, using the same "most specific" rule as at runtime, applied to the known types instead of values:
  - **One candidate:** its result type, exactly.
  - **Several:** for example, if `xs` is only known to be a list, both `[] _ map` and `[x xs...] fn map` could run. The result is the union of their results: `[]` or `[b...]`, which is just `[b...]`, because `[]` is a `[b...]`.
  - **None:** an error before running, for example "no definition of map takes a number".
  - **Inputs not known:** the union of every result, or simply not known.
- **Results that really differ**, such as a number from one definition and a string from another, give a union, "number or string". Following today's rule, only errors that would happen with every possibility are reported.

This needs:
- subtyping between literal and structural types: `0` is a `number`, `[]` is a `[a...]`
- unions
- type variables resolved per candidate
- rows

It's overload resolution, as in Julia, done on the simulated stack. That's real work, but it's the same algorithm that runs at runtime, which keeps the two consistent.

When a definition has no type, its inputs come from its patterns and its result is worked out from its body. Types stay optional.

## Implementations

- `c/` and `cpp/`: the lexer and LL parser in C and in C++23. They print the same syntax tree and share the tests in `c/tests/`.
- `cpp/` and `c/` also have ports of the VM: `cpp/fun file.fun` and `c/fun file.fun`. They must print exactly what the JavaScript VM prints, numbers and error messages included, and `cpp/test.sh` and `c/test.sh` check that on every program in `js/tests/`. Both build the prelude in from `js/prelude.fun`. Their memory is a mark-and-sweep collector that runs between instructions; a call's environment that no closure captured is freed when its frame ends, and clauses are indexed by their literals.
- `js/`: the same parser in JavaScript, and a VM that runs programs: `node js/fun.js file.fun` runs `main`. Bodies compile to flat instructions, and frames give real tail calls. Patterns, repeated names, input types, specificity (with ambiguity errors), builders and their marks, spreads, accessors, verbs in patterns, closures and `rec` all run. Signatures and result types are promises, which the VM skips until a checker exists. The built-in verbs are declared in `js/prelude.fun`, natives included. Tests: `node js/test.js`, which also plays `10-tictactoe.fun` against the computer.
