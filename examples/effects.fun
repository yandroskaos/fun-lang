// Effects on definitions, and declarations for all the definitions of a function
x drop -> void = ;
x dup -> x x = x x ;
a b swap -> b a = b a ;
x print -> void = x show ;

[a...] fn@[a -> b] map -> [b...] ;
[]        _  map = [] ;
[x xs...] fn map = x fn . xs fn map :: ;

// The type of the input comes from the declaration: n is a number in both definitions
n@number fact -> number ;
0 fact = 1 ;
n fact = n 1 - fact n * ;

// A quotation can be checked against [a -> b] only before running; when running, it must be callable
x fn@[number -> void] each -> void = x fn . ;

// An empty body does nothing
noop = ;

main = noop 1 2 drop print 3 dup + print 1 2 swap print print
       [1 2 3] [fact] map print
       5 [print] each ;
