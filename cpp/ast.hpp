#pragma once

#include <memory>
#include <ostream>
#include <string>
#include <vector>

namespace fun {

enum class NodeKind {
    // Top level
    Program,      // kids: clauses and declarations
    Clause,       // head => body ;      a: head (Seq of items), b: body (Seq)
    Decl,         // head ;              a: head (Seq of items): a signature, a type, an alias, native code

    Seq,          // kids: a sequence (items, expressions or types)

    // Patterns (heads)
    Item,         // name:type=value     text: the name (or empty); a: type; b: value; params: generic parameters
    Repeat,       // p...                a: the repeated pattern (or type)

    // Literals and words, in patterns and bodies
    Name,         // a name or an operator: in a body, a variable or a call
    QName,        // 'name: a function, operator or accessor as a value
    Access,       // .x: reads the field x of the object on top
    Tag,          // #name
    Number,
    String,
    Bool,
    Any,          // _

    // Structures: patterns in heads, builders in bodies
    List,         // kids: items (patterns) or expressions (builder)
    Object,       // kids: items (patterns) or fields, spreads and expressions (builder)
    Field,        // key= code, in an object builder: text: the key; kids: the code

    // Bodies
    Spread,       // ... in a body; in an object builder, name... spreads an object: a: the name
    Func,         // {...} with clauses: kids: FClause
    FClause,      // patterns => body    a: patterns (Seq); b: body (Seq)
    Block,        // {...} without =>: code with no inputs; kids: the code
    Typed,        // :type=value in a body (a typed anonymous literal): a: type; b: value

    // Types
    TName,        // number, a, tree<t>  text: the name; kids: type arguments
    TList,        // [t...], [t u]       kids: types (Repeat for t...)
    TObject,      // (k:t ...)           kids: items
    TFunc,        // {ins => outs}       a: inputs (Seq); b: outputs (Seq)
    TGroup,       // <u t>               kids: types
    TUnion,       // t | u               kids: types
    TLiteral      // a literal used as a type: #red, 0, "x"   a: the literal
};

struct Node;
using NodePtr = std::unique_ptr<Node>;

struct Node {
    NodeKind kind;
    int line = 0, col = 0;
    std::string text;
    NodePtr a, b;
    std::vector<NodePtr> kids;
    NodePtr params;   // Item: generic parameters, as in tree<t>:type

    Node(NodeKind kind, int line, int col, std::string text = {})
        : kind(kind), line(line), col(col), text(std::move(text)) {}

    // Adds a kid and returns it, still owned by this node
    Node *add(NodePtr kid) {
        kids.push_back(std::move(kid));
        return kids.back().get();
    }
};

// Prints a node as an S-expression; a program prints one definition per line
void print(std::ostream &out, const Node *node);

}  // namespace fun
