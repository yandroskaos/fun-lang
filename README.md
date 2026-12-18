# fun-lang
The fun programming language is a concatenative, functional programming language.

It is also stack-based and uses pattern matching with the top of the stack to allow to name symbols so its manipulation is made easier in code.

As an introductory example:

```
true  then else branch = then . ;
false then else branch = else . ;

[]      _  map = [] ;
[x xs...]  fn map = x fn . xs fn map :: ;

[]      _  filter = [] ;
[x xs...]  fn filter = x fn . [x xs fn filter ::] [xs fn filter] branch ;

[]      v _  reduce = v ;
[x xs...]  v fn reduce = xs v x fn . fn reduce ;

makeBigger  = 10 * ;
bigEnough   = 50 > ;
smallEnough = 100 <= ;

numbers = [ 3 4 6 10 4 11 ] ;

main = numbers [makeBigger] map [bigEnough] filter [smallEnough] filter 0 [+] reduce ;
```

This program applies `map`, `filter` and `reduce` sequentially to a list of numbers.

Also introduces `branch` which is a function that basically performs bifurcation (if-then-else way).

__Fun__ is influenced by __joy__ so the lists are also quotations and can be invoked with the apply operator (the dot `.`)

The basic types of __fun__ are numbers, strings and booleans.
The composite types are lists and objects (javascript style, but only data)

Another example:
```
[]      _  map = [] ;
[x xs...]  fn map = x fn . xs fn map :: ;

{}      _  map = {} ;
{v l r} fn map = "v" v fn . "l" l fn map "r" r fn map {} : : : ;

main = {v:1 l:{v:3 l:{} r:{}} r:{}} [1 +] map [1 2] [1 +] map ;
```

Here we have two `map` functions, one for lists and the other for objects that shape a binary tree.
Or it is a single function, as you prefer.

There you can see that `::` is the `cons` primitive for lists while `:` is the attribute-append operator.

These are all the operators. Like functions, they take their arguments from the stack, so in `a b op` the value `b` is on top:

| Operator | Usage | Result |
|---|---|---|
| `.` | `[code] .` or `'fn .` | **apply**: runs a quoted list as code, or calls a function value |
| `::` | `x list ::` | **cons**: adds `x` to the front of the list, so `1 [2 3] ::` gives `[1 2 3]` |
| `:` | `"key" value obj :` | **set field**: adds or replaces a field, so `"a" 1 {} :` gives `{a:1}` |
| `==` `!=` | `a b ==` | equal / not equal, for any values, including lists and objects |
| `>` `<` `>=` `<=` | `a b >` | compares two numbers, `a` with `b`, so `7 2 >` is `true`. Strings can't be compared this way yet |
| `&&` `\|\|` | `a b &&` | logical and / or of any two values, always giving `true` or `false`: `1 0 &&` is `false` |
| `!` | `a !` | logical not of any value, always giving `true` or `false`: `5 !` is `false` |
| `+` | `a b +` | adds two numbers, or joins two strings: `"Hello " "world" +` gives `"Hello world"` |
| `-` | `a b -` | subtraction, so `7 2 -` gives `5` |
| `*` | `a b *` | multiplication |
| `/` | `a b /` | division, with decimals: `7 2 /` gives `3.5` |
| `%` | `a b %` | remainder, so `7 2 %` gives `1` |

The logical operators accept any value. Each type has one false value, its zero or empty value: `false`, `0`, `""`, `[]` and `{}`. Every other value is true, including functions. So `xs !` tells whether a list is empty, and `x ! !` turns any value into `true` or `false`. Both values are on the stack before `&&` or `||` runs, so there is no short-circuit: to skip work, use `branch` with quotations. Patterns and `==` don't use this rule: they compare values exactly, so `5 [a] [b] branch` doesn't match `true`, but `5 ! ! [a] [b] branch` does.

Operators check their values: `+` needs two numbers or two strings, `-`, `*`, `/`, `%`, `>`, `<`, `>=` and `<=` need two numbers, `.` needs a list or a function, `::` a value and a list, and `:` a string key, a value and an object. Every operator, and `show`, also needs enough values on the stack.

Errors are found in two ways:

- **Before running**, every definition is simulated with types instead of values. The types of literals are known, and so are the types patterns give their variables: `n@number` makes `n` a number and `[x xs...]` makes `xs` a list. So `"a = " 1 +`, `[x xs...] f = xs 1 + ;`, a call such as `5 [1] [2] branch` that no definition of `branch` can match, or `main = 5 + ;` (`main` starts with an empty stack) are reported before anything runs. After a call to one of your functions, or after `.`, what is on the stack is not known, so the simulation forgets it: only errors that would certainly happen are reported. Lists are code too, so a list such as `["a" 1 +]` is checked even if it is only used as data.
- **When running**, the same rules are checked on the actual values, which catches the rest: in `x run = x . ;`, only the caller decides what `x` is. These errors also show the stack:

