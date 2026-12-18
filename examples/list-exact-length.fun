[x] one = "one item" show ;
_   one = "not one item" show ;

[x y rest...] two = rest show ;

main = [5] one [1 2 3] one [] one [1 2] two [1 2 3] two ;
