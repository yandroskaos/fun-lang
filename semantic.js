const {astFunctionExists, astGetFunction, isTypeName, position} = require('./ast');
const {formatPattern, countValues} = require('./format');

const countPatterns = n => countValues(n).replace("value", "pattern")
const {checkTypes} = require('./typecheck');

// The names a pattern binds, with the node that binds each one:
//   - plain names ("symbol" before names are processed, "variable" after), except type names
//   - name@ before any pattern
//   - object keys, which also name their value ({a} and {a:x} both bind a), except "_" and type names
// Names inside an effect ([a -> b]) are types, not values, so they are not included.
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

    } else if (expr.type == "effect") {

        for(const item of expr.inputs.concat(expr.outputs))
            functionProcessPatternsSymbols(ast, item)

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
    for (const fn of ast.fns.concat(ast.decls.map(decl => ({...decl, body: []})))) {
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
        for (const expr of fn.patterns.concat(fn.results || [])) {
            functionProcessPatternsSymbols(ast, expr)
        }
    }
    for (const decl of ast.decls) {
        for (const expr of decl.patterns.concat(decl.results)) {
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
// (and whether it is the outputs of an effect, where "void" can be)
const patternsWalk = (patterns, visit, isOutputs = false) => {
    for (const pattern of patterns) {
        visit(pattern, patterns, isOutputs)
        if (pattern.type == "repeat")
            patternsWalk([pattern.data], visit)
        if (isComposite(pattern))
            patternsWalk(pattern.data, visit)
        if (pattern.type == "effect") {
            patternsWalk(pattern.inputs, visit)
            patternsWalk(pattern.outputs, visit, true)
        }
    }
}

// Definitions and declarations: everything with patterns (and maybe results)
const astSignatures = ast => ast.fns.concat(ast.decls)

// Runs a check on every function, printing each message it returns; true if there were none
const verifyEach = (ast, checkFunction) => {
    let failure = false
    for (const fn of astSignatures(ast)) {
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
    patternsWalk(fn.patterns.concat(fn.results || []), (pattern, siblings) => {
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
        messages.push(`${position(fn)}"${fn.name}" is a type name, so it can't name a function`)
    patternsWalk(fn.patterns.concat(fn.results || []), pattern => {
        if (pattern.bind && isTypeName(pattern.bind))
            messages.push(`${position(pattern)}Function "${fn.name}": "${pattern.bind}" is a type name, so it can't name a value`)
    })
    return messages
})

// Every name a pattern uses, also as a type inside [a -> b]: what results may refer to
const patternsAllNames = patterns => {
    const names = new Set()
    patternsWalk(patterns, pattern => {
        if (pattern.bind)
            names.add(pattern.bind)
        if (pattern.type == "variable")
            names.add(pattern.data)
        if ("name" in pattern && pattern.name != "_")
            names.add(pattern.name)
    })
    return names
}

const isVoid = pattern => pattern.type == "typed" && pattern.data == "void"

// Effects: "void" alone means no values, and is the only way to say it; it can't be matched.
// Results are types: a type name, a name from the inputs (its type), [t...], [a -> b] or an object pattern.
const astVerifyEffects = ast => verifyEach(ast, fn => {
    const messages = []
    const where = `Function "${fn.name}"`

    // void: only alone, in results or in the outputs of an effect
    const checkVoid = (list, node) => {
        if (list.length > 1 && list.some(isVoid))
            messages.push(`${position(node)}${where}: void means no values, so it can't go with other results`)
    }
    patternsWalk(fn.patterns.concat(fn.results || []), (pattern, siblings, isOutputs) => {
        if (pattern.type == "effect")
            checkVoid(pattern.outputs, pattern)
        if (isVoid(pattern) && !isOutputs && !(fn.results || []).includes(pattern))
            messages.push(`${position(pattern)}${where}: void means no values, so it can only be a result, as in "-> void"`)
    })

    if (!fn.results)
        return messages

    checkVoid(fn.results, fn)
    const names = patternsAllNames(fn.patterns)
    patternsWalk(fn.results, pattern => {
        if (["number", "string", "bool", "function", "operator", "any"].includes(pattern.type) || pattern.bind)
            messages.push(`${position(pattern)}${where}: results are types, so "${formatPattern(pattern)}" can't be one`)
        if (pattern.type == "variable" && !names.has(pattern.data))
            messages.push(`${position(pattern)}${where}: the result "${pattern.data}" is not a type, nor a name used in the inputs`)
    })
    return messages
})

// A declaration (patterns name -> results ;) describes all the definitions of a function:
// there is one at most, the function is defined, and every definition takes as many values
const astVerifyDeclarations = ast => {
    let failure = false
    const fail = message => {
        console.log(message)
        failure = true
    }
    const seen = new Set()
    for (const decl of ast.decls) {
        if (seen.has(decl.name)) {
            fail(`${position(decl)}Function "${decl.name}" is declared more than once`)
            continue
        }
        seen.add(decl.name)
        const defs = astGetFunction(ast, decl.name)
        if (defs.length == 0)
            fail(`${position(decl)}Function "${decl.name}" is declared, but not defined`)
        for (const fn of defs)
            if (fn.patterns.length != decl.patterns.length)
                fail(`${position(fn)}Function "${fn.name}" is declared to take ${countValues(decl.patterns.length)}, but this definition has ${countPatterns(fn.patterns.length)}`)
    }
    return !failure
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

    //Verify that type names are not used as names
    if(!astVerifyTypeNames(ast))
        return false;

    //Verify that "..." is used only where it can be
    if(!astVerifyRepeats(ast))
        return false;

    //Verify void and results (-> ...)
    if(!astVerifyEffects(ast))
        return false;

    //Verify declarations (patterns name -> results ;)
    if(!astVerifyDeclarations(ast))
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