```
line 2, column 11: Type error: . needs a list or a function, got 5 (number)
Stack: 5
```

Besides the operators, `show` is the only internal function: it prints and removes the value on top of the stack. Values are printed as they are written in __fun__, such as `[1 "two" [true]]`, `{name:"Ann" tags:[1 2]}` or `'sq` for a function, so they can be pasted back into a program. If anything is left on the stack when the program ends, it is printed from bottom to top, as in `Stack: 1 [2] {a:1}`.

In patterns, `...` matches the rest of a list or object: `[x xs...]` matches a list with at least one element, binding the first one to `x` and the remaining ones to `xs`.

There can be a number of patterns for the stack to match previous to a function definition, or none:

```
x squareWithPattern = x x * ;

squareWithoutPattern = dup * ;
```

Interestingly enough, `dup` is not a primitive as in other concatenative languages, so you need to define yourself:
```
x   dup  = x x ;
x y swap = y x ;
x y drop = x ;
// etc...
```

The list of patterns you can use are as follows:
```
1 matchExactConstant = ... ;

// Will match anything, naming it "a"
a matchAny = ... ;

// Will match anything, without naming it
_ matchAnyUnnamed = ... ;

[] matchEmptyList = ... ;

// Will match [true 2 "hello"], [[2 3 {}] 2 "hello"], etc... but only lists of exactly 3 items
[a 2 "hello"] matchAList = ... ; 

// Will match [true 2 "hello"], [[2 3 {}] 2 "hello"], [1 2 "hello" 2 3 4] where rest = [2 3 4], etc...
[a 2 "hello" rest...] matchOtherList = ... ; 

// Will match any value of a type: number, string, boolean, list, object or function
// (function matches function values, as in 'map, and operators, as in [+] taken out of a list)
number matchAnyNumber = ... ;

// Will match [], [1], [1 2 3]... but not [1 "a"]: every item must be a number
[number...] matchListOfNumbers = ... ;

{} matchEmptyObject = ... ;

// Will match {a:2 b:3}, {a:[2 3]}, etc... Objects can have more keys than the pattern names
// The value of the key is available as "a"
{a} matchObjectsWithAKeyNamed_a = ... ;

// Will match {a:2 b:3} with x = 2 (and also a = 2)
{a:x} matchAndNameTheValue = ... ;

// Will match object with a key "a" with value 1, which has a key "b", also any key with a true value, and at least 4 members
{a:1 b:_ _:true _:_} matchObject = ... ; 

// Will match {a:1 b:2 c:3} where rest = {b:2 c:3}
{a rest...} matchObjectRest = ... ;

// Will match {name:"Ann" x:1 y:2}: every key other than name must have a number
{name:string number...} matchObjectOfNumbers = ... ;

// Will match quoted operators, as in [+] or [1 +]
[+] matchQuotedPlus = ... ;
[_ +] matchQuotedAddition = ... ;

// Will match quoted functions, as in [map], and function values, as in 'map
['map] matchQuotedMap = ... ;
'map   matchMapValue = ... ;
```

Any pattern can also be named as a whole with `@`, so it can be checked or taken apart and still used complete:
```
// With [1 2 3]: l = [1 2 3], x = 1, xs = [2 3]
l@[x xs...] matchNamedList = ... ;

// n is a number
n@number matchNamedNumber = ... ;
```

`p...` matches all the remaining items of a list, or the remaining fields of an object, each one matching `p`. It goes on the last item only, and `p` is a single item: a name, `_`, a type, a literal, or one of those named with `@`. A name inside `p` holds all the values it matched: a list for a list, an object with the same keys for an object.
```
// With [1 2 3]: x = 1, rest = [2 3]
[x rest...] withRest = ... ;

// With ["a" 1 2]: x = "a", ns = [1 2]; doesn't match ["a" 1 "b"]
[x ns@number...] withNumbers = ... ;

// At least one item, without naming the others
[x _...] atLeastOne = ... ;
```

The type names `number`, `string`, `boolean`, `list`, `object` and `function` are reserved: they can't name a function or a value. A key with a type name, as in `{number:n}`, binds only `n`.

## Names

A definition has the form `patterns name = body ;`. A function can have several definitions: when it is called, they are tried in the order they are written, and the first one whose patterns match the top of the stack runs. The last pattern is compared with the top of the stack, the one before it with the value below, and so on; the matched values are removed from the stack. A definition with no patterns, such as `numbers = [ 3 4 6 10 4 11 ] ;`, always matches.

There are two kinds of names:

