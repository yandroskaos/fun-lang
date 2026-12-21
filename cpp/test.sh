#!/bin/sh
# Parser tests, shared with the C port: every design sketch must parse, and ../c/tests/NAME.fun must print
# ../c/tests/NAME.out (files starting with "error-" must also fail with exit code 1).
# When the C port is built, both must print the same tree for every sketch.
cd "$(dirname "$0")"
pass=0; fail=0
for f in ../design/*.fun; do
    if ./fun-parse -q "$f" > /dev/null; then pass=$((pass+1)); else echo "FAIL $f"; fail=$((fail+1)); fi
    if [ -x ../c/fun-parse ] || [ -x ../c/fun-parse.exe ]; then
        if [ "$(./fun-parse "$f")" = "$(../c/fun-parse "$f")" ]; then pass=$((pass+1)); else echo "DIFFERS FROM C $f"; fail=$((fail+1)); fi
    fi
done
for f in ../c/tests/*.fun; do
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
echo "$pass passed, $fail failed"
[ "$fail" -eq 0 ]
