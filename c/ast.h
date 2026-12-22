#ifndef FUN_AST_H
#define FUN_AST_H

#include <stdio.h>

enum NodeKind
{
    // Top level
    N_PROGRAM,      // kids: clauses and declarations
    N_CLAUSE,       // head => body ;      a: head (N_SEQ of items), b: body (N_SEQ)
    N_DECL,         // head ;              a: head (N_SEQ of items): a signature, a type, an alias, native code

    N_SEQ,          // kids: a sequence (items, expressions or types)

    // Patterns (heads)
    N_ITEM,         // name:type=value     text: the name (or NULL); a: type; b: value; params: generic parameters
    N_REPEAT,       // p...                a: the repeated pattern (or type)

    // Literals and words, in patterns and bodies
    N_NAME,         // a name or an operator: in a body, a variable or a call
    N_QNAME,        // 'name: a function, operator or accessor as a value
    N_ACCESS,       // .x: reads the field x of the object on top
    N_TAG,          // #name
    N_NUMBER,
    N_STRING,
    N_BOOL,
    N_ANY,          // _

    // Structures: patterns in heads, builders in bodies
    N_LIST,         // kids: items (patterns) or expressions (builder)
    N_OBJECT,       // kids: items (patterns) or fields and expressions (builder)
    N_FIELD,        // key= code, in an object builder: text: the key; kids: the code

    // Bodies
    N_SPREAD,       // ... in a body; in an object builder, name... spreads an object: a: the name
    N_FUNC,         // {...} with clauses: kids: N_FCLAUSE
    N_FCLAUSE,      // patterns => body    a: patterns (N_SEQ); b: body (N_SEQ)
    N_BLOCK,        // {...} without =>: code with no inputs; kids: the code
    N_TYPED,        // :type=value in a body (a typed anonymous literal): a: type; b: value
    N_BIND,         // -> p  or  -> <p q>: binds values from the stack, until the end of the body or bracket; kids: items

    // Types
    N_TNAME,        // number, a, tree<t>  text: the name; kids: type arguments
    N_TLIST,        // [t...], [t u]       kids: types (N_REPEAT for t...)
    N_TOBJECT,      // (k:t ...)           kids: items
    N_TFUNC,        // {ins => outs}       a: inputs (N_SEQ); b: outputs (N_SEQ)
    N_TGROUP,       // <u t>               kids: types
    N_TUNION,       // t | u               kids: types
    N_TLITERAL      // a literal used as a type: #red, 0, "x"   a: the literal
};
typedef enum NodeKind NodeKind;

struct Node
{
    NodeKind kind;
    char* text;
    int line;
    int col;
    struct Node* a;
    struct Node* b;
    struct Node** kids;
    int count;
    int cap;
    struct Node* params;   // N_ITEM: generic parameters, as in tree<t>:type
};
typedef struct Node Node;

Node* node_new(NodeKind kind, int line, int col);
Node* node_text(NodeKind kind, char const* start, int len, int line, int col);
void node_add(Node* parent, Node* kid);

// Prints a node as an S-expression, on one line
void node_print(FILE* out, Node const* node);

#endif
