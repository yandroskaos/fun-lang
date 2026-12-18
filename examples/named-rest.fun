l@[x xs...] whole = l show x show xs show ;

o@{a rest...} obj = o show a show rest show ;

{_:_ _:_ rest...} atLeastTwo = "two or more keys" show ;
_              atLeastTwo = "fewer than two keys" show ;

main = [1 2 3] whole {a:1 b:2} obj {a:1} atLeastTwo {a:1 b:2} atLeastTwo ;
