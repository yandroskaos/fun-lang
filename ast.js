const astGetFunction = (ast, name) => {
    result = []

    for(const fn of ast.fns) {
        if (fn.name == name) 
            result.push(fn);
    }

    return result;
}

const astFunctionExists = (ast, name) => astGetFunction(ast, name).length > 0;

function objectFindField(object, name) {
    for(const item of object.data) {
        if (item.name == name) {
            return item
        }
    }
    return null
}

// "line 3, column 7: " for error messages, or "" if the position is unknown
const position = node => node && node.where ? `line ${node.where.line}, column ${node.where.column}: ` : ""

// Type names: reserved words that, in a pattern, match any value of that type.
// Each maps to the value types it accepts ("function" accepts function and operator values).
const typeNames = {
    number:   ["number"],
    string:   ["string"],
    boolean:  ["bool"],
    list:     ["list"],
    object:   ["object"],
    function: ["function", "operator"],
}

const isTypeName = name => Object.hasOwn(typeNames, name)

module.exports = {
    position,
    typeNames,
    isTypeName,
    astGetFunction,
    astFunctionExists,
    objectFindField
}