- **Functions are global.** Every function can be used from anywhere in the program, whatever the order of the definitions. Functions can't be nested.
- **Variables are local** to a single definition. They are bound by its patterns (plain names, `rest...`, `name@`, and the keys named in object patterns) and exist only in that definition's body: not in the other definitions of the same function, nor in the functions it calls. A name can only be bound once in a definition's patterns.

What a name means depends on where it is written:

| | In a pattern | In a body |
|---|---|---|
| `name` | a variable: matches anything and binds it | if a pattern of the definition binds `name`, pushes its value; otherwise calls the function `name` |
| `'name` | matches the function `name`: a function value at the top of the stack, or a quoted call inside a list, as in `['map]` | pushes the function `name` as a value, without calling it |

More precisely:

- **A variable always pushes its value**, also when the value is a function: only the apply operator `.` calls it. So functions can be passed around and moved with `swap`, `dup` and the like without being called.
- **A variable hides a function with the same name** in the body of its definition. `'name` always refers to the function, so `'name .` still calls it.
- **Inside a quotation**, the code runs only when the quotation is applied with `.`. There, a bare function name is a call and `'name` pushes the function, as anywhere else in a body. A variable is replaced by its value when the definition runs, and the value is used as code: `[x] .` calls `x` if it holds a function, and pushes it otherwise. Because the value is put in when the definition runs, a quotation keeps it even when passed to other functions, as `[x xs fn filter ::]` does in `filter`.
- **Operators are not names.** `+`, `.`, `::` and the rest always run when they appear in a body, and can't be quoted with `'`. In a pattern an operator matches that same operator, usually inside a list, as in `[+]`.
- **Errors are reported before running.** A name in a body that is neither a variable of its definition nor a function, also inside a quotation, or a `'name` that is not a function, stops the program with an error.

For example:
```
x sq   = x x * ;
x y swap = y x ;
x call = x . ;
x runQuoted = [x] . ;

// "sq" is a variable here: it hides the function sq, but 'sq is still the function
sq shadow = sq 'sq . ;

main = 3 sq show             // 9: a bare function name calls it
       3 'sq . show          // 9: 'sq pushes the function, and . calls it
       3 'sq call show       // 9: x pushes the function, and . calls it
       'sq 4 swap show show  // 'sq then 4: swap moved sq without calling it
       5 shadow show         // 25: the variable sq is 5, and 'sq . squares it
       3 [sq] . show         // 9: in a quotation, a bare function name is a call
       3 ['sq] . show show   // 'sq then 3: in a quotation, 'sq pushes the function
       3 'sq runQuoted show ; // 9: in a quotation, a variable's value is used as code
```

## Effects

__fun__ is dynamic, but a function can say what it does to the stack: its **effect**, written with `->` after its name. What comes before the name are its inputs, as usual, and what comes after `->` are its results, from bottom to top. An effect is optional, and it can be written in two places:

| Form | Meaning |
|---|---|
| `patterns name = body ;` | a definition, without effect |
| `patterns name -> results = body ;` | a definition with an effect, checked for that definition |
| `patterns name -> results ;` | a **declaration**: an effect for all the definitions of the function |

Results are types: a type name (`number`, `string`, `boolean`, `list`, `object`, `function`), `[t...]` for a list of `t`, `[a -> b]` for something callable, or a name used in the inputs, meaning "the same type as that input". `void` means no values: it is the only way to say that a function leaves nothing. A body can be empty, so a function that does nothing at all is written `= ;`.

```
a@number b@number add -> number = a b + ;
a b swap -> b a = b a ;                   // the same types as b and a
[x rest...] head -> x = x ;               // the type of the first item
x drop -> void = ;                        // leaves nothing, and the body is empty
x print -> void = x show ;

// A declaration covers all the definitions; in it, names are types ("a list of a")
[a...] fn@[a -> b] map -> [b...] ;
[]        _  map = [] ;
[x xs...] fn map = x fn . xs fn map :: ;

n@number fact -> number ;
0 fact = 1 ;
n fact = n 1 - fact n * ;

main = 1 2 add print 1 2 swap drop print [7 8] head print
       [1 2 3] [10 *] map print 5 fact print ;
```

What is checked:

- **Before running**, a definition with an effect can only use its inputs, and what it leaves must be its results: `a@number b@number add -> number = a b ;` is an error, as it leaves two numbers. A call to a declared function takes the inputs its declaration says, with their types, and leaves its results, so the code after it is checked too: `5 fact "a" +` is an error. In a declaration, a name used twice must have the same type both times: with `a a same -> boolean ;`, `1 "a" same` is an error.
- **When running**, a call to a declared function checks how many values it takes and their types: the outer type only, so `[number...]` checks that it is a list, and `[a -> b]` that it is something callable. What a function leaves, and what a quotation does, are checked only before running.
- A function has one declaration at most, the declaration needs at least one definition, and every definition must take as many values as the declaration.

