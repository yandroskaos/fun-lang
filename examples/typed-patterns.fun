// Type names match any value of that type; name@ binds the value matched
n@number twice = n n + ;
s@string twice = s s + ;
_        twice = "neither a number nor a string" ;

// function matches function values and operators
f@function callable = 2 f . ;
[op] unwrap = op ;

// name@ works on any pattern
o@{a:x@5} named = o x a ;

// A key with a type name binds only the value's own name
{number:n} key = n ;

main = 3 twice show "ab" twice show [1] twice show
       'twice callable show 5 [*] unwrap callable show
       {a:5} named show show show
       {number:7} key show ;
