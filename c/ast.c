// The syntax tree: building nodes, and printing them as S-expressions (what fun-parse shows, and what the
// parser tests in tests/*.out compare against).

#include <stdlib.h>
#include <string.h>
#include "ast.h"

// Nodes live until the program exits: a parser run is short, so nothing is freed.

// An empty node of a kind, at a position in the source; its other fields start empty
Node* node_new(NodeKind const kind, int const line, int const column)
{
    Node* node = malloc(sizeof(Node));
    *node = (Node){.kind = kind, .line = line, .column = column};
    return node;
}

// A node with a copy of a token's text, made into a C string
Node* node_text(NodeKind const kind, char const* const start, int const length, int const line, int const column)
{
    Node* node = node_new(kind, line, column);
    node->text = malloc((size_t)length + 1);
    memcpy(node->text, start, (size_t)length);
    node->text[length] = 0;
    return node;
}

// Appends a child, doubling the room when it's full
void node_add(Node* const parent, Node* const child)
{
    if (parent->count == parent->capacity)
    {
        parent->capacity = parent->capacity ? parent->capacity * 2 : 4;
        parent->children = realloc(parent->children, sizeof(Node*) * (size_t)parent->capacity);
    }
    parent->children[parent->count++] = child;
}

// The children, each after a space
static void print_children(FILE* const out, Node const* const node)
{
    for (int i = 0; i < node->count; i++)
    {
        fputc(' ', out);
        node_print(out, node->children[i]);
    }
}

// (label child child ...)
static void print_list(FILE* const out, char const* const label, Node const* const node)
{
    fprintf(out, "(%s", label);
    print_children(out, node);
    fputc(')', out);
}

void node_print(FILE* const out, Node const* const node)
{
    if (!node)
    {
        fputs("nil", out);
        return;
    }
    switch (node->kind)
    {
        case NODE_PROGRAM:
            for (int i = 0; i < node->count; i++)
            {
                node_print(out, node->children[i]);
                fputc('\n', out);
            }
            break;
        case NODE_CLAUSE:
            fputs("(clause ", out);
            node_print(out, node->first);
            fputs(" => ", out);
            node_print(out, node->second);
            fputc(')', out);
            break;
        case NODE_DECLARATION:
            fputs("(decl ", out);
            node_print(out, node->first);
            fputc(')', out);
            break;
        case NODE_SEQUENCE:
            fputc('[', out);
            for (int i = 0; i < node->count; i++)
            {
                if (i)
                    fputc(' ', out);
                node_print(out, node->children[i]);
            }
            fputc(']', out);
            break;
        case NODE_ITEM:
            fputs("(item", out);
            if (node->text)
                fprintf(out, " %s", node->text);
            if (node->parameters)
            {
                fputs(" <", out);
                print_children(out, node->parameters);
                fputs(" >", out);
            }
            if (node->first)
            {
                fputs(" :", out);
                node_print(out, node->first);
            }
            if (node->second)
            {
                fputs(" =", out);
                node_print(out, node->second);
            }
            fputc(')', out);
            break;
        case NODE_REPEAT:
            fputs("(... ", out);
            node_print(out, node->first);
            fputc(')', out);
            break;
        case NODE_NAME:
        case NODE_QUOTED_NAME:
        case NODE_ACCESS:
        case NODE_TAG:
        case NODE_NUMBER:
        case NODE_STRING:
        case NODE_BOOLEAN:
            fputs(node->text, out);
            break;
        case NODE_ANY:
            fputc('_', out);
            break;
        case NODE_LIST: print_list(out, "list", node); break;
        case NODE_OBJECT: print_list(out, "object", node); break;
        case NODE_FIELD:
            fprintf(out, "(%s=", node->text);
            print_children(out, node);
            fputc(')', out);
            break;
        case NODE_SPREAD:
            if (node->first)
            {
                fputs("(spread ", out);
                node_print(out, node->first);
                fputc(')', out);
            }
            else
                fputs("...", out);
            break;
        case NODE_FUNCTION: print_list(out, "func", node); break;
        case NODE_FUNCTION_CLAUSE:
            fputs("(", out);
            node_print(out, node->first);
            fputs(" => ", out);
            node_print(out, node->second);
            fputc(')', out);
            break;
        case NODE_BLOCK: print_list(out, "block", node); break;
        case NODE_BIND: print_list(out, "->", node); break;
        case NODE_TYPED:
            fputs("(typed :", out);
            node_print(out, node->first);
            fputs(" =", out);
            node_print(out, node->second);
            fputc(')', out);
            break;
        case NODE_TYPE_NAME:
            fputs(node->text, out);
            if (node->count)
            {
                fputc('<', out);
                print_children(out, node);
                fputs(" >", out);
            }
            break;
        case NODE_TYPE_LIST: print_list(out, "tlist", node); break;
        case NODE_TYPE_OBJECT: print_list(out, "tobject", node); break;
        case NODE_TYPE_FUNCTION:
            fputs("(tfunc ", out);
            node_print(out, node->first);
            fputs(" => ", out);
            node_print(out, node->second);
            fputc(')', out);
            break;
        case NODE_TYPE_GROUP: print_list(out, "group", node); break;
        case NODE_TYPE_UNION: print_list(out, "union", node); break;
        case NODE_TYPE_LITERAL: node_print(out, node->first); break;
    }
}
