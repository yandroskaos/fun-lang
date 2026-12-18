// p... matches the remaining items of a list (or fields of an object), each one matching p
[x rest...] head = x ;
[x rest...] tail = rest ;
[items...]  all  = items ;

[number...] allNumbers = true ;
_           allNumbers = false ;

[x ns@number...] afterFirst = ns ;
[x _...]         first      = x ;

{a rest...} split = a rest ;
{name:string scores@number...} scores = name scores ;
{_:_ _:_ rest...} atLeastTwo = "two or more keys" ;
_                 atLeastTwo = "fewer than two keys" ;

main = [1 2 3] head show [1 2 3] tail show [1] tail show [] all show
       [1 2 3] allNumbers show [1 "a"] allNumbers show [] allNumbers show
       ["a" 1 2] afterFirst show [4 5] first show
       {a:1 b:2 c:3} split show show
       {name:"Ann" maths:9 art:7} scores show show
       {a:1 b:2} atLeastTwo show {a:1} atLeastTwo show ;
