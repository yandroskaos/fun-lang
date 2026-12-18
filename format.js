// How fun values and code are printed: as they are written in fun, so they can be pasted back into a program.
// Used by show, by error messages, and by the checks before running (which print source code the same way).

// Lists and objects hold code (a list is a quotation): a call prints as "sq" and a function value as "'sq".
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
        case "variable": return item.data
        case "push":     return formatValue(item.data)
    }
    return `<${item.type}>`
}

// On the stack, a function is a value, so it prints as "'sq"
const formatValue = value => value.type == "function" ? `'${value.data}` : formatItem(value)

// The stack from bottom to top, as it would be written to build it
const formatStack = stack => stack.length > 0 ? stack.map(formatValue).join(" ") : "(empty)"

// Patterns as they are written, for messages: [x rest...], n@number, [a -> b]
const formatPattern = pattern => {
    const bind = pattern.bind ? `${pattern.bind}@` : ""
    return bind + formatPatternShape(pattern)
}

const formatPatterns = patterns => patterns.map(formatPattern).join(" ")

const formatPatternShape = pattern => {
    switch(pattern.type) {
        case "any":      return "_"
        case "typed":
        case "variable":
        case "symbol":
        case "operator": return pattern.data
        case "function": return `'${pattern.data}`
        case "repeat":   return `${formatPattern(pattern.data)}...`
        case "list":     return `[${formatPatterns(pattern.data)}]`
        case "object":   return `{${pattern.data.map(formatField).join(" ")}}`
        case "effect":   return `[${formatPatterns(pattern.inputs)}${pattern.inputs.length > 0 ? " " : ""}-> ${formatPatterns(pattern.outputs)}]`
    }
    return formatItem(pattern)
}

// {a}, {a:1}, {_:true}, {rest...}
const formatField = field =>
    field.type == "repeat" ? formatPattern(field) :
    field.type == "any" && !field.bind ? field.name :
    `${field.name}:${formatPattern(field)}`

// "[a...] fn@[a -> b] map -> [b...]"
const formatSignature = decl => `${formatPatterns(decl.patterns)}${decl.patterns.length > 0 ? " " : ""}${decl.name} -> ${formatPatterns(decl.results)}`

// Type names as they appear in messages
const typeName = type => ({bool: "boolean"})[type] || type

// "x", "x and y", "x, y and z"
const joinAnd = items => items.length <= 1 ? items.join("") : `${items.slice(0, -1).join(", ")} and ${items[items.length - 1]}`

const countWords = ["no values", "one value", "two values", "three values"]

// "one value", "two values"... for any number
const countValues = n => countWords[n] ?? `${n} values`

module.exports = {
    formatItem,
    formatValue,
    formatStack,
    typeName,
    joinAnd,
    countWords,
    countValues,
    formatPattern,
    formatPatterns,
    formatSignature
}
