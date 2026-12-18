const {
    success,
    fail,
    
    eoi,

    match,
    ignore,
    
    backtrack,
    
    at,
    notAt,
    optional,
    star,
    plus,
    sequence,
    choice,
    
    rule
} = require("./combinators")

const compose = (...fns) => initial => {
    let r = initial;
    for(const fn of fns)
        r = fn(r)
    return r
}

const parseBool = str => str == "true"

const parseString = str => str.slice(1, str.length-1)

const prune = list => list.length == 1 ? list[0] : list

const toField = list => {
    let [name, value] = list

    if (value) {
        value = Array.isArray(value) ? prune(value) : value
    } else {
        value = { type: 'any' }
    }

    return {name, ...value}
}

// A definition: patterns name [-> results] = body ;
const toFunction = list => {
    const [patterns, name, ...rest] = list
    const body = rest[rest.length - 1]
    const fn = {name, patterns, body}
    if (rest.length == 2)
        fn.results = rest[0].results
    return fn
}

// A declaration: patterns name -> results ;  (an effect for all the definitions of the function)
const toDeclaration = list => {
    const [patterns, name, {results}] = list
    return {name, patterns, results}
}

const toExpr = type => data => ({type, data})

const enhanceAst = items => ({
    internals:["show"],
    fns: items.filter(item => "body" in item),
    decls: items.filter(item => !("body" in item))
})


const operator          = rule.make()

const expr_symbol       = rule.make()
const expr_funcref      = rule.make()
const expr_bool         = rule.make()
const expr_number       = rule.make()
const expr_string       = rule.make()
const expr_basic        = rule.make()
const expr_list         = rule.make()
const expr_field        = rule.make()
const expr_object       = rule.make()
const expr              = rule.make()

const pattern_placeholder  = rule.make()
const pattern_basic        = rule.make()
const pattern_name         = rule.make()
const pattern_repeat       = rule.make()
const pattern_list         = rule.make()
const pattern_field        = rule.make()
const pattern_object       = rule.make()
const pattern_effect       = rule.make()
const pattern              = rule.make()

const function_pattern     = rule.make()
const function_body        = rule.make()
const function_definition  = rule.make()
const function_results     = rule.make()
const function_declaration = rule.make()

const program              = rule.make()


rule.set(operator, choice(
    match("."), match(":"), match("::"),
    match("=="), match("!="), match(">="), match("<="), match(">"), match("<"),
    match("&&"), match("||"), match("!"),
    match("+"), match("-"), match("*"), match("/"), match("%")),
    
    toExpr("operator") );


const aggregate_expr = (open, body, close) => sequence(ignore(open), star(body), ignore(close))

rule.set(expr_symbol, match("ID"),                                           toExpr("symbol")                       );
// 'name refers to the function "name" without calling it: as a value in a body, as a matcher in a pattern
rule.set(expr_funcref, sequence(ignore("'"), match("ID")),                    compose(prune, toExpr("funcref"))      );
rule.set(expr_bool,   match("BOOL"),                                         compose(parseBool, toExpr("bool"))     );
rule.set(expr_number, match("NUMBER"),                                       compose(parseInt, toExpr("number"))    );
rule.set(expr_string, match("STRING"),                                       compose(parseString, toExpr("string")) );
rule.set(expr_basic,  choice(expr_bool, expr_number, expr_string, expr_funcref, expr_symbol, operator)                            );
rule.set(expr_list,   aggregate_expr("[", expr,"]"),                         compose(prune, toExpr("list"))         );
rule.set(expr_field,  sequence(match("ID"), ignore(":"), expr),              toField                                );
rule.set(expr_object, aggregate_expr("{", expr_field,"}"),                   compose(prune, toExpr("object"))       );
rule.set(expr,        choice(expr_basic, expr_list, expr_object)                                                    );

const aggregate_pattern = (open, body, close) => sequence(ignore(open), star(choice(pattern_repeat, body)), ignore(close))

// "name@pattern" binds the whole value matched by the pattern to "name"
const bindName = list => list.length == 2 ? Object.assign(list[1], {bind: list[0].data}) : list[0]

rule.set(pattern_placeholder,  match("_"),                                                                          () => ({type:"any"})             );
rule.set(pattern_basic,        choice(pattern_placeholder, expr_basic)                                                                               );
rule.set(pattern_name,         sequence(match("ID"), ignore("@")),                                                  compose(prune, toExpr("name"))   );
// "p..." matches all the remaining items (or fields) of a list (or object), each one matching p
rule.set(pattern_repeat,       sequence(pattern, ignore("...")),                                                    compose(prune, toExpr("repeat")) );
rule.set(pattern_list,         aggregate_pattern("[", pattern, "]"),                                                compose(prune, toExpr("list"))   );
rule.set(pattern_field,        sequence(choice(match("ID"), match("_")), optional(sequence(ignore(":"), pattern))), toField                          );
rule.set(pattern_object,       aggregate_pattern("{", pattern_field, "}"),                                          compose(prune, toExpr("object")) );
// "[a b -> c]" matches something callable (a list, a function or an operator) that takes a and b and leaves c
rule.set(pattern_effect,       sequence(ignore("["), star(choice(pattern_repeat, pattern)), ignore("->"), plus(pattern), ignore("]")),
                                                                                                                    ([inputs, outputs]) => ({type:"effect", inputs, outputs}) );
rule.set(pattern,              sequence(optional(pattern_name), choice(pattern_effect, pattern_list, pattern_object, pattern_basic)), bindName       );

// The function name is the last name before "=" or "->"
rule.set(function_pattern,     sequence(notAt(sequence(match("ID"), choice(ignore("="), ignore("->")))), pattern),     prune         );
// A body can be empty: "x drop = ;"
rule.set(function_body,        sequence(star(expr), ignore(";")),                                                      prune         );
rule.set(function_results,     sequence(ignore("->"), plus(pattern)),                                                  compose(prune, results => ({results})) );
rule.set(function_definition,  sequence(star(function_pattern), match("ID"), optional(function_results), ignore("="), function_body), toFunction );
rule.set(function_declaration, sequence(star(function_pattern), match("ID"), function_results, ignore(";")),          toDeclaration );

rule.set(program, sequence(plus(choice(function_definition, function_declaration)), ignore("END")), compose(prune, enhanceAst) );

const parse = program

module.exports = {
    expr,
    pattern,
    parse
}
