#!/bin/sh
# Parser and VM tests. Parser: every design sketch must parse; tests/NAME.fun must print tests/NAME.out
# (files starting with "error-" must also fail with exit code 1).
# VM: the programs in ../js/tests (and the tic-tac-toe sketch) must print what the JavaScript VM prints.
cd "$(dirname "$0")"
pass=0; fail=0
for f in ../design/*.fun; do
    if ./fun-parse -q "$f" > /dev/null; then pass=$((pass+1)); else echo "FAIL $f"; fail=$((fail+1)); fi
done
for f in tests/*.fun; do
    out=$(./fun-parse "$f"); status=$?
    case "$(basename "$f")" in
        error-*) want=1 ;;
        *) want=0 ;;
    esac
    if [ "$status" -eq "$want" ] && [ "$out" = "$(cat "${f%.fun}.out")" ]; then
        pass=$((pass+1))
    else
        echo "FAIL $f"; fail=$((fail+1))
    fi
done
out_file=$(mktemp)
for f in ../js/tests/*.fun ../design/10-tictactoe.fun; do
    name=$(basename "$f" .fun)
    input=../js/tests/$name.in
    [ -f "$input" ] || input=/dev/null
    ./fun "$f" < "$input" > "$out_file"; status=$?
    case "$name" in
        error-*) want=1 ;;
        *) want=0 ;;
    esac
    if [ "$status" -eq "$want" ] && [ "$(tr -d "\r" < "$out_file")" = "$(tr -d "\r" < ../js/tests/$name.out)" ]; then
        pass=$((pass+1))
    else
        echo "FAIL vm $f"; fail=$((fail+1))
    fi
done
rm -f "$out_file"
echo "$pass passed, $fail failed"
[ "$fail" -eq 0 ]
