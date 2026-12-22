#!/bin/sh
# Prints a file as a C string literal, one quoted line per line, without carriage returns
sed -e 's/\r$//' -e 's/\\/\\\\/g' -e 's/"/\\"/g' -e 's/^/"/' -e 's/$/\\n"/' "$1"
