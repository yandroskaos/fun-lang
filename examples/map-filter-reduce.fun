true  then else branch = then . ;
false then else branch = else . ;

[]      _  map = [] ;
[x xs...] fn map = x fn . xs fn map :: ;

[]      _  filter = [] ;
[x xs...] fn filter = x fn . [x xs fn filter ::] [xs fn filter] branch ;

[]      v _  reduce = v ;
[x xs...] v fn reduce = xs v x fn . fn reduce ;

makeBigger  = 10 * ;
bigEnough   = 50 > ;
smallEnough = 100 <= ;

numbers = [ 3 4 6 10 4 11 ] ;

main = numbers [makeBigger] map [bigEnough] filter [smallEnough] filter 0 [+] reduce show ;
