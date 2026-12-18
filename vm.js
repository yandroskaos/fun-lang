const util = require('util');

// Colors only when printing to a terminal, so piped output stays plain text
const inspect = value => util.inspect(value, false, null, process.stdout.isTTY === true)

const {astGetFunction, astGetDeclaration, objectFindField, position, typeNames, isTypeName, patternAccepts} = require('./ast');
const {setWhere} = require('./combinators');
const {formatItem, formatValue, formatStack, typeName, joinAnd, countWords, countValues, formatSignature} = require('./format');
const {rules, typesAccepted} = require('./rules');

const data = []
const code = []

const pop  = ()   => data.pop()
const push = item => data.push(item)

// Deep copy that keeps the hidden source positions, so runtime errors can say where the code was written
const copy = item => {
    if (Array.isArray(item))
        return item.map(copy)
    if (item && typeof item == "object") {
        const result = {}
        for (const key in item)
            result[key] = copy(item[key])
        setWhere(result, item.where)
        return result
    }
    return item
}

function itemsAreEqual(a, b) {
    if(a.type != b.type)
        return false

    switch(a.type) {
        case "bool":
        case "number":
        case "string":
        case "function":
        case "operator":
            return (a.data == b.data)
        case "list":
            if(a.data.length != b.data.length)
                return false
            for(let i = 0; i < a.data.length; i++) {
                const r = itemsAreEqual(a.data[i], b.data[i])
                if (!r)
                    return false
            }
            return true
        case "object":
            if(a.data.length != b.data.length)
                return false
        
            for(let i = 0; i < a.data.length; i++) {
                const field = objectFindField(b, a.data[i].name)
                if(!field)
                    return false
                const r = itemsAreEqual(a.data[i], field)
                if (!r)
                    return false
            }
            return true
    }
    return false
}

//OPERATORS
// = operator???
function executeOperator(name) {
    const opTable = {
        "."  : apply,
        ":"  : field,
        "::" : cons,
        "==" : equal,
        "!=" : notEqual,
        ">"  : greaterThan,
        "<"  : lesserThan,
        ">=" : greaterEqualThan,
        "<=" : lesserEqualThan,
        "&&" : and,
        "||" : or,
        "!"  : not,
        "+"  : plus,
        "-"  : minus,
        "*"  : times,
        "/"  : div,
        "%"  : rem        
    }
    checkInputs(name)
    const op = opTable[name]
    op()
}

const apply = () => { //.
    const item = pop()

    // A function value ('name) or an operator value is run directly
    if(item.type == "function" || item.type == "operator") {
        code.push(item)
        return
    }

    // A list is run as code
    while(item.data.length > 0) {
        code.push(item.data.pop())
    }
}

const cons = () => { //::
    const list = pop()
    const item = pop() 
    list.data.unshift(item)
    push(list)
}

const field = () => { //:
    const obj = pop()
    const value = pop()
    const field = pop()

    let success = false
    for(const f of obj.data) {
        if(f.name == field.data) {
            f.type = value.type
            f.data = value.data
            success = true
            break
        }
    }
    if(!success)
    {
        const o = {name:field.data, type:value.type, data:value.data}
        obj.data.push(o)
    }
    push(obj)
}

const equal = () => { //==
    const a = pop()
    const b = pop()
    push({type:"bool", data:itemsAreEqual(a, b)})
}

const notEqual = () => { //!=
    equal()
    const a = pop()
    push({type:"bool", data:!a.data})
}

const greaterThan = () => { //>
    const a = pop()
    const b = pop()
    push({type:"bool", data:(b.data > a.data)})
}

const lesserThan = () => { //<
    const a = pop()
    const b = pop()
    push({type:"bool", data:(b.data < a.data)})
}

const greaterEqualThan = () => { //>=
    const a = pop()
    const b = pop()
    push({type:"bool", data:(b.data >= a.data)})
}

const lesserEqualThan = () => { //<=
    const a = pop()
    const b = pop()
    push({type:"bool", data:(b.data <= a.data)})
}

// Truthiness for &&, || and !: each type has one false value, its zero or empty value
// (false, 0, "", [] and {}); every other value, including functions, is true.
// Patterns and == don't use this: they compare values exactly.
const truthy = value => {
    switch(value.type) {
        case "bool":   return value.data
        case "number": return value.data != 0
        case "string": return value.data != ""
        case "list":
        case "object": return value.data.length > 0
    }
    return true
}

// The result is always a boolean, never one of the inputs
const and = () => { //&&
    const a = pop()
    const b = pop()
    push({type:"bool", data:(truthy(b) && truthy(a))})
}

const or = () => { //||
    const a = pop()
    const b = pop()
    push({type:"bool", data:(truthy(b) || truthy(a))})
}

const not = () => { //!
    const a = pop()
    push({type:"bool", data:!truthy(a)})
}

// An error in the fun program (not in the interpreter): reported with the position of the code that failed
class FunError extends Error {}

const describe = value => `${formatValue(value)} (${typeName(value.type)})`

