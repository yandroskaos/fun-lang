#include "ast.hpp"

namespace fun {

namespace {

void print_kids(std::ostream &out, const Node &n) {
    for (const auto &kid : n.kids) {
        out << ' ';
        print(out, kid.get());
    }
}

void print_list(std::ostream &out, const char *label, const Node &n) {
    out << '(' << label;
    print_kids(out, n);
    out << ')';
}

void print_arrow(std::ostream &out, const char *label, const Node &n) {
    out << '(' << label;
    print(out, n.a.get());
    out << " => ";
    print(out, n.b.get());
    out << ')';
}

}  // namespace

void print(std::ostream &out, const Node *node) {
    if (!node) {
        out << "nil";
        return;
    }
    const Node &n = *node;
    switch (n.kind) {
        case NodeKind::Program:
            for (const auto &kid : n.kids) {
                print(out, kid.get());
                out << '\n';
            }
            break;
        case NodeKind::Clause:
            print_arrow(out, "clause ", n);
            break;
        case NodeKind::Decl:
            out << "(decl ";
            print(out, n.a.get());
            out << ')';
            break;
        case NodeKind::Seq:
            out << '[';
            for (std::size_t i = 0; i < n.kids.size(); i++) {
                if (i) out << ' ';
                print(out, n.kids[i].get());
            }
            out << ']';
            break;
        case NodeKind::Item:
            out << "(item";
            if (!n.text.empty()) out << ' ' << n.text;
            if (n.params) {
                out << " <";
                print_kids(out, *n.params);
                out << " >";
            }
            if (n.a) {
                out << " :";
                print(out, n.a.get());
            }
            if (n.b) {
                out << " =";
                print(out, n.b.get());
            }
            out << ')';
            break;
        case NodeKind::Repeat:
            out << "(... ";
            print(out, n.a.get());
            out << ')';
            break;
        case NodeKind::Name:
        case NodeKind::QName:
        case NodeKind::Access:
        case NodeKind::Tag:
        case NodeKind::Number:
        case NodeKind::String:
        case NodeKind::Bool:
            out << n.text;
            break;
        case NodeKind::Any:
            out << '_';
            break;
        case NodeKind::List: print_list(out, "list", n); break;
        case NodeKind::Object: print_list(out, "object", n); break;
        case NodeKind::Field:
            out << '(' << n.text << '=';
            print_kids(out, n);
            out << ')';
            break;
        case NodeKind::Spread:
            if (n.a) {
                out << "(spread ";
                print(out, n.a.get());
                out << ')';
            } else {
                out << "...";
            }
            break;
        case NodeKind::Func: print_list(out, "func", n); break;
        case NodeKind::FClause: print_arrow(out, "", n); break;
        case NodeKind::Block: print_list(out, "block", n); break;
        case NodeKind::Typed:
            out << "(typed :";
            print(out, n.a.get());
            out << " =";
            print(out, n.b.get());
            out << ')';
            break;
        case NodeKind::TName:
            out << n.text;
            if (!n.kids.empty()) {
                out << '<';
                print_kids(out, n);
                out << " >";
            }
            break;
        case NodeKind::TList: print_list(out, "tlist", n); break;
        case NodeKind::TObject: print_list(out, "tobject", n); break;
        case NodeKind::TFunc: print_arrow(out, "tfunc ", n); break;
        case NodeKind::TGroup: print_list(out, "group", n); break;
        case NodeKind::TUnion: print_list(out, "union", n); break;
        case NodeKind::TLiteral: print(out, n.a.get()); break;
    }
}

}  // namespace fun
