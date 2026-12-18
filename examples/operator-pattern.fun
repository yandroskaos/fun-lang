[+]  isPlus = "plus" show ;
_    isPlus = "not plus" show ;

[::] isCons = "cons" show ;
_    isCons = "not cons" show ;

main = [+] isPlus [-] isPlus [::] isCons [+] isCons ;
