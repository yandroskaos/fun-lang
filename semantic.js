const {astFunctionExists, position} = require('./ast');
const {checkTypes} = require('./typecheck');

const patternsWalkSymbols = patterns => {
    return patterns.reduce( (symbols, pattern) => {
        return symbols.concat(patternGetSymbols(pattern))
    }, []);
}

const patternGetSymbols = pattern => {
    let symbols = []

    if("name" in pattern)
        symbols.push({name: pattern.name, node: pattern})

    // "symbol" before names are processed, "variable" after
    if (pattern.type == "symbol" || pattern.type == "variable")
        symbols.push({name: pattern.data, node: pattern})

    if (pattern.type == "rest")
        symbols.push({name: pattern.data, node: pattern})

    if (pattern.type == "list" || pattern.type == "object")
        symbols = symbols.concat(patternsWalkSymbols(pattern.data));

    return symbols;
}


const patternsContainSymbol = (patterns, symbol) => {
    return patterns.reduce( (result, pattern) => {
        return result || patternHasSymbol(pattern, symbol)
    }, false);
}

const patternHasSymbol = (pattern, symbol) => {
    if("name" in pattern)
        if (pattern.name == symbol)
            return true;

    if (pattern.type == "symbol")
        return pattern.data == symbol;

    if (pattern.type == "rest")
        return pattern.data == symbol;

    if (pattern.type == "list" || pattern.type == "object")
        return patternsContainSymbol(pattern.data, symbol);

    return false;
}

const functionProcessBodySymbols = (patterns, expr) => {
    if (expr.type == "symbol") {

        expr.type = patternsContainSymbol(patterns, expr.data) ? "variable" : "function" ;

    } else if (expr.type == "list" || expr.type == "object") {
        
        for(const item of expr.data)
            functionProcessBodySymbols(patterns, item)
    }
}

// In patterns, a bare name is always a variable, even if a function has the same name,
// and 'name matches the function "name"
const functionProcessPatternsSymbols = (ast, expr) => {
    if (expr.type == "symbol") {

        expr.type = "variable";

    } else if (expr.type == "funcref") {

        expr.type = "function";

    } else if (expr.type == "list" || expr.type == "object") {

        for(const item of expr.data)
            functionProcessPatternsSymbols(ast, item)
    }
}

// Every 'name, in patterns or bodies, must refer to a function that exists
const exprsCollectFuncrefs = exprs => exprs.flatMap(expr =>
    expr.type == "funcref" ? [expr] :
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
            if (name == "_")
                continue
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

// True if "::" directly follows a list or object pattern, at any depth: the shape of the old rest syntax.
// A "::" elsewhere, such as "[::]", is a real operator pattern matching a quoted cons.
// Returns the "::" node, or undefined.
const patternsFindOldRestSyntax = patterns => {
    for (let i = 0; i < patterns.length; i++) {
        const pattern = patterns[i]
        if (pattern.type == "operator" && pattern.data == "::" && i > 0 && isComposite(patterns[i - 1]))
            return pattern
        if (isComposite(pattern)) {
            const found = patternsFindOldRestSyntax(pattern.data)
            if (found)
                return found
        }
    }
}

// "::" was the old syntax for the rest of a list in patterns ("[x]::xs"), now it is "[x]#xs".
// Without this check, "::" is silently parsed as an operator pattern that never matches.
const astVerifyNoConsInPatterns = ast => {
    let failure = false
    for (const fn of ast.fns) {
        const cons = patternsFindOldRestSyntax(fn.patterns)
        if (cons) {
            console.log(`${position(cons)}Function "${fn.name}" uses "::" in its patterns. To match the rest of a list, use "#", as in "[x]#xs"`)
            failure = true;
        }
    }

    return !failure;
}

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

    //Verify that patterns do not use the old "::" rest syntax
    if(!astVerifyNoConsInPatterns(ast))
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
