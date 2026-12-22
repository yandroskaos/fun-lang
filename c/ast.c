#include <stdlib.h>
#include <string.h>
#include "ast.h"

// Nodes live until the program exits: a parser run is short, so nothing is freed.

Node* node_new(NodeKind kind, int line, int col)
{
    Node* n = calloc(1, sizeof(Node));
    n->kind = kind;
    n->line = line;
    n->col = col;
    return n;
}

Node* node_text(NodeKind kind, char const* start, int len, int line, int col)
{
    Node* n = node_new(kind, line, col);
    n->text = malloc((size_t)len + 1);
    memcpy(n->text, start, (size_t)len);
    n->text[len] = 0;
    return n;
}

void node_add(Node* parent, Node* kid)
{
    if (parent->count == parent->cap)
    {
        parent->cap = parent->cap ? parent->cap * 2 : 4;
        parent->kids = realloc(parent->kids, sizeof(Node*) * (size_t)parent->cap);
    }
    parent->kids[parent->count++] = kid;
}

static void print_kids(FILE* out, Node const* n)
{
    for (int i = 0; i < n->count; i++)
    {
        fputc(' ', out);
        node_print(out, n->kids[i]);
    }
}

static void print_list(FILE* out, char const* label, Node const* n)
{
    fprintf(out, "(%s", label);
    print_kids(out, n);
    fputc(')', out);
}

void node_print(FILE* out, Node const* n)
{
    if (!n)
    {
        fputs("nil", out);
        return;
    }
    switch (n->kind)
    {
        case N_PROGRAM:
            for (int i = 0; i < n->count; i++)
            {
                node_print(out, n->kids[i]);
                fputc('\n', out);
            }
            break;
        case N_CLAUSE:
            fputs("(clause ", out);
            node_print(out, n->a);
            fputs(" => ", out);
            node_print(out, n->b);
            fputc(')', out);
            break;
        case N_DECL:
            fputs("(decl ", out);
            node_print(out, n->a);
            fputc(')', out);
            break;
        case N_SEQ:
            fputc('[', out);
            for (int i = 0; i < n->count; i++)
            {
                if (i) fputc(' ', out);
                node_print(out, n->kids[i]);
            }
            fputc(']', out);
            break;
        case N_ITEM:
            fputs("(item", out);
            if (n->text) fprintf(out, " %s", n->text);
            if (n->params)
            {
                fputs(" <", out);
                print_kids(out, n->params);
                fputs(" >", out);
            }
            if (n->a)
            {
                fputs(" :", out);
                node_print(out, n->a);
            }
            if (n->b)
            {
                fputs(" =", out);
                node_print(out, n->b);
            }
            fputc(')', out);
            break;
        case N_REPEAT:
            fputs("(... ", out);
            node_print(out, n->a);
            fputc(')', out);
            break;
        case N_NAME:
        case N_QNAME:
        case N_ACCESS:
        case N_TAG:
        case N_NUMBER:
        case N_STRING:
        case N_BOOL:
            fputs(n->text, out);
            break;
        case N_ANY:
            fputc('_', out);
            break;
        case N_LIST: print_list(out, "list", n); break;
        case N_OBJECT: print_list(out, "object", n); break;
        case N_FIELD:
            fprintf(out, "(%s=", n->text);
            print_kids(out, n);
            fputc(')', out);
            break;
        case N_SPREAD:
            if (n->a)
            {
                fputs("(spread ", out);
                node_print(out, n->a);
                fputc(')', out);
            }
            else fputs("...", out);
            break;
        case N_FUNC: print_list(out, "func", n); break;
        case N_FCLAUSE:
            fputs("(", out);
            node_print(out, n->a);
            fputs(" => ", out);
            node_print(out, n->b);
            fputc(')', out);
            break;
        case N_BLOCK: print_list(out, "block", n); break;
        case N_BIND: print_list(out, "->", n); break;
        case N_TYPED:
            fputs("(typed :", out);
            node_print(out, n->a);
            fputs(" =", out);
            node_print(out, n->b);
            fputc(')', out);
            break;
        case N_TNAME:
            fputs(n->text, out);
            if (n->count)
            {
                fputc('<', out);
                print_kids(out, n);
                fputs(" >", out);
            }
            break;
        case N_TLIST: print_list(out, "tlist", n); break;
        case N_TOBJECT: print_list(out, "tobject", n); break;
        case N_TFUNC:
            fputs("(tfunc ", out);
            node_print(out, n->a);
            fputs(" => ", out);
            node_print(out, n->b);
            fputc(')', out);
            break;
        case N_TGROUP: print_list(out, "group", n); break;
        case N_TUNION: print_list(out, "union", n); break;
        case N_TLITERAL: node_print(out, n->a); break;
    }
}