## More examples
```
// Bifurcations aka if-then-else
true then else branch = then . ;
false then else branch = else . ;
cond then else ifte = cond . then else branch;

// Check if a list is empty or not
[]      isEmpty = true ;
[x xs...]  isEmpty = false ;

// Typical head + tail functional functions for lists
[x xs...] head = x ;
[x xs...] tail = xs ;

// Map defined in one line
l f map = [l isEmpty] [[]] [l head f . l tail f map ::] ifte ;

```

Also, there is no need to name the functions with letters, you can use symbols that have no previous meaning:
```
//Recursive factorial
0 fact1 = 1 ;
n fact1 = n n 1 - fact1 * ;

//Tail optimized recursive factorial
0 v fact2 = v ;
n v fact2 = n 1 - n v * fact2 ;

//Tail optimized wrapper
n !! = n 1 fact2 ;

main = 5 fact1 5 1 fact2 5 !! ;
```

You can name composite patterns to reference the full object when dissection is also needed to access a field:
```
// Bifurcations aka if-then-else
true  then else branch = then . ;
false then else branch = else . ;
cond  then else ifte   = cond . then else branch;

today = ... ;
performOtherDuties = ... ;

person@{name email birth rest...} sendEmailOnBirthday = 
        [today birth ==] 
            [ "Congrats on your bithday " name "!" + + "Congrats!" email send ] 
            [ person performOtherDuties ] 
        ifte ;

main = {name:"John" surname:"Doe" email:"john@doe.com" birth:{day:16 month:5 year:1978} address:... }  sendEmailOnBirthday;
```

If you need to show something, there is an (possibly temporary) internal function to do so:
```
0 fact = 1 ;
n fact = n n 1 - fact * ;

main = 5 fact show;
```

Also, `apply`, `quote` and `compose` can be defined in __fun__ itself, as `dup` and the rest, on top of the apply operator `.`:
```
a empty = a ;

a   dup  = a a ;
a b swap = b a ;
a b drop = a   ; // alternatively "a drop = empty"

[]      apply = empty ; // Given we can't write '[] apply = ;' to mean the function does nothing, check 'empty' function
[x xs...]  apply = [x] . xs apply ;

  xs 0 quoteImpl = xs ;
x xs n quoteImpl = x xs :: n 1 - quoteImpl ;
     n quote     = [] n quoteImpl ;

[]      ys compose = ys ;
[x xs...]  ys compose = x xs ys compose :: ;

/*
//Single element implementations could be:
[a]     apply   = [a] . ;
a       quote   = [a] ;
[a] [b] compose = [a b]
*/


main = [1 2 3 4] apply 4 quote [5 6 7 8] compose;
```

## TODO
A lot of things, this is a minimal proof of concept.
The next iteration will allow to:
 - Explore function literals, something like `(a b => b a)` (this would be  `swap`). Thinking about when more than one pattern is needed... something like: `(0 => 1 | n => n n 1 - rec)` where `rec` means self-reference... not sure, have to think about it.
 - Explore ADTs... something like `type Maybe = Nothing | Just(x)` or `type BinTree = Empty | Node(info BinTree BinTree)` and then use in patterns as:
 ```
type BinTree = Empty | x BinTree BinTree Node ; //Node(x BinTree BinTree) ?

Empty            element insert = element Empty Empty Node ;
n@Node(info l r) element insert = 
        [element info <] 
            [info l element insert r Node]
            [
                [element info >]
                    [info l r element insert Node]
                    [n]
                ifte
            ] 
        ifte ;

type List = Empty | x List Cons ; // Or Cons(x List) ?

//Integrated Lists...
// []      isEmpty = true ;
// [x xs...]  isEmpty = false ;
//
// [x xs...]  head = x ;
// [x xs...]  tail = xs ;
//
// []      _  map = [] ;
// [x xs...]  fn map = x fn . xs fn map :: ;
//
//versus ADT lists:

Empty        isEmpty = true ;
Cons(x List) isEmpty = false ;

Cons(x List)    head = x ;
Cons(x xs@List) tail = xs ;

Empty           _  map = Empty ;
Cons(x xs@List) fn map = x fn . xs fn map Cons ;


main = 2 1 Empty Empty Node Empty Node 3 insert;
```
but note the two-folded role for the ADTs tags, as constructor functions and as tag matcher...
On the other hand maybe ADTs are all is needed and dont need special syntax for lists and objects.
Also, they introduce the notion of type as and structural thing... But in order to be minimalistic, maybe is good there are only basic types and every composite type is an ADT...

 - Move from JS to C and explore ref-counted memory management (if something is not referenced from the stack, goodbye)
 - Explore the possibility to generate native binaries
 - Add I/O, FFI....
 - Explicit types? ... types can only be checked at runtime though...
 
