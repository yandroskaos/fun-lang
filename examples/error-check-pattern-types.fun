// Types known from patterns, also inside quotations
[x xs...] f = xs 1 + ;
[x xs...] g = [xs 1 +] ;
{a:1}  h = a "s" + ;

main = [1] f [1] g {a:1} h ;
