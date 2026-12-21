// The redesigned fun, in JavaScript.
//   node js/fun.js file.fun            runs main
//   node js/fun.js --parse file.fun    prints the syntax tree, as c/fun-parse does

const fs = require("fs")
const { parse, print, SyntaxError } = require("./parser")
const { runProgram, FunError } = require("./vm")

const args = process.argv.slice(2)
const parseOnly = args[0] === "--parse"
const path = parseOnly ? args[1] : args[0]
if (!path) {
    console.error("usage: node js/fun.js [--parse] file.fun")
    process.exit(2)
}

let src
try {
    src = fs.readFileSync(path, "utf8")
} catch {
    console.error(`can't read ${path}`)
    process.exit(2)
}

try {
    if (parseOnly) fs.writeSync(1, print(parse(src)))
    else runProgram(src)
} catch (e) {
    if (e.code === "EPIPE") process.exit(0)        // whoever reads the output stopped reading
    if (!(e instanceof SyntaxError || e instanceof FunError)) throw e
    fs.writeSync(1, e.message + "\n")
    process.exitCode = 1
}
