const astGetFunction = (ast, name) => {
    result = []

    for(const fn of ast.fns) {
        if (fn.name == name) 
            result.push(fn);
    }

    return result;
}

const astFunctionExists = (ast, name) => astGetFunction(ast, name).length > 0;

// The declaration of a function (patterns name -> results ;), or undefined
const astGetDeclaration = (ast, name) => ast.decls.find(decl => decl.name == name)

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
// "void" means no values: it is only used as the results of an effect ("-> void"), and matches nothing.
const typeNames = {
    number:   ["number"],
    string:   ["string"],
    boolean:  ["bool"],
    list:     ["list"],
    object:   ["object"],
    function: ["function", "operator"],
    void:     [],
}

const isTypeName = name => Object.hasOwn(typeNames, name)

// The value types a pattern can match, or null if any. Only the outer shape: [number...] accepts any list,
// and [a -> b] anything callable. This is what declarations check when a function is called.
const patternAccepts = pattern => {
    switch (pattern.type) {
        case "typed":    return typeNames[pattern.data]
        case "effect":   return ["list", "function", "operator"]
        case "number":
        case "string":
        case "bool":
        case "list":
        case "object":
        case "function":
        case "operator": return [pattern.type]
    }
    return null
}

module.exports = {
    position,
    typeNames,
    isTypeName,
    patternAccepts,
    astGetFunction,
    astGetDeclaration,
    astFunctionExists,
    objectFindField
}
