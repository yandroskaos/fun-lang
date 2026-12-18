const fs = require('fs');

const {scan } = require("./scanner");
const {parse} = require("./parser");
const {check} = require("./semantic");
const {evaluate} = require("./vm");
const {position} = require("./ast");

const args = process.argv.slice(2);

// How tokens are described in syntax error messages
const describeExpected = id => ({
    "ID": "a name", "NUMBER": "a number", "STRING": "a string", "BOOL": "a boolean", "END": "the end of the file"
})[id] || `'${id}'`

const describeFound = token =>
    token.id == "END"   ? "unexpected end of file" :
    token.id == "ERROR" ? (token.lexeme == '"' ? "unterminated string" : `unknown character '${token.lexeme}'`) :
                          `unexpected '${token.lexeme}'`

// Tokens that can start an expression or a pattern: almost always possible, so not worth listing
const starters = new Set(["ID", "NUMBER", "STRING", "BOOL", "'", "[", "{", "_",
    ".", ":", "::", "==", "!=", ">=", "<=", ">", "<", "&&", "||", "!", "+", "-", "*", "/", "%"])

// The syntax error is where the parser got furthest before failing
function syntaxError(tokens) {
    const {token, expected} = tokens.furthest
    // Prefer what closes or separates (';', ']', ...); if that's nothing, list everything when it's short
    const closing = [...expected].filter(id => !starters.has(id))
    const list = (closing.length > 0 ? closing : [...expected]).map(describeExpected)
    // An unreadable token (unknown character, unterminated string) is the error itself: no hint
    const hint = token.id != "ERROR" && list.length > 0 && list.length <= 3 ? `, expected ${list.join(" or ")}` : ""
    return `${position(token)}Syntax error: ${describeFound(token)}${hint}`
}

const debug = args[1] == "debug"
fs.readFile(
    args[0],
    function(err, data) {
        if (err) throw err;
        const input = data.toString('utf8')
        const tokens = scan(input)
        const result = parse(tokens)
        if (!result.match) {
            console.log(syntaxError(tokens))
            process.exitCode = 1
        } else if (!check(result.ast)) {
            // check() has already printed the errors
            process.exitCode = 1
        } else {
            evaluate(result.ast, debug)
        }
});
