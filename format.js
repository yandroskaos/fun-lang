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

// Type names as they appear in messages
const typeName = type => ({bool: "boolean"})[type] || type

// "x", "x and y", "x, y and z"
const joinAnd = items => items.length <= 1 ? items.join("") : `${items.slice(0, -1).join(", ")} and ${items[items.length - 1]}`

const countWords = ["no values", "one value", "two values", "three values"]

module.exports = {
    formatItem,
    formatValue,
    formatStack,
    typeName,
    joinAnd,
    countWords
}
