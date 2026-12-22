# Layers: a small core, and languages defined by translation

An idea to explore, probably on its own branch. Nothing here is implemented.

## Why

Adding features to one language makes them pull against each other: infix arithmetic against point-free
composition, types against code as data, convenience against a small core. Most of those tensions come from one
syntax and one semantics having to serve every use.

The alternative is a stack of languages. Each layer is small and opinionated, and is defined by translation into
the one below it. A feature doesn't need to fit into the core, only to translate into it. Arguments about a
feature become arguments about one layer, not about the whole language.

There's precedent: Scheme's derived forms, Haskell's Core, Racket's `#lang`, MLIR's dialects, nanopass compilers,
and the STEPS project at VPRI. Fun is already partly built this way: `->` means `{p => rest} .`, `.x` is the
getter `{(x:a _...) => a}`, and the operators are verbs declared in a prelude written in Fun.

## The rules every layer follows

- **One meaning underneath.** Every layer is defined by translation into the one below, down to Core. There is one
  semantics, one set of values and one runtime, so code in any layer calls code in any other and values cross
  freely. A layer with its own runtime would be a separate language again.
- **Errors in the layer's own terms.** An error found below must be reported in the words of the layer that was
  written: its names, its positions, its constructs. Each translation keeps where everything came from.
- **The level is always marked**, per file or per delimited region (`$( … )`), never guessed.
- **A layer only adds.** It never changes what the layer below means: lowering is a translation, not a
  reinterpretation.

## The layers

| Layer | What it adds | What it becomes |
|---|---|---|
| **Core** | Untyped postfix. Numbers, strings, booleans, tags, lists and objects; quotations are lists, so code is data. Words, local slots, call, tag tests. | Runs on the VM |
| **Fun** | Clauses, patterns, most-specific dispatch, builders, `->`, `.x`, `'name`, `rec`, `[ ]` (data) versus `{ }` (code) | Core: dispatch becomes decision trees |
| **Types** | Signatures, type variables, generics, aliases, exhaustiveness | Erased once checked, or specialized Core instructions |
| **Notations** | `$( a * a + b * b )` arithmetic, and whatever else earns a place | Fun |

## Core

Core is Forth plus three things: **quotations that are lists** (as in Joy), **immutable values with tags**, and
**local slots**. It has no patterns, no clauses, no dispatch rules and no types.

### Values

The values are Fun's, unchanged: numbers, strings, booleans, tags, lists, objects (sets of keys with values, shown
in written order), and native functions. A quotation is a list whose items are words and values: `[x 1 +]`.

**Value semantics lives here.** Values never change, and an update is in place only when nothing else can see the
value: the shared bit, the last read of a slot moving its value, and the rest of the update model in the README.
No upper layer could guarantee value semantics if Core had mutable memory, so Core can't have it.

### Instructions

A first sketch, to be refined:

- **Literals and words:** push a value, call a word (a global definition), call a native.
- **Quotations:** `call` runs the list on top as code. Making a quotation is building a list, and taking one apart
  is list access, which is why code is data.
- **Locals:** `local k` pushes slot `k` of the current frame; `bind k` pops into it. A frame has a fixed number of
  slots, known when the code is lowered. The last read of a slot is marked, so it moves the value.
- **Tests:** `tag?` (is the top a number, a list, the tag `#red`…), `len?` (a list's length), `has?` (an object's
  key), `==`. Each leaves a boolean.
- **Branching:** `choose`: `c [then] [else] choose` runs one of two quotations. Decision trees are built from it.
- **Lists and objects:** make a list from n values, take an item, take a view (the rest from i), spread a list onto
  the stack, make an object, read a field, set, remove, keys.
- **Failure:** `fail` stops with an error that names where it came from in the layer above.
- **Specialized instructions** that skip checks, for the type layer to emit where it has proved the types: add two
  numbers, read a field from an object known to have it, take an item known to be in range. Speed comes from
  knowing how values are represented, not from having no types, so an untyped Core alone isn't fast; erasing the
  types must mean "no checks left", not "information lost".

### Closures

Core has no environments to capture. A literal that uses names bound around it lowers the way Joy builds
quotations: it splices the values into the quotation. `n adder => {x => x n +}` makes, for `n` = 5, the quotation
`[x-slot-bind 5 +]` in effect. This is only correct because values are immutable: copying a value into the
quotation can't be told apart from referring to it.

Open: splicing copies the reference at every closure creation. The current VM's shared Envs may be cheaper when a
closure uses many names; Core could keep an environment primitive if measurement says so.

## Fun, lowered

### Clauses become decision trees

A function's clauses, with the most-specific rule, compile into one tree of tests: test the input with the most
literals first, then the next, as ML compilers do. The ambiguity check and exhaustiveness become properties of
building the tree, settled before running. Today's VM tries clauses at runtime and caches the comparisons between
them; the tree does that work once.

