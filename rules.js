// What every operator and internal function takes from the stack and what it leaves.
// Shared by the runtime checks (vm.js) and the checks before running (typecheck.js), so they never disagree.
//
//   inputs:   how many values it takes, deepest first ("b a +": b is the first input)
//   allowed:  for each input, the types it accepts (absent or null: any type)
//   same:     all inputs must have the same type
//   expected: how the allowed inputs are described in type errors
//   result:   the type it leaves on the stack: a type, "same" (the type of its inputs),
//             null (nothing), or "unknown" (it runs code, so its effect is not known)

const rules = {
    ".":  {inputs: 1, allowed: [["list", "function", "operator"]], expected: "a list or a function", result: "unknown"},
    "::": {inputs: 2, allowed: [null, ["list"]],                  expected: "a value and a list",   result: "list"},
    ":":  {inputs: 3, allowed: [["string"], null, ["object"]],     expected: "a string key, a value and an object", result: "object"},

    "==": {inputs: 2, result: "bool"},
    "!=": {inputs: 2, result: "bool"},
    // Ordering only compares numbers: comparing strings has too many open questions
    // (lexicographic order, case, Unicode), so it is left out for now
    ">":  {inputs: 2, allowed: [["number"], ["number"]], expected: "two numbers", result: "bool"},
    "<":  {inputs: 2, allowed: [["number"], ["number"]], expected: "two numbers", result: "bool"},
    ">=": {inputs: 2, allowed: [["number"], ["number"]], expected: "two numbers", result: "bool"},
    "<=": {inputs: 2, allowed: [["number"], ["number"]], expected: "two numbers", result: "bool"},
    "&&": {inputs: 2, result: "bool"},
    "||": {inputs: 2, result: "bool"},
    "!":  {inputs: 1, result: "bool"},

    "+":  {inputs: 2, allowed: [["number", "string"], ["number", "string"]], same: true, expected: "two numbers or two strings", result: "same"},
    "-":  {inputs: 2, allowed: [["number"], ["number"]], expected: "two numbers", result: "number"},
    "*":  {inputs: 2, allowed: [["number"], ["number"]], expected: "two numbers", result: "number"},
    "/":  {inputs: 2, allowed: [["number"], ["number"]], expected: "two numbers", result: "number"},
    "%":  {inputs: 2, allowed: [["number"], ["number"]], expected: "two numbers", result: "number"},

    // Internal functions
    "show": {inputs: 1, result: null},
}

// Checks the types of the inputs of an operation. Each type may be null when it is not known
// (only possible before running): unknown types are never an error.
const typesAccepted = (rule, types) => {
    for (let i = 0; i < types.length; i++) {
        const allowed = rule.allowed && rule.allowed[i]
        if (types[i] && allowed && !allowed.includes(types[i]))
            return false
    }
    if (rule.same) {
        const known = types.filter(t => t)
        if (known.some(t => t != known[0]))
            return false
    }
    return true
}

// The type an operation leaves, given the types of its inputs (null when not known)
const resultType = (rule, types) => {
    if (rule.result == "same")
        return types.find(t => t) || null
    return rule.result
}

module.exports = {
    rules,
    typesAccepted,
    resultType
}
