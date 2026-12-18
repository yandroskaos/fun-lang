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

module.exports = {
    position,
    astGetFunction,
    astFunctionExists,
    objectFindField
}
