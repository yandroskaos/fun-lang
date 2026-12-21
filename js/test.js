// Tests for the JavaScript parser and VM. Run with: node js/test.js
//   - the parser prints the same tree as the C and C++ parsers for c/tests/*.fun, and every design sketch parses
//   - each program in js/tests/*.fun (and the tic-tac-toe sketch) prints NAME.out, reading NAME.in if there is one;
//     programs whose name starts with "error-" must also fail with exit code 1

const fs = require("fs")
const path = require("path")
const { execFileSync } = require("child_process")
const { parse, print } = require("./parser")

const root = path.join(__dirname, "..")
const read = f => fs.readFileSync(f, "utf8").replace(/\r\n/g, "\n")
const funFiles = dir => fs.readdirSync(dir).filter(f => f.endsWith(".fun")).sort().map(f => path.join(dir, f))
let passed = 0, failed = 0
const check = (ok, what) => {
    if (ok) passed++
    else {
        failed++
        console.log("FAIL " + path.relative(root, what))
    }
}

// The parser
for (const f of funFiles(path.join(root, "c", "tests"))) {
    let out
    try {
        out = print(parse(read(f)))
    } catch (e) {
        out = e.message + "\n"
    }
    check(out === read(f.replace(/\.fun$/, ".out")), f)
}
for (const f of funFiles(path.join(root, "design"))) {
    let ok = true
    try { parse(read(f)) } catch { ok = false }
    check(ok, f)
}

// The VM
const tests = path.join(__dirname, "tests")
const programs = [...funFiles(tests), path.join(root, "design", "10-tictactoe.fun")]
for (const f of programs) {
    const name = path.basename(f, ".fun")
    const input = path.join(tests, name + ".in")
    let out, status = 0
    try {
        out = execFileSync("node", [path.join(__dirname, "fun.js"), f], {
            input: fs.existsSync(input) ? fs.readFileSync(input) : "",
        }).toString()
    } catch (e) {
        out = e.stdout.toString()
        status = e.status
    }
    const want = name.startsWith("error-") ? 1 : 0
    check(status === want && out.replace(/\r\n/g, "\n") === read(path.join(tests, name + ".out")), f)
}

console.log(`${passed} passed, ${failed} failed`)
process.exitCode = failed ? 1 : 0