// Checks the values an operator or internal function is about to take, following rules.js.
// Nothing is taken on error, so the error shows the stack as it was.
const checkInputs = name => {
    const rule = rules[name]
    if (data.length < rule.inputs) {
        const has = data.length == 0 ? "the stack is empty" : `the stack has ${countWords[data.length]}`
        throw new FunError(`${name} needs ${countWords[rule.inputs]}, but ${has}`)
    }
    const inputs = data.slice(-rule.inputs)
    if (!typesAccepted(rule, inputs.map(value => value.type)))
        throw new FunError(`Type error: ${name} needs ${rule.expected}, got ${joinAnd(inputs.map(describe))}`)
}

// A declared function (patterns name -> results ;) checks the values it is about to take:
// how many, and their outer types (a list for [number...], something callable for [a -> b])
const checkDeclaration = decl => {
    const n = decl.patterns.length
    if (data.length < n) {
        const has = data.length == 0 ? "the stack is empty" : `the stack has ${countValues(data.length)}`
        throw new FunError(`${decl.name} needs ${countValues(n)}, but ${has}`)
    }
    const inputs = data.slice(data.length - n)
    const fits = decl.patterns.every((pattern, i) => {
        const accepts = patternAccepts(pattern)
        return !accepts || accepts.includes(inputs[i].type)
    })
    if (!fits)
        throw new FunError(`Type error: ${decl.name} is declared as "${formatSignature(decl)}", got ${joinAnd(inputs.map(describe))}`)
}

const plus = () => { //+ (two numbers or two strings, checked by checkInputs)
    const a = pop()
    const b = pop()
    push({type:b.type, data:(b.data + a.data)})
}

const arithmetic = fn => () => {
    const a = pop()
    const b = pop()
    push({type:"number", data:fn(b.data, a.data)})
}

const minus = arithmetic((b, a) => b - a)
const times = arithmetic((b, a) => b * a)
const div   = arithmetic((b, a) => b / a)
const rem   = arithmetic((b, a) => b % a)

//Internals
function executeInternal(name) {
    const internalsTable = {
        "show" : show,
    }
    checkInputs(name)
    const cmd = internalsTable[name]
    cmd()
}

const show = () => {
    const a = pop()
    console.log(formatValue(a))
}


// VM function

// A matched value as a variable holds it: a copy, without the field name it may have had in an object
const valueOf = item => ({type: item.type, data: copy(item.data)})

function matchItem(pattern, actual, ctx) {
    if (!matchShape(pattern, actual, ctx))
        return false

    // name@pattern: the name holds the whole value matched
    if (pattern.bind)
        ctx[pattern.bind] = valueOf(actual)

    return true
}

function matchShape(pattern, actual, ctx) {
    switch(pattern.type) {
        case "bool":
        case "number":
        case "string":
            return (actual.type == pattern.type && actual.data == pattern.data)

        case "any":
            return true

        case "function":
        case "operator":
            return (actual.type == pattern.type && actual.data == pattern.data)

        case "typed":
            return typeNames[pattern.data].includes(actual.type)

        // [a -> b]: anything callable; what it does can only be checked before running
        case "effect":
            return ["list", "function", "operator"].includes(actual.type)

        case "variable":
            ctx[pattern.data] = actual
            return true

        case "list":
            return matchList(pattern, actual, ctx)

        case "object":
            return matchObject(pattern, actual, ctx)
    }

    console.log("[ERROR] can't reach here")
    console.log("PATTERN = ", inspect(pattern))
    console.log("ACTUAL  = ", inspect(actual))
    console.log("CTX     = ", inspect(ctx))
    throw "[ERROR] at matchItem"
}

// The repeated pattern of a list or object (p... is always the last item), or null
const repeatOf = pattern => {
    const last = pattern.data[pattern.data.length - 1]
    return last && last.type == "repeat" ? last.data : null
}

// Names a repeated pattern binds: a variable and/or a name@
const repeatNames = pattern => [pattern.type == "variable" ? pattern.data : null, pattern.bind].filter(name => name)

// p... : every item must match p. Each name p binds holds all the values it matched,
// collected by "build" into a list (for lists) or an object with the same keys (for objects).
function matchRepeat(pattern, items, ctx, build) {
    const names = repeatNames(pattern)
    const collected = Object.fromEntries(names.map(name => [name, []]))
    for (const item of items) {
        const itemCtx = {}
        if (!matchItem(pattern, item, itemCtx))
            return false
        for (const name of names)
            collected[name].push(valueOf(itemCtx[name]))
    }
    for (const name of names)
        ctx[name] = build(collected[name])
    return true
}

function matchList(pattern, actual, ctx) {
    if (pattern.type != actual.type)
        return false

    const repeat = repeatOf(pattern)
    const fixed = repeat ? pattern.data.slice(0, -1) : pattern.data

    // Without p..., the list must have exactly as many items as the pattern; with it, at least as many
    if (repeat ? actual.data.length < fixed.length : actual.data.length != fixed.length)
        return false

    for (let i = 0; i < fixed.length; i++)
        if (!matchItem(fixed[i], actual.data[i], ctx))
            return false

    if (repeat)
        return matchRepeat(repeat, actual.data.slice(fixed.length), ctx, values => ({type: "list", data: values}))

    return true
}