```
0 fact => 1 ;
n fact => n  n 1 - fact  * ;
```

lowers to, in effect:

```
fact:  bind 0   local 0  0 ==  [1]  [local 0  local 0 1 - fact  *]  choose
```

### Types that choose and types that check

Some types decide which clause runs: `n:number` in a pattern, tags, closed object patterns, the checks at a native
boundary. Those are part of the Fun layer and lower into Core tests (`tag?`, `len?`, `has?`).

Other types only check: signatures, type variables, exhaustiveness, aliases used as promises. Those belong to the
type layer and are erased, or turned into specialized instructions. The README already draws this line
("most-specific matching uses only runtime values and their outer types"); the layers make it structural.

### The rest

- **Builders** lower into Core's list and object instructions; a builder's mark becomes a slot holding the stack
  depth.
- **`->`** lowers into `bind` instructions, and its patterns into tests that `fail` when they don't match.
- **`.x`** is a field read; **`'name`** pushes a word as a value (a one-word quotation).
- **`[ ]` versus `{ }`** is a Fun rule for readability: both lower to lists, and only `{ }` is called.

## Code as data

In Core a quotation is a list, so a program can build, inspect and run code with list operations. The open
homoiconicity question in the README becomes: what does each upper layer's code look like as data? Fun code
as Fun values is what layers written in Fun would transform, so that representation is the interface every layer
above Fun translates into.

## Notations

A notation is a layer whose translation is written in Fun, as a program from code-as-data to code-as-data. The
first candidate is arithmetic: `$( a * a + b * b )` holds only names, numbers and a fixed set of arithmetic and
comparison operators with the usual precedence, and becomes `a a * b b * +`. It waits until a large program shows
that formulas still read badly with `->`.

## Optimizing Core

A Core program is a concatenation, so an equivalence between two sequences holds wherever they appear: if
`swap swap` is nothing, it can be deleted anywhere, with no analysis of the code around it. Optimizing becomes
rewriting with algebraic laws. Roughly from cheap to powerful:

1. **Peephole laws**, purely local: `swap swap` and `dup drop` are nothing; `x drop` is nothing when `x` is a
   literal or a local; `over over` is `2dup`; `1 +` is `inc`; `swap +` is `+` for numbers, which needs the
   types.
2. **Constant folding:** `2 3 +` is `5` and `[1 2] 0 get` is `1`, safe because values are immutable.
3. **Inlining quotations:** `[f] call` is `f`, `true [a] [b] choose` is `a`, and `map` with a known quotation
   becomes a loop with it inlined. Every Fun literal, `if` and closure is a quotation in Core, so this matters most.
4. **Superinstructions:** frequent sequences (`dup *`, `local k get`) become one VM instruction, chosen from
   profiles, to cut dispatch.
5. **Stack caching** (Ertl): the top one to three items live in registers, not memory.
6. **No stack at all:** every Core word has a known stack effect, so a straight block can become a dataflow graph
   where each value is a node. The stack disappears and ordinary optimizations apply: common subexpressions, dead
   code, register allocation. This is how Factor compiles, and it's the way to native code.
7. **Fusion**, valid because values are immutable: `'f map 'g map` is `{f g} map`, with no list in between.

**Effects limit reordering.** `show` and `read` can't be moved, duplicated or dropped, so Core marks which words
are pure. **Laws that need types**, such as commutativity or skipping checks, run after the type layer, which is
where the specialized instructions come from.

**The optimizer is a layer too:** a translation from Core to Core, written in Fun as rewrite clauses over code as
data, one law per clause, with the most-specific rule choosing which applies:

```
[swap swap rest...] opt => rest opt ;
[dup drop rest...]  opt => rest opt ;
```

## Open questions

- **How small can Core be** and still run Fun fast? Which tests and list operations are primitive, and which are
  words in a Core prelude?
- **Environments or splicing** for closures (see Closures).
- **Source positions through every translation**, so errors and debugging speak the layer that was written.
- **Where the update model's analysis runs:** on Core (slots and last reads are Core notions), so every layer
  above gets it for free.
- **Marking levels:** a file header, a region syntax, or both.
- **Natives:** declared in Fun with a signature today; in Core, a native is a word whose boundary checks come from
  the layer that declared it.

## A possible order

1. Define Core precisely: values, instructions, and their textual form.
2. Make the VM run Core, and move the update model's analysis onto Core code.
3. Write the Fun-to-Core translation in C: decision trees, builders, `->`, closures.
4. Check that every program under `c/tests/vm` prints the same through Core.
5. Write the translation again in Fun, once Fun can read and write files and strings. That is the bootstrap.
