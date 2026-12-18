// Each type has one false value: false, 0, "", [] and {}. Everything else is true.
x sq = x x * ;
main = 5 ! show true 7 && show 1 0 && show "a" [2] || show
       false ! show 0 ! show "" ! show [] ! show {} ! show
       true ! show 3 ! show " " ! show [0] ! show [[]] ! show {a:0} ! show 'sq ! show
       5 ! ! show [] ! ! show 0 "" || show ;
