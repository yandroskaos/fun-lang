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

// Written in Fun
true  then _    if => then . ;
false _    else if => else . ;

true  not => false ;
false not => true ;

x drop:<> => ;
x dup:<x x> => x x ;
a b swap:<b a> => b a ;
