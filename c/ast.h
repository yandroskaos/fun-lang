#ifndef FUN_AST_H
#define FUN_AST_H

#include <stdio.h>

// The syntax tree of the redesigned fun. One Node type for everything: a kind, an optional text (a name, a
// literal as written), and up to two named children (first, second) plus a list (children). The comments
// below say which of them each kind uses.

enum NodeKind
{
    // Top level
    NODE_PROGRAM,          // children: clauses and declarations
    NODE_CLAUSE,           // head => body ;      first: head (NODE_SEQUENCE of items), second: body (NODE_SEQUENCE)
    NODE_DECLARATION,      // head ;              first: head (NODE_SEQUENCE of items): a signature, a type, an alias, native code

    NODE_SEQUENCE,         // children: a sequence (items, expressions or types)

    // Patterns (heads)
    NODE_ITEM,             // name:type=value     text: the name (or NULL); first: type; second: value; parameters: generic parameters
    NODE_REPEAT,           // p...                first: the repeated pattern (or type)

    // Literals and words, in patterns and bodies
    NODE_NAME,             // a name or an operator: in a body, a variable or a call
    NODE_QUOTED_NAME,      // 'name: a function, operator or accessor as a value
    NODE_ACCESS,           // .x: reads the field x of the object on top
    NODE_TAG,              // #name
    NODE_NUMBER,
    NODE_STRING,
    NODE_BOOLEAN,
    NODE_ANY,              // _

    // Structures: patterns in heads, builders in bodies
    NODE_LIST,             // children: items (patterns) or expressions (builder)
    NODE_OBJECT,           // children: items (patterns) or fields and expressions (builder)
    NODE_FIELD,            // key= code, in an object builder: text: the key; children: the code

    // Bodies
    NODE_SPREAD,           // ... in a body; in an object builder, name... spreads an object: first: the name
    NODE_FUNCTION,         // {...} with clauses: children: NODE_FUNCTION_CLAUSE
    NODE_FUNCTION_CLAUSE,  // patterns => body    first: patterns (NODE_SEQUENCE); second: body (NODE_SEQUENCE)
    NODE_BLOCK,            // {...} without =>: code with no inputs; children: the code
    NODE_TYPED,            // :type=value in a body (a typed anonymous literal): first: type; second: value
    NODE_BIND,             // -> p  or  -> <p q>: binds values from the stack, until the end of the body or bracket; children: items

    // Types
    NODE_TYPE_NAME,        // number, a, tree<t>  text: the name; children: type arguments
    NODE_TYPE_LIST,        // [t...], [t u]       children: types (NODE_REPEAT for t...)
    NODE_TYPE_OBJECT,      // (k:t ...)           children: items
    NODE_TYPE_FUNCTION,    // {ins => outs}       first: inputs (NODE_SEQUENCE); second: outputs (NODE_SEQUENCE)
    NODE_TYPE_GROUP,       // <u t>               children: types
    NODE_TYPE_UNION,       // t | u               children: types
    NODE_TYPE_LITERAL      // a literal used as a type: #red, 0, "x"   first: the literal
};
typedef enum NodeKind NodeKind;

struct Node
{
    NodeKind kind;
    char* text;               // a name, a key, or a literal as written; NULL when the kind has none
    int line;
    int column;
    struct Node* first;
    struct Node* second;
    struct Node** children;
    int count;                // children in use
    int capacity;             // children allocated
    struct Node* parameters;  // NODE_ITEM: generic parameters, as in tree<t>:type
};
typedef struct Node Node;

// Nodes are never freed: they live as long as the program that was parsed
Node* node_new(NodeKind const kind, int const line, int const column);
Node* node_text(NodeKind const kind, char const* const start, int const length, int const line, int const column);
void node_add(Node* const parent, Node* const child);
// Prints a node as an S-expression, on one line
void node_print(FILE* const out, Node const* const node);
#endif
