x id   = x ;
x sq   = x x * ;
x y swap = y x ;
x dup  = x x ;
x call = x . ;
a empty = a ;

[]     apply = empty ;
[x xs...] apply = [x] . xs apply ;

[x] first = x ;

// A bare name in a pattern is a variable, even if a function "id" exists
id foo = id show ;

// 'name in a pattern matches the function
['sq] isSq = "quoted sq" show ;
_     isSq = "not sq" show ;

'sq isSqValue = "sq value" show ;
_   isSqValue = "not sq value" show ;

main = 5 foo
       [sq] isSq [id] isSq
       'sq isSqValue 'id isSqValue
       3 'sq . show
       3 'sq call show
       'sq 4 swap show show
       'sq dup == show
       'sq 'id == show
       'sq [] :: [sq] == show
       [2 sq [1 2] 3 4 +] apply show show show
       [sq] first show
       2 [+] first 3 swap . show
       {a:1} {a:1} == show
       {a:1} {a:2} == show
       [+] [+] == show ;
