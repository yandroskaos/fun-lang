// The prelude: the built-in verbs, declared in Fun.
// Native clauses point at JavaScript functions in vm.js; their signatures say how many inputs they take.

'+  : {_ _ => _}             = (#native lib="core" name="add") ;
'-  : {number number => number} = (#native lib="core" name="sub") ;
'*  : {number number => number} = (#native lib="core" name="mul") ;
'/  : {number number => number} = (#native lib="core" name="div") ;
'%  : {number number => number} = (#native lib="core" name="mod") ;
'<  : {_ _ => boolean}       = (#native lib="core" name="lt") ;
'>  : {_ _ => boolean}       = (#native lib="core" name="gt") ;
'<= : {_ _ => boolean}       = (#native lib="core" name="le") ;
'>= : {_ _ => boolean}       = (#native lib="core" name="ge") ;
'== : {_ _ => boolean}       = (#native lib="core" name="eq") ;
'!= : {_ _ => boolean}       = (#native lib="core" name="ne") ;

'show     : {_ => <>}                  = (#native lib="io" name="show") ;
'read     : {=> string | #eof}         = (#native lib="io" name="readLine") ;
'toNumber : {string => number | #none} = (#native lib="core" name="toNumber") ;
'toString : {_ => string}              = (#native lib="core" name="toString") ;

// The i-th item of a list, from 0; #outside past either end. In Fun it would be:
//   []        _ nth => #outside ;
//   [x _...]  0 nth => x ;
//   [_ xs...] i nth => xs i 1 - nth ;
// but lists are arrays at runtime, so the native clause takes one step instead of i.
'nth : {[a...] number => a | #outside} = (#native lib="core" name="nth") ;

// A copy of the list with its i-th item replaced; an index outside the list matches no clause. In Fun:
//   [_ xs...] 0 v setAt => [v xs...] ;
//   [x xs...] i v setAt => [x  xs i 1 - v setAt...] ;
'setAt : {[a...] number a => [a...]} = (#native lib="core" name="setAt") ;

// Written in Fun
true  then _    if => then . ;
false _    else if => else . ;

true  not => false ;
false not => true ;

x drop:<> => ;
x dup:<x x> => x x ;
a b swap:<b a> => b a ;
