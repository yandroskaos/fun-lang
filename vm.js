const util = require('util');

// Colors only when printing to a terminal, so piped output stays plain text
const inspect = value => util.inspect(value, false, null, process.stdout.isTTY === true)

const {astGetFunction, objectFindField, position} = require('./ast');
const {setWhere} = require('./combinators');

const data = []
const code = []

const pop  = ()   => data.pop()
const push = item => data.push(item)

// Values printed as they are written in fun, so printed values can be pasted back into a program.
// Lists and objects hold code (a list is a quotation): a call prints as "sq" and a function value as "'sq".
// On the stack, a function is a value, so it prints as "'sq".
const formatItem = item => {
    switch(item.type) {
        case "number":   return String(item.data)
        case "string":   return `"${item.data}"`
        case "bool":     return String(item.data)
        case "list":     return `[${item.data.map(formatItem).join(" ")}]`
        case "object":   return `{${item.data.map(field => `${field.name}:${formatItem(field)}`).join(" ")}}`
        case "function": return item.data
        case "funcref":  return `'${item.data}`
        case "operator": return item.data
        case "push":     return formatValue(item.data)
    }
    return `<${item.type}>`
}

const formatValue = value => value.type == "function" ? `'${value.data}` : formatItem(value)

// The stack from bottom to top, as it would be written to build it
const formatStack = stack => stack.length > 0 ? stack.map(formatValue).join(" ") : "(empty)"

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

const and = () => { //&&
    const a = pop()
    const b = pop()
    push({type:"bool", data:(a.data && b.data)})
}

const or = () => { //||
    const a = pop()
    const b = pop()
    push({type:"bool", data:(a.data || b.data)})
}

const not = () => { //!
    const a = pop()
    push({type:"bool", data:!a.data})
}

// An error in the fun program (not in the interpreter): reported with the position of the code that failed
class FunError extends Error {}

const typeName = value => ({bool: "boolean"})[value.type] || value.type

const describe = value => `${formatValue(value)} (${typeName(value)})`

// Takes the two values an operator works on, "b a op", after checking them.
// On error nothing is taken, so the error shows the stack as it was.
const takeTwo = (op, valid, expected) => {
    if (data.length < 2)
        throw new FunError(`${op} needs two values, but the stack has ${data.length}`)
    const [b, a] = data.slice(-2)
    if (!valid(b, a))
        throw new FunError(`Type error: ${op} needs ${expected}, got ${describe(b)} and ${describe(a)}`)
    pop()
    pop()
    return [b, a]
}

const bothNumbers = (b, a) => b.type == "number" && a.type == "number"
const bothStrings = (b, a) => b.type == "string" && a.type == "string"

const plus = () => { //+
    const [b, a] = takeTwo("+", (b, a) => bothNumbers(b, a) || bothStrings(b, a), "two numbers or two strings")
    push({type:b.type, data:(b.data + a.data)})
}

const arithmetic = (op, fn) => () => {
    const [b, a] = takeTwo(op, bothNumbers, "two numbers")
    push({type:"number", data:fn(b.data, a.data)})
}

const minus = arithmetic("-", (b, a) => b - a)
const times = arithmetic("*", (b, a) => b * a)
const div   = arithmetic("/", (b, a) => b / a)
const rem   = arithmetic("%", (b, a) => b % a)

//Internals
function executeInternal(name) {
    const internalsTable = {
        "show" : show,
    }
    const cmd = internalsTable[name]
    cmd()
}

const show = () => {
    const a = pop()
    console.log(formatValue(a))
}


// VM function
function matchItem(pattern, actual, ctx) {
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

function matchList(pattern, actual, ctx) {
    if (pattern.type != actual.type)
        return false
    
    // Empty list
    if (pattern.data.length == 0)
        return actual.data.length == 0

    // Check list
    let hasRest = false
    for(let i = 0; i < pattern.data.length; i++)
    {
        const patternItem = pattern.data[i]

        //Check if there is a "rest" (always the last item) as that will match the remaining items
        if(patternItem.type == "rest") {
            ctx[patternItem.data] = {type: "list", data: copy(actual.data.slice(i))}
            hasRest = true
            break
        }

        //Check if index is actually greater that stack list length
        if( i >= actual.data.length)
            return false

        //Try to match both list elements
        const stackItem = actual.data[i]
            
        if(!matchItem(patternItem, stackItem, ctx))
            return false;
    }

    //Without a rest, the list must not have more items than the pattern
    if(!hasRest && actual.data.length != pattern.data.length)
        return false

    //Add name as this list to ctx if matched and if named
    if("name" in pattern) {
        ctx[pattern.name] = {type: "list", data: copy(actual.data)}
    }

    return true
}

function matchObject(pattern, actual, ctx) {
    if (pattern.type != actual.type)
        return false
    
    // Empty object
    if (pattern.data.length == 0)
        return actual.data.length == 0

    let mustHaveKeys = 0
    for(let i = 0; i < pattern.data.length; i++)
    {
        const patternItem = pattern.data[i]
        
        //Check if there is a "rest" as that will match
        if(patternItem.type == "rest") {
            // Calculate rest which is all keys except explicitly named in pattern ones
            let rest = []
            for(const item of actual.data) {
                if(!objectFindField(pattern, item.name))
                    rest.push(copy(item))
            }

            ctx[patternItem.data] = {type: "object", data: rest}
            break
        }

        mustHaveKeys++;

        if(patternItem.name != "_") {
            // Find field
            const actualItem = objectFindField(actual, patternItem.name)
            if(!actualItem)
                return false
            
            // Try to match field
            if(!matchItem(patternItem, actualItem, ctx))
                return false

            // Add variable to ctx
            ctx[patternItem.name] = copy(actualItem)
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

    if (actual.data.length < mustHaveKeys)
        return false

    //Add name as this list to ctx if matched and if named
    if("name" in pattern) {
        ctx[pattern.name] = {type: "object", data: copy(actual.data)}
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

                    if(!success) {
                        console.log(`${position(item)}No stack match for function "${item.data}"`)
                        console.log("Stack: " + formatStack(data))
                        process.exitCode = 1
                        return
                    }
                }
                break
            case "operator":
                try {
                    executeOperator(item.data)
                } catch (e) {
                    if (!(e instanceof FunError))
                        throw e
                    console.log(`${position(item)}${e.message}`)
                    console.log("Stack: " + formatStack(data))
                    process.exitCode = 1
                    return
                }
                break
            /*
            case "native":
                symbol.data()
                break
            */
        }
    }

    // Show whatever is left on the stack, if anything
    if(data.length > 0) {
        console.log("Stack: " + formatStack(data))
    }
}

module.exports = {
    evaluate
}