function matchObject(pattern, actual, ctx) {
    if (pattern.type != actual.type)
        return false
    
    // Empty object
    if (pattern.data.length == 0)
        return actual.data.length == 0

    const repeat = repeatOf(pattern)
    const fields = repeat ? pattern.data.slice(0, -1) : pattern.data

    for (const patternItem of fields) {
        if(patternItem.name != "_") {
            // Find field
            const actualItem = objectFindField(actual, patternItem.name)
            if(!actualItem)
                return false
            
            // Try to match field
            if(!matchItem(patternItem, actualItem, ctx))
                return false

            // The key also names the value, unless it is a type name ({number:n} binds only n)
            if (!isTypeName(patternItem.name))
                ctx[patternItem.name] = valueOf(actualItem)
        } else {
            if(patternItem.type != "any") {
                
                // Search a match value inside object
                let success = false
                for(const item of actual.data) {
                    success = matchItem(patternItem, item, ctx)
                    if(success)
                        break
                }
                if(!success)
                    return false
            }
        }
    }

    if (actual.data.length < fields.length)
        return false

    // p... : the fields not named in the pattern, each value matching p
    if (repeat) {
        const others = actual.data.filter(item => !objectFindField({data: fields}, item.name))
        const build = values => ({type: "object", data: values.map((value, i) => ({name: others[i].name, ...value}))})
        return matchRepeat(repeat, others, ctx, build)
    }

    return true
}

function calculateCtx(fn) {
    if(fn.patterns.length > data.length)
        return null 

    const newCtx = {}
    
    if(fn.patterns.length == 0)
        return newCtx 

    const actualArgs = data.slice(-fn.patterns.length)

    let success = true
    for(let i = 0; i < fn.patterns.length; i++) {
        success = matchItem(fn.patterns[i], actualArgs[i], newCtx)
        if(!success)
            break
    }

    if(success) {
        data.splice(-fn.patterns.length)
    } 

    return success ? newCtx : null
}

// Replaces variables by their values. Outside a quotation, a variable always pushes its value:
// a function or operator value is pushed, not called (only "." calls it).
// Inside a quotation, the value is inserted as code, so "[x] ." runs x.
function substituteVars(expr, ctx, inQuotation = false) {
    if (expr.type == "variable") {
        let value = copy(ctx[expr.data])
        if (!inQuotation && (value.type == "function" || value.type == "operator"))
            value = {type: "push", data: value}
        // Insite substitution
        for(const key in expr)
            delete expr[key]
        for(const key in value)
            expr[key] = value[key]
    } else if(expr.type == "list" || expr.type == "object") {
        for (const item of expr.data) {
            substituteVars(item, ctx, true)
        }
    }
}

function pushCode(fn, ctx) {
    for(let i = fn.body.length - 1; i >= 0; i--) {
        const expr = copy(fn.body[i])
        substituteVars(expr, ctx)
        code.push(expr)
    }
}

function evaluate(program, debug = false) {
    if(debug) {
        console.log("----------------------------")
    }
    
    code.push({type:"function", data:"main"})

    while(code.length > 0) {
        if(debug) {
            // The code stack runs from its end, so it is printed reversed: next item first
            console.log("Code: " + (code.length > 0 ? [...code].reverse().map(formatItem).join(" ") : "(empty)"))
            console.log("Stack: " + formatStack(data))
            console.log("----------------------------")
        }

        const item = code.pop();

        try {
            step(program, item)
        } catch (e) {
            if (!(e instanceof FunError))
                throw e
            console.log(`${position(item)}${e.message}`)
            console.log("Stack: " + formatStack(data))
            process.exitCode = 1
            return
        }
    }

    // Show whatever is left on the stack, if anything
    if(data.length > 0) {
        console.log("Stack: " + formatStack(data))
    }
}

// Runs one item of code. Errors in the fun program are thrown as FunError.
function step(program, item) {
        switch(item.type) {
            //Constant
            case "bool":
            case "number":
            case "string":
            case "list":
            case "object":
                data.push(copy(item))
                break
            //Function as a value, without calling it
            case "funcref":
                data.push({type:"function", data:item.data})
                break
            //Function or operator value held by a variable, pushed without running it
            case "push":
                data.push(item.data)
                break
            //Code
            case "function":
                if (program.internals.includes(item.data)) {
                    executeInternal(item.data)
                } else {
                    const decl = astGetDeclaration(program, item.data)
                    if (decl)
                        checkDeclaration(decl)

                    success = false
                    const defs = astGetFunction(program, item.data);
                    for(const fn of defs) {
                        ctx = calculateCtx(fn)
                        if(ctx) {
                            pushCode(fn, ctx)
                            success = true
                            break
                        }
                    }

                    if(!success)
                        throw new FunError(`No stack match for function "${item.data}"`)
                }
                break
            case "operator":
                executeOperator(item.data)
                break
        }
}

module.exports = {
    evaluate
}
