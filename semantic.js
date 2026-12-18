const {astFunctionExists, isTypeName, position} = require('./ast');
const {checkTypes} = require('./typecheck');

// The names a pattern binds, with the node that binds each one:
//   - plain names ("symbol" before names are processed, "variable" after), except type names
//   - name@ before any pattern
//   - object keys, which also name their value ({a} and {a:x} both bind a), except "_" and type names
const patternGetSymbols = pattern => {
    let symbols = []

    if ("name" in pattern && pattern.name != "_" && !isTypeName(pattern.name))
        symbols.push({name: pattern.name, node: pattern})

    if (pattern.bind)
        symbols.push({name: pattern.bind, node: pattern})

    if ((pattern.type == "symbol" || pattern.type == "variable") && !isTypeName(pattern.data))
        symbols.push({name: pattern.data, node: pattern})

    if (pattern.type == "repeat")
        symbols = symbols.concat(patternGetSymbols(pattern.data))

    if (pattern.type == "list" || pattern.type == "object")
        symbols = symbols.concat(patternsWalkSymbols(pattern.data))

    return symbols;
}

const patternsWalkSymbols = patterns => patterns.flatMap(patternGetSymbols)

const patternsContainSymbol = (patterns, symbol) => patternsWalkSymbols(patterns).some(s => s.name == symbol)

const functionProcessBodySymbols = (patterns, expr) => {
    if (expr.type == "symbol") {

        expr.type = patternsContainSymbol(patterns, expr.data) ? "variable" : "function" ;

    } else if (expr.type == "list" || expr.type == "object") {

        for(const item of expr.data)
            functionProcessBodySymbols(patterns, item)
    }
}

// In patterns, a bare name is always a variable, even if a function has the same name,
// a type name matches any value of that type ("number", "n@number", "[number...]"),
// and 'name matches the function "name"
const functionProcessPatternsSymbols = (ast, expr) => {
    if (expr.type == "symbol") {

        expr.type = isTypeName(expr.data) ? "typed" : "variable";

    } else if (expr.type == "funcref") {

        expr.type = "function";

    } else if (expr.type == "repeat") {

        functionProcessPatternsSymbols(ast, expr.data)

    } else if (expr.type == "list" || expr.type == "object") {

        for(const item of expr.data)
            functionProcessPatternsSymbols(ast, item)
    }
}

// Every 'name, in patterns or bodies, must refer to a function that exists
const exprsCollectFuncrefs = exprs => exprs.flatMap(expr =>
    expr.type == "funcref" ? [expr] :
    expr.type == "repeat" ? exprsCollectFuncrefs([expr.data]) :
    (expr.type == "list" || expr.type == "object") ? exprsCollectFuncrefs(expr.data) : [])

const astVerifyFuncrefs = ast => {
    let failure = false
    for (const fn of ast.fns) {
        for (const expr of exprsCollectFuncrefs(fn.patterns.concat(fn.body))) {
            const name = expr.data
            if (!ast.internals.includes(name) && !astFunctionExists(ast, name)) {
                console.log(`${position(expr)}Function "${fn.name}" refers to '${name}, but there is no function "${name}"`)
                failure = true;
            }
        }
    }

    return !failure;
}

const astProcessSymbols = ast => {
    for (const fn of ast.fns) {
        for (const expr of fn.body) {
            functionProcessBodySymbols(fn.patterns, expr)
        }
        for (const expr of fn.patterns) {
            functionProcessPatternsSymbols(ast, expr)
        }
    }
}

const astVerifyFunctionPatterns = ast => {
    let failure = false
    for (const fn of ast.fns) {
        const seen = new Set()
        for (const {name, node} of patternsWalkSymbols(fn.patterns)) {
            if (seen.has(name)) {
                console.log(`${position(node)}Symbol "${name}" in function "${fn.name}" is defined more than once in function pattern`)
                failure = true;
            }
            seen.add(name)
        }
    }

    return !failure;
}

const isComposite = pattern => pattern.type == "list" || pattern.type == "object"

// Visits every pattern at any depth, with the list of patterns it is part of
const patternsWalk = (patterns, visit) => {
    for (const pattern of patterns) {
        visit(pattern, patterns)
        if (pattern.type == "repeat")
            patternsWalk([pattern.data], visit)
        if (isComposite(pattern))
            patternsWalk(pattern.data, visit)
    }
}

// Runs a check on every function, printing each message it returns; true if there were none
const verifyEach = (ast, checkFunction) => {
    let failure = false
    for (const fn of ast.fns) {
        for (const message of checkFunction(fn)) {
            console.log(message)
            failure = true
        }
    }
    return !failure
}

// "p..." goes on the last item of a list or object, and p is a single item (not a list or object)
const astVerifyRepeats = ast => verifyEach(ast, fn => {
    const messages = []
    patternsWalk(fn.patterns, (pattern, siblings) => {
        if (pattern.type != "repeat")
            return
        if (siblings[siblings.length - 1] != pattern)
            messages.push(`${position(pattern)}Function "${fn.name}": "..." can only go on the last item of a list or object pattern`)
        else if (isComposite(pattern.data))
            messages.push(`${position(pattern)}Function "${fn.name}": "..." can only repeat a single item, such as "rest...", "number..." or "n@number...", not a list or object`)
    })
    return messages
})

// Type names are reserved: they can't name a function or a value
const astVerifyTypeNames = ast => verifyEach(ast, fn => {
    const messages = []
    if (isTypeName(fn.name))
        messages.push(`${position(fn.body[0])}"${fn.name}" is a type name, so it can't name a function`)
    patternsWalk(fn.patterns, pattern => {
        if (pattern.bind && isTypeName(pattern.bind))
            messages.push(`${position(pattern)}Function "${fn.name}": "${pattern.bind}" is a type name, so it can't name a value`)
    })
    return messages
})

// Function names called in a body, at any depth (also inside quotations, which run later)
const exprsCollectCalls = exprs => exprs.flatMap(expr =>
    expr.type == "function" ? [expr] :
    (expr.type == "list" || expr.type == "object") ? exprsCollectCalls(expr.data) : [])

const astVerifyFunctionBodies = ast => {
    let failure = false
    for (const fn of ast.fns) {
        for (const expr of exprsCollectCalls(fn.body)) {
            if (!ast.internals.includes(expr.data) && !astFunctionExists(ast, expr.data)) {
                console.log(`${position(expr)}Symbol "${expr.data}" in function "${fn.name}" is not defined as variable in patterns or function`)
                failure = true;
            }
        }
    }

    return !failure;
}

const astMainDefined = ast => astFunctionExists(ast, "main")


function check(ast) {
    //Verify that every 'name refers to an existing function (before patterns turn them into matchers)
    if(!astVerifyFuncrefs(ast))
        return false;

    //We substitute every symbol in body either as variable or function
    astProcessSymbols(ast);

    //Verify that type names are not used as names
    if(!astVerifyTypeNames(ast))
        return false;

    //Verify that "..." is used only where it can be
    if(!astVerifyRepeats(ast))
        return false;

    //Verify that symbols in patterns are not defined multiple times
    if(!astVerifyFunctionPatterns(ast))
        return false;

    //Verify that every symbol classified as function is indeed defined
    if(!astVerifyFunctionBodies(ast))
        return false;

    //Verify "main" entry point is defined
    if(!astMainDefined(ast)) {
        console.log("No 'main' function defined")
        return false;
    }

    //Simulate every body with types, to find errors that would certainly happen when running
    if(!checkTypes(ast))
        return false;

    return true;
}

module.exports = {
    check
}
