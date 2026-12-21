#!/bin/sh
# Parser tests: every design sketch must parse; tests/NAME.fun must print tests/NAME.out
# (files starting with "error-" must also fail with exit code 1).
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
echo "$pass passed, $fail failed"
[ "$fail" -eq 0 ]
