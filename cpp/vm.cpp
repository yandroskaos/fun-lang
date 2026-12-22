// A VM for the redesigned fun: a port of js/vm.js, which it must match output for output.
//
// Loading: every definition joins its verb: clauses (head => body ;), literals ('f = {...} ;),
// native clauses ('f : {...} = (#native lib= name=) ;) and aliases (name:type = T ;).
// Signatures and result types are promises checked before running, so the VM skips them;
// types in input patterns are matchers, and the VM checks them.
//
// Running: each body is compiled to a flat list of instructions. Frames hold (code, ip, env), and a call that is
// the last instruction of its frame replaces it, so every tail call runs in constant space. Builders mark the
// stack height ("the floor"): taking a value from below it is an error.
//
// Memory: a value is a kind and a payload, copied as plain bytes. Strings, lists, objects, functions and environments
// live in a heap collected by mark and sweep. Collection only happens between instructions, where everything alive
// is reachable from the stack, the frames, the builders and the Env being bound into: nothing in a C++ local
// can be missed. Top-level verbs and the literals in the code are permanent: never collected.
//
// A call's Env is the exception: only a closure can hold an Env, so one no closure captured is freed as soon as its
// frame ends, still warm in the cache. A captured Env joins the heap. An Env's parent is a closure's Env, so it
// joined the heap when that closure was made.

#include "vm.hpp"

#include <algorithm>
#include <array>
#include <cstdint>
#include <charconv>
#include <cmath>
#include <format>
#include <functional>
#include <iostream>
#include <memory>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

#include "parser.hpp"

namespace fun {

namespace {

const char *const PRELUDE =
#include "prelude.inc"
    ;

// ---------------------------------------------------------------------------
// Values: numbers, booleans, tags, strings, lists, objects and functions
// ---------------------------------------------------------------------------

struct Tag {
    std::string name;
};

const Tag *tag(const std::string &name) {
    static std::unordered_map<std::string, std::unique_ptr<Tag>> tags;
    auto &t = tags[name];
    if (!t) t = std::make_unique<Tag>(Tag{name});
    return t.get();
}

// ---------------------------------------------------------------------------
// The heap: strings, lists, objects, functions and environments are GcObjs, collected by mark and sweep
// ---------------------------------------------------------------------------

struct GcObj {
    GcObj *gc_next = nullptr;
    bool marked = false;
    bool permanent = false;      // never collected, and holds nothing collectable
    bool listed = true;          // in the heap's list; an Env no closure captured isn't
    virtual ~GcObj() = default;
    virtual void trace(std::vector<GcObj *> &work) const = 0;   // pushes the objects this one holds
};

// operator new and delete with a free list per type: objects are made and dropped all the time
template <typename T>
struct Pooled {
    static void *&free_list() {
        static void *head = nullptr;
        return head;
    }
    static void *operator new(std::size_t size) {
        void *&head = free_list();
        if (head && size == sizeof(T)) {
            void *p = head;
            head = *static_cast<void **>(p);
            return p;
        }
        return ::operator new(std::max(size, sizeof(void *)));
    }
    static void operator delete(void *p, std::size_t size) {
        if (size != sizeof(T)) {
            ::operator delete(p);
            return;
        }
        void *&head = free_list();
        *static_cast<void **>(p) = head;
        head = p;
    }
};

#ifndef GC_MINIMUM
#define GC_MINIMUM 100000   // objects made before the first collection; a stress build sets it low
#endif

class Heap {
public:
    template <typename T, typename... Args>
    T *make(Args &&...args) {
        T *o = new T(std::forward<Args>(args)...);
        o->gc_next = all_;
        all_ = o;
        since_++;
        return o;
    }

    template <typename T, typename... Args>
    T *make_permanent(Args &&...args) {
        T *o = new T(std::forward<Args>(args)...);
        o->permanent = true;
        return o;
    }

    // An object made outside the heap, which now joins it
    void adopt(GcObj *o) {
        o->listed = true;
        o->gc_next = all_;
        all_ = o;
        since_++;
    }

    bool should_collect() const { return since_ >= threshold_; }

    // Marks everything reachable from the roots in work, then frees the rest
    void collect(std::vector<GcObj *> &work) {
        while (!work.empty()) {
            GcObj *o = work.back();
            work.pop_back();
            if (!o || o->marked || o->permanent) continue;
            if (!o->listed) {            // a frame's Env: reached only from the roots, so no cycle comes back to it
                o->trace(work);
                continue;
            }
            o->marked = true;
            o->trace(work);
        }
        std::size_t live = 0;
        GcObj **link = &all_;
        while (GcObj *o = *link) {
            if (o->marked) {
                o->marked = false;
                live++;
                link = &o->gc_next;
            } else {
                *link = o->gc_next;
                delete o;
            }
        }
        since_ = 0;
        threshold_ = std::max<std::size_t>(GC_MINIMUM, live);   // the next collection, once the heap has doubled
    }

private:
    GcObj *all_ = nullptr;
    std::size_t since_ = 0, threshold_ = GC_MINIMUM;
};

Heap &heap() {
    static Heap h;
    return h;
}

struct Str;
struct List;
struct Obj;
struct Fn;

// A value: a kind and a payload, copied as plain bytes
struct Value {
    enum Kind : std::uint8_t { Num, Bool, TagK, StrK, ListK, ObjK, FnK };
    Kind kind = Num;
    union {
        double d;
        bool b;
        const Tag *t;
        Str *s;
        List *l;
        Obj *o;
        Fn *f;
    };

    Value() : d(0) {}
    Value(double x) : kind(Num), d(x) {}
    Value(bool x) : kind(Bool), b(x) {}
    Value(const Tag *x) : kind(TagK), t(x) {}
    Value(Str *x) : kind(StrK), s(x) {}
    Value(List *x) : kind(ListK), l(x) {}
    Value(Obj *x) : kind(ObjK), o(x) {}
    Value(Fn *x) : kind(FnK), f(x) {}
    static Value str(std::string text);
    static Value list(std::vector<Value> items);

    const double *num() const { return kind == Num ? &d : nullptr; }
    const bool *boolean() const { return kind == Bool ? &b : nullptr; }
    const Tag *tagp() const { return kind == TagK ? t : nullptr; }
    const std::string *string() const;
    const List *listp() const { return kind == ListK ? l : nullptr; }
    const Obj *obj() const { return kind == ObjK ? o : nullptr; }
    Fn *fn() const { return kind == FnK ? f : nullptr; }
    GcObj *heap_object() const;
};

void trace_value(const Value &v, std::vector<GcObj *> &work) {
    if (GcObj *o = v.heap_object()) work.push_back(o);
}

struct Str : GcObj, Pooled<Str> {
    std::string text;
    explicit Str(std::string t) : text(std::move(t)) {}
    void trace(std::vector<GcObj *> &) const override {}
};

// A list: its own items, or a view of another list's. Taking the rest of a list ([x xs...]) makes a view,
// without copying the items.
struct List : GcObj, Pooled<List> {
    const List *base;                // the list that owns the items: this one, or the one this is a view of
    std::vector<Value> items;        // only in a list that owns its items
    std::uint32_t begin_ = 0, end_ = 0;

    explicit List(std::vector<Value> v)
        : base(this), items(std::move(v)), end_(static_cast<std::uint32_t>(items.size())) {}
    List(const List *b, std::uint32_t from, std::uint32_t to) : base(b), begin_(from), end_(to) {}

    std::size_t size() const { return end_ - begin_; }
    const Value &operator[](std::size_t i) const { return base->items[begin_ + i]; }
    const Value *begin() const { return base->items.data() + begin_; }
    const Value *end() const { return base->items.data() + end_; }
    List *slice(std::size_t from, std::size_t to) const {
        return heap().make<List>(base, begin_ + static_cast<std::uint32_t>(from), begin_ + static_cast<std::uint32_t>(to));
    }
    bool same(const List &o) const { return this == &o || (base == o.base && begin_ == o.begin_ && end_ == o.end_); }
    void trace(std::vector<GcObj *> &work) const override {
        if (base != this) work.push_back(const_cast<List *>(base));
        else
            for (const auto &v : items) trace_value(v, work);
    }
};

using Fields = std::vector<std::pair<std::string, Value>>;   // in key order

void set_field(Fields &fields, const std::string &key, const Value &v) {
    for (auto &[k, x] : fields) {
        if (k == key) {
            x = v;
            return;
        }
    }
    fields.emplace_back(key, v);
}

struct Obj : GcObj, Pooled<Obj> {
    const Tag *tag = nullptr;
    Fields fields;

    const Value *find(const std::string &key) const {
        for (const auto &[k, v] : fields)
            if (k == key) return &v;
        return nullptr;
    }
    void trace(std::vector<GcObj *> &work) const override {
        for (const auto &[k, v] : fields) trace_value(v, work);
    }
};

Value Value::str(std::string text) { return Value(heap().make<Str>(std::move(text))); }
Value Value::list(std::vector<Value> items) { return Value(heap().make<List>(std::move(items))); }
const std::string *Value::string() const { return kind == StrK ? &s->text : nullptr; }

// A string in the code: permanent, like the code
Value permanent_str(std::string text) { return Value(heap().make_permanent<Str>(std::move(text))); }

class VM;
struct Clause;
struct Clauses;
struct Env;

struct Native {
    std::size_t arity;
    std::function<std::optional<Value>(const Value *, VM &)> impl;   // inputs in place on the stack; at most one result
};

// A function: a set of clauses, with the environment a literal closes over (null for top-level verbs)
struct Fn : GcObj, Pooled<Fn> {
    std::string name;
    std::shared_ptr<Clauses> owned;      // a top-level verb's own clauses
    Clauses *clauses = nullptr;          // owned, or a literal's, which live in the compiled code
    Env *env = nullptr;
    bool literal = false;                // a function literal binds rec
    std::optional<Native> native;        // the native clause, tried when no clause in Fun matches
    bool apply = false;                  // '.
    void trace(std::vector<GcObj *> &work) const override;
};

struct NoMatch {};

bool equal(const Value &a, const Value &b) {
    if (a.kind != b.kind) return false;
    if (auto x = a.num()) return *x == *b.num();
    if (auto x = a.boolean()) return *x == *b.boolean();
    if (auto x = a.tagp()) return x == b.tagp();
    if (auto x = a.string()) return *x == *b.string();
    if (auto x = a.listp()) {
        const List &y = *b.listp();
        if (x->same(y)) return true;
        if (x->size() != y.size()) return false;
        for (std::size_t i = 0; i < x->size(); i++)
            if (!equal((*x)[i], y[i])) return false;
        return true;
    }
    if (auto x = a.obj()) {
        const Obj &y = *b.obj();
        if (x->tag != y.tag || x->fields.size() != y.fields.size()) return false;
        for (const auto &[k, v] : x->fields) {
            const Value *w = y.find(k);
            if (!w || !equal(v, *w)) return false;
        }
        return true;
    }
    return a.fn() == b.fn();
}

// As JavaScript prints numbers: 120, 3.14159, 0.30000000000000004, 100000000000000000000, 1e+21, 0.00001, 1e-7
std::string format_number(double d) {
    if (std::isnan(d)) return "NaN";
    if (std::isinf(d)) return d > 0 ? "Infinity" : "-Infinity";
    if (d == 0) return "0";
    // The fewest digits that read back as the same number, as d.ddde±x
    char buf[64];
    auto end = std::to_chars(buf, buf + sizeof buf, std::fabs(d), std::chars_format::scientific).ptr;
    std::string_view sci(buf, static_cast<std::size_t>(end - buf));
    std::size_t e_at = sci.find('e');
    std::string digits;
    for (char c : sci.substr(0, e_at))
        if (c != '.') digits += c;
    int n = std::stoi(std::string(sci.substr(e_at + 1))) + 1;   // where the decimal point goes, counted in digits
    int k = static_cast<int>(digits.size());
    std::string out = d < 0 ? "-" : "";
    if (k <= n && n <= 21) {
        out += digits + std::string(static_cast<std::size_t>(n - k), '0');
    } else if (0 < n && n <= 21) {
        out += digits.substr(0, static_cast<std::size_t>(n)) + "." + digits.substr(static_cast<std::size_t>(n));
    } else if (-6 < n && n <= 0) {
        out += "0." + std::string(static_cast<std::size_t>(-n), '0') + digits;
    } else {
        out += digits.substr(0, 1);
        if (k > 1) out += "." + digits.substr(1);
        out += std::format("e{}{}", n - 1 >= 0 ? '+' : '-', std::abs(n - 1));
    }
    return out;
}

std::string quote(const std::string &s) {
    std::string out = "\"";
    for (char c : s) {
        if (c == '"' || c == '\\') out += '\\';
        out += c;
    }
    return out + "\"";
}

std::string format(const Value &v, bool top = true) {
    if (auto s = v.string()) return top ? *s : quote(*s);
    if (auto d = v.num()) return format_number(*d);
    if (auto b = v.boolean()) return *b ? "true" : "false";
    if (auto t = v.tagp()) return t->name;
    if (auto l = v.listp()) {
        std::string out = "[";
        for (std::size_t i = 0; i < l->size(); i++) {
            if (i) out += ' ';
            out += format((*l)[i], false);
        }
        return out + "]";
    }
    if (auto o = v.obj()) {
        std::vector<std::string> parts;
        if (o->tag) parts.push_back(o->tag->name);
        for (const auto &[k, x] : o->fields) parts.push_back(k + "=" + format(x, false));
        std::string out = "(";
        for (std::size_t i = 0; i < parts.size(); i++) {
            if (i) out += ' ';
            out += parts[i];
        }
        return out + ")";
    }
    auto f = v.fn();
    return f->name.empty() ? "{...}" : "'" + f->name;
}

// ---------------------------------------------------------------------------
// Natives: the C++ side of the prelude's (#native lib= name=) clauses
// ---------------------------------------------------------------------------

using Impl = std::function<std::optional<Value>(const Value *, VM &)>;

template <typename F>
Impl numbers(F f) {
    return [f](const Value *a, VM &) -> std::optional<Value> {
        if (!a[0].num() || !a[1].num()) throw NoMatch{};
        return {Value(f(*a[0].num(), *a[1].num()))};
    };
}

template <typename F>
Impl ordered(F f) {
    return [f](const Value *a, VM &) -> std::optional<Value> {
        if (a[0].num() && a[1].num()) return {Value(f(*a[0].num(), *a[1].num()))};
        if (a[0].string() && a[1].string()) return {Value(f(*a[0].string(), *a[1].string()))};
        throw NoMatch{};
    };
}

// "12", " -3.5 ": a number; anything else isn't
std::optional<double> parse_number(const std::string &s) {
    std::size_t i = 0, n = s.size();
    auto space = [&] { while (i < n && std::isspace(static_cast<unsigned char>(s[i]))) i++; };
    auto digits = [&] {
        std::size_t start = i;
        while (i < n && std::isdigit(static_cast<unsigned char>(s[i]))) i++;
        return i > start;
    };
    space();
    std::size_t start = i;
    if (i < n && s[i] == '-') i++;
    if (!digits()) return std::nullopt;
    if (i < n && s[i] == '.') {
        i++;
        if (!digits()) return std::nullopt;
    }
    std::size_t end = i;
    space();
    if (i != n) return std::nullopt;
    return std::stod(s.substr(start, end - start));
}

const std::unordered_map<std::string, Impl> &natives();

// ---------------------------------------------------------------------------
// Environments: names bound by patterns, each a noun (pushes) or a verb (calls)
// ---------------------------------------------------------------------------

// Names are interned, so comparing two names compares pointers
const std::string *intern(const std::string &name) {
    static std::unordered_map<std::string, std::unique_ptr<std::string>> names;
    auto &p = names[name];
    if (!p) p = std::make_unique<std::string>(name);
    return p.get();
}

struct Binding {
    const std::string *name = nullptr;     // interned
    Value value;
    bool verb = false;
};

// The bindings of one clause: a small vector, inline up to six, so most calls allocate only their Env
class Vars {
public:
    static constexpr std::size_t INLINE = 6;

    void clear() {
        count_ = 0;
        extra_.clear();
    }
    void push(Binding b) {
        if (count_ < INLINE) small_[count_] = std::move(b);
        else extra_.push_back(std::move(b));
        count_++;
    }
    template <typename F>
    void for_each(F f) const {
        for (std::size_t i = 0; i < std::min(count_, INLINE); i++) f(small_[i]);
        for (const auto &b : extra_) f(b);
    }
    const Binding *find(const std::string *name) const {
        for (std::size_t i = 0; i < std::min(count_, INLINE); i++)
            if (small_[i].name == name) return &small_[i];
        for (const auto &b : extra_)
            if (b.name == name) return &b;
        return nullptr;
    }

private:
    std::array<Binding, INLINE> small_{};
    std::vector<Binding> extra_;
    std::size_t count_ = 0;
};

struct Env : GcObj, Pooled<Env> {
    Vars vars;
    Env *parent = nullptr;

    Env() { listed = false; }

    const Binding *lookup(const std::string *name) const {
        for (const Env *e = this; e; e = e->parent)
            if (const Binding *b = e->vars.find(name)) return b;
        return nullptr;
    }
    void trace(std::vector<GcObj *> &work) const override {
        vars.for_each([&](const Binding &b) { trace_value(b.value, work); });
        if (parent) work.push_back(parent);
    }
};

void Fn::trace(std::vector<GcObj *> &work) const {
    if (env) work.push_back(env);
}

GcObj *Value::heap_object() const {
    switch (kind) {
        case StrK: return s;
        case ListK: return l;
        case ObjK: return o;
        case FnK: return f;
        default: return nullptr;
    }
}

const std::string *const REC = intern("rec");

// ---------------------------------------------------------------------------
// Patterns and instructions
// ---------------------------------------------------------------------------

struct Sub;

// bind: the name it binds (empty for _); verb: bound with ' (only matches functions);
// type: a type node to match; sub: a literal, a structure or another name
struct Pattern {
    const std::string *bind = nullptr;   // interned
    bool verb = false;
    const Node *type = nullptr;
    std::shared_ptr<Sub> sub;
};

struct Sub {
    enum Kind { Lit, Alias, List, Object } kind;
    Value lit;
    const std::string *alias = nullptr;
    std::vector<Pattern> before, after;          // lists
    Pattern rest;                                // lists and objects
    bool has_rest = false;
    const Tag *tag = nullptr;                    // objects
    std::vector<std::pair<std::string, Pattern>> fields;
};

enum class Op { Push, Word, QName, Apply, Access, Spread, Mark, List, ObjBegin, ObjSpread, ObjTag, Field, ObjEnd, Closure };

struct Pos {
    int line = 1, col = 1;
};

struct Ins {
    Op op;
    Pos at;
    Value value;                                     // Push
    std::string name;                                // Word, QName, Access, Field
    const std::string *sym = nullptr;                // Word, QName: the interned name
    std::shared_ptr<Clauses> clauses;    // Closure
    mutable Fn *global = nullptr;                    // Word: the global verb, once looked up
    mutable signed char captures = -1;               // Closure: whether it needs the Env, once worked out
};

struct Clause {
    std::size_t index = 0;       // its place among its function's clauses
    mutable std::vector<signed char> order;   // cached comparisons with the other clauses, by index
    std::size_t arity = 0;
    std::vector<Pattern> patterns;
    int eq_count = 0;            // repeated names: each repetition is an equality, more specific
    std::vector<const std::string *> bound;   // the names its patterns bind, interned
    std::vector<Ins> code;
    Pos at;
};

// Clauses indexed by their literals. For a function whose clauses all take the same number of inputs, the index
// picks the input where most clauses have a literal, and groups the clauses by it. Each group keeps, in their
// original order, the clauses with that literal and those with no literal there; a value with no group tries those.
struct ClauseIndex {
    std::size_t arity = 0, position = 0;
    std::vector<std::pair<Value, std::vector<const Clause *>>> buckets;
    std::vector<const Clause *> generic;
};

struct Clauses : std::vector<Clause> {
    std::vector<const std::string *> free;        // a literal's: the names it uses and doesn't bind, rec aside
    mutable bool indexed = false;                 // the index was worked out (it may not be worth having)
    mutable std::optional<ClauseIndex> index;

    void invalidate() {
        indexed = false;
        index.reset();
    }
};

[[noreturn]] void fail(const Node *n, const std::string &message) {
    throw FunError(std::format("line {}, column {}: {}", n->line, n->col, message));
}

// Literals in the code are permanent; one made while running (a literal type being matched) is collectable
std::optional<Value> literal_value(const Node *n, bool permanent = true) {
    switch (n->kind) {
        case NodeKind::Number: return Value(std::stod(n->text));
        case NodeKind::String: {
            std::string text = n->text.substr(1, n->text.size() - 2);
            return permanent ? permanent_str(std::move(text)) : Value::str(std::move(text));
        }
        case NodeKind::Bool: return Value(n->text == "true");
        case NodeKind::Tag: return Value(tag(n->text));
        default: return std::nullopt;
    }
}

// ---------------------------------------------------------------------------
// Compiling patterns
// ---------------------------------------------------------------------------

std::shared_ptr<Sub> compile_sub(const Node *v, std::vector<std::string> &names);

Pattern compile_pattern(const Node *item, std::vector<std::string> &names) {
    Pattern p;
    p.type = item->a.get();
    if (!item->text.empty()) {
        if (item->text[0] == '\'') {
            p.bind = intern(item->text.substr(1));
            p.verb = true;
        } else if (item->text != "_") {
            p.bind = intern(item->text);
        }
    }
    if (item->b) p.sub = compile_sub(item->b.get(), names);
    if (p.bind) names.push_back(*p.bind);
    return p;
}

std::shared_ptr<Sub> compile_sub(const Node *v, std::vector<std::string> &names) {
    if (auto lit = literal_value(v)) {
        auto s = std::make_shared<Sub>();
        s->kind = Sub::Lit;
        s->lit = *lit;
        return s;
    }
    switch (v->kind) {
        case NodeKind::Any:
            return nullptr;
        case NodeKind::Name: {               // =name: binds the same value under another name
            names.push_back(v->text);
            auto s = std::make_shared<Sub>();
            s->kind = Sub::Alias;
            s->alias = intern(v->text);
            return s;
        }
        case NodeKind::List: {
            auto s = std::make_shared<Sub>();
            s->kind = Sub::List;
            for (const auto &kid : v->kids) {
                if (kid->kind == NodeKind::Repeat) {
                    if (s->has_rest) fail(kid.get(), "a list pattern can have only one ...");
                    s->has_rest = true;
                    s->rest = compile_pattern(kid->a.get(), names);
                } else {
                    (s->has_rest ? s->after : s->before).push_back(compile_pattern(kid.get(), names));
                }
            }
            return s;
        }
        case NodeKind::Object: {
            auto s = std::make_shared<Sub>();
            s->kind = Sub::Object;
            for (const auto &kid : v->kids) {
                if (kid->kind == NodeKind::Repeat) {
                    if (s->has_rest) fail(kid.get(), "an object pattern can have only one ...");
                    s->has_rest = true;
                    s->rest = compile_pattern(kid->a.get(), names);
                } else if (kid->text.empty() && kid->b && kid->b->kind == NodeKind::Tag) {
                    s->tag = tag(kid->b->text);
                } else if (!kid->text.empty() && kid->text != "_" && kid->text[0] != '\'') {
                    // (x): key x, bound to x; (x=p): bound to p; (x=0), (pos=(...)): the field must match
                    Pattern p;
                    p.bind = intern(kid->text);
                    p.type = kid->a.get();
                    if (kid->b && kid->b->kind == NodeKind::Name) {
                        p.bind = intern(kid->b->text);
                    } else if (kid->b) {
                        p.bind = nullptr;
                        p.sub = compile_sub(kid->b.get(), names);
                    }
                    if (p.bind) names.push_back(*p.bind);
                    for (const auto &f : s->fields)
                        if (f.first == kid->text) fail(kid.get(), std::format("the key {} appears twice", kid->text));
                    s->fields.emplace_back(kid->text, std::move(p));
                } else {
                    fail(kid.get(), "an object pattern holds keys, a tag and one ...");
                }
            }
            return s;
        }
        default:
            fail(v, "this kind of pattern isn't supported yet");
    }
}

// ---------------------------------------------------------------------------
// Compiling bodies to instructions
// ---------------------------------------------------------------------------

void compile_expr(const Node *n, std::vector<Ins> &code);

Clause compile_clause(const std::vector<const Node *> &items, const std::vector<NodePtr> &body, const Node *at) {
    Clause c;
    std::vector<std::string> names;
    for (const Node *item : items) c.patterns.push_back(compile_pattern(item, names));
    c.arity = c.patterns.size();
    std::vector<std::string> seen;
    for (const auto &n : names) {
        if (std::find(seen.begin(), seen.end(), n) != seen.end()) c.eq_count++;
        seen.push_back(n);
    }
    for (const auto &n : seen) c.bound.push_back(intern(n));
    for (const auto &kid : body) compile_expr(kid.get(), c.code);
    c.at = {at->line, at->col};
    return c;
}

// The names a literal's clauses use and don't bind, nested literals included. rec is always the literal's own.
std::vector<const std::string *> free_names(const Clauses &clauses) {
    std::vector<const std::string *> out;
    auto add = [&](const Clause &c, const std::string *name) {
        if (name == REC || std::find(c.bound.begin(), c.bound.end(), name) != c.bound.end()) return;
        if (std::find(out.begin(), out.end(), name) == out.end()) out.push_back(name);
    };
    for (const Clause &c : clauses) {
        for (const Ins &i : c.code) {
            if ((i.op == Op::Word || i.op == Op::QName) && i.sym) add(c, i.sym);
            if (i.op == Op::Closure)
                for (const std::string *name : i.clauses->free) add(c, name);
        }
    }
    return out;
}

std::vector<const Node *> raw(const std::vector<NodePtr> &nodes) {
    std::vector<const Node *> out;
    for (const auto &n : nodes) out.push_back(n.get());
    return out;
}

Ins ins(Op op, const Node *n) {
    Ins i;
    i.op = op;
    i.at = {n->line, n->col};
    return i;
}

Ins named(Op op, const Node *n, std::string name) {
    Ins i = ins(op, n);
    i.sym = intern(name);
    i.name = std::move(name);
    return i;
}

std::shared_ptr<Clauses> compile_function(const Node *n) {
    auto clauses = std::make_shared<Clauses>();
    if (n->kind == NodeKind::Block) {
        clauses->push_back(compile_clause({}, n->kids, n));
    } else {
        for (const auto &c : n->kids) clauses->push_back(compile_clause(raw(c->a->kids), c->b->kids, c.get()));
    }
    for (std::size_t i = 0; i < clauses->size(); i++) (*clauses)[i].index = i;
    clauses->free = free_names(*clauses);
    return clauses;
}

// (tag  spreads...  key= code  name...  key= code ...)
// Before the first key: code that leaves the tag, and computed spreads (code then ...). Written keys win over
// spreads wherever they are, and between spreads the later one wins.
void compile_object_builder(const Node *n, std::vector<Ins> &code) {
    code.push_back(ins(Op::ObjBegin, n));
    bool before = true;
    std::vector<std::string> keys;
    for (const auto &kid : n->kids) {
        if (kid->kind == NodeKind::Field) {
            if (std::find(keys.begin(), keys.end(), kid->text) != keys.end())
                fail(kid.get(), std::format("the key {} appears twice", kid->text));
            keys.push_back(kid->text);
            if (before) code.push_back(ins(Op::ObjTag, kid.get()));
            before = false;
            for (const auto &k : kid->kids) compile_expr(k.get(), code);
            code.push_back(named(Op::Field, kid.get(), kid->text));
        } else if (kid->kind == NodeKind::Spread) {
            if (kid->a) code.push_back(named(Op::Word, kid->a.get(), kid->a->text));
            code.push_back(ins(Op::ObjSpread, kid.get()));
        } else {
            compile_expr(kid.get(), code);
        }
    }
    if (before) code.push_back(ins(Op::ObjTag, n));
    code.push_back(ins(Op::ObjEnd, n));
}

void compile_expr(const Node *n, std::vector<Ins> &code) {
    if (auto lit = literal_value(n)) {
        Ins i = ins(Op::Push, n);
        i.value = *lit;
        code.push_back(std::move(i));
        return;
    }
    switch (n->kind) {
        case NodeKind::Name:
            code.push_back(n->text == "." ? ins(Op::Apply, n) : named(Op::Word, n, n->text));
            return;
        case NodeKind::QName:
            code.push_back(named(Op::QName, n, n->text.substr(1)));
            return;
        case NodeKind::Access:
            code.push_back(named(Op::Access, n, n->text.substr(1)));
            return;
        case NodeKind::Spread:
            code.push_back(ins(Op::Spread, n));
            return;
        case NodeKind::List:
            code.push_back(ins(Op::Mark, n));
            for (const auto &kid : n->kids) compile_expr(kid.get(), code);
            code.push_back(ins(Op::List, n));
            return;
        case NodeKind::Object:
            compile_object_builder(n, code);
            return;
        case NodeKind::Func:
        case NodeKind::Block: {
            Ins i = ins(Op::Closure, n);
            i.clauses = compile_function(n);
            code.push_back(std::move(i));
            return;
        }
        case NodeKind::Typed:                // :type=value: the type is a promise
            compile_expr(n->b.get(), code);
            return;
        default:
            fail(n, "this can't be run yet");
    }
}

// ---------------------------------------------------------------------------
// Specificity: of the clauses that match, the most specific runs
// ---------------------------------------------------------------------------
// Comparisons give 1 (more specific), -1 (less), 0 (the same) or INC (incomparable).

constexpr int INC = 2;

int combine(std::initializer_list<int> results) {
    bool more = false, less = false;
    for (int r : results) {
        if (r == INC) return INC;
        if (r > 0) more = true;
        if (r < 0) less = true;
    }
    if (more && less) return INC;
    return more ? 1 : less ? -1 : 0;
}

int combine(const std::vector<int> &results) {
    bool more = false, less = false;
    for (int r : results) {
        if (r == INC) return INC;
        if (r > 0) more = true;
        if (r < 0) less = true;
    }
    if (more && less) return INC;
    return more ? 1 : less ? -1 : 0;
}

bool is_lit(const Pattern &p) { return p.sub && p.sub->kind == Sub::Lit; }

int cmp_sub(const Sub *a, const Sub *b);
int cmp_type(const Node *a, const Node *b);

int cmp_pattern(const Pattern &p, const Pattern &q) {
    // A literal is a single value: more specific than anything else that matched it
    if (is_lit(p) || is_lit(q)) return is_lit(p) && is_lit(q) ? 0 : is_lit(p) ? 1 : -1;
    return combine({cmp_sub(p.sub.get(), q.sub.get()), cmp_type(p.type, q.type), p.verb == q.verb ? 0 : p.verb ? 1 : -1});
}

int cmp_list(const Sub &a, const Sub &b) {
    if (!a.after.empty() || !b.after.empty()) return INC;
    std::size_t fa = a.before.size(), fb = b.before.size();
    std::vector<int> results;
    for (std::size_t i = 0; i < std::min(fa, fb); i++) results.push_back(cmp_pattern(a.before[i], b.before[i]));
    // Extra fixed items are more specific than the other's rest, unless that rest is typed and they aren't:
    // [x xs...] against [x:number...] is incomparable
    if (fa > fb) {
        results.push_back(1);
        for (std::size_t i = fb; i < fa; i++)
            if (b.has_rest) results.push_back(cmp_pattern(a.before[i], b.rest));
    } else if (fa < fb) {
        results.push_back(-1);
        for (std::size_t i = fa; i < fb; i++)
            if (a.has_rest) results.push_back(cmp_pattern(a.rest, b.before[i]));
    } else if (a.has_rest != b.has_rest) {
        results.push_back(a.has_rest ? -1 : 1);     // [i] is more specific than [i is...]
    }
    if (a.has_rest && b.has_rest) results.push_back(cmp_pattern(a.rest, b.rest));
    return combine(results);
}

int cmp_object(const Sub &a, const Sub &b) {
    std::vector<int> results;
    if (a.tag != b.tag) results.push_back(!b.tag ? 1 : !a.tag ? -1 : INC);
    for (const auto &[key, p] : a.fields) {
        auto it = std::find_if(b.fields.begin(), b.fields.end(), [&](const auto &f) { return f.first == key; });
        results.push_back(it != b.fields.end() ? cmp_pattern(p, it->second) : 1);
    }
    for (const auto &[key, p] : b.fields) {
        bool in_a = std::any_of(a.fields.begin(), a.fields.end(), [&](const auto &f) { return f.first == key; });
        if (!in_a) results.push_back(-1);
    }
    if (a.has_rest != b.has_rest) results.push_back(a.has_rest ? -1 : 1);
    return combine(results);
}

int cmp_sub(const Sub *a, const Sub *b) {
    if (a && a->kind == Sub::Alias) a = nullptr;
    if (b && b->kind == Sub::Alias) b = nullptr;
    if (!a && !b) return 0;
    if (!b) return 1;
    if (!a) return -1;
    if (a->kind == Sub::List && b->kind == Sub::List) return cmp_list(*a, *b);
    if (a->kind == Sub::Object && b->kind == Sub::Object) return cmp_object(*a, *b);
    return INC;
}

bool same_type(const Node *a, const Node *b) {
    if (!a || !b) return a == b;
    if (a->kind != b->kind || a->text != b->text || a->kids.size() != b->kids.size()) return false;
    if (!same_type(a->a.get(), b->a.get()) || !same_type(a->b.get(), b->b.get())) return false;
    for (std::size_t i = 0; i < a->kids.size(); i++)
        if (!same_type(a->kids[i].get(), b->kids[i].get())) return false;
    return true;
}

bool union_has(const Node *u, const Node *t) {
    return u->kind == NodeKind::TUnion &&
           std::any_of(u->kids.begin(), u->kids.end(), [&](const NodePtr &k) { return same_type(k.get(), t); });
}

int cmp_type(const Node *a, const Node *b) {
    if (!a && !b) return 0;
    if (!b) return 1;
    if (!a) return -1;
    if (same_type(a, b)) return 0;
    if (union_has(b, a)) return 1;
    if (union_has(a, b)) return -1;
    return INC;
}

int cmp_clause_uncached(const Clause &a, const Clause &b) {
    if (a.arity != b.arity) return INC;
    std::vector<int> results;
    for (std::size_t i = 0; i < a.arity; i++) results.push_back(cmp_pattern(a.patterns[i], b.patterns[i]));
    results.push_back(a.eq_count > b.eq_count ? 1 : a.eq_count < b.eq_count ? -1 : 0);
    return combine(results);
}

// Two clauses always compare the same way, so each comparison is worked out once
int cmp_clause(const Clause &a, const Clause &b) {
    constexpr signed char UNKNOWN = 3;
    if (a.order.size() <= b.index) a.order.resize(b.index + 1, UNKNOWN);
    if (a.order[b.index] == UNKNOWN) a.order[b.index] = static_cast<signed char>(cmp_clause_uncached(a, b));
    return a.order[b.index];
}

// ---------------------------------------------------------------------------
// Types at runtime: a matcher checks everything bounded by the type, without iterating over repetitions
// ---------------------------------------------------------------------------

struct ObjType {
    const Tag *tag = nullptr;
    std::vector<std::pair<std::string, const Node *>> fields;
    bool has_rest = false;
};

// ---------------------------------------------------------------------------
// The VM
// ---------------------------------------------------------------------------

struct Frame {
    const std::vector<Ins> *code;
    std::size_t ip;
    Env *env;
};

struct Builder {
    const Tag *tag = nullptr;
    const Tag *spread_tag = nullptr;
    Fields spread, fields;
};

class VM {
public:
    VM() {
        apply_fn_ = heap().make_permanent<Fn>();
        apply_fn_->name = ".";
        apply_fn_->clauses = &no_clauses_;
        apply_fn_->apply = true;
    }

    // --- Loading -----------------------------------------------------------------

    void load(std::string_view src) {
        auto program = parse_program(src);
        if (!program) throw FunError(program.error());
        programs_.push_back(std::move(*program));
        for (const auto &def : programs_.back()->kids) {
            if (def->kind == NodeKind::Clause) load_clause(def.get());
            else load_decl(def.get());
        }
    }

    void run(const std::string &name) {
        auto it = globals_.find(name);
        if (it == globals_.end()) throw FunError(std::format("there's no {} to run", name));
        invoke(it->second, Pos{});
        execute();
    }

    Pos current() const { return current_; }

    [[noreturn]] void error(Pos at, const std::string &message) {
        throw FunError(std::format("line {}, column {}: Runtime error: {}", at.line, at.col, message));
    }

    const Value &field(const Value &o, const std::string &key, Pos at) {
        const Obj *obj = o.obj();
        if (!obj) error(at, std::format(".{} needs an object, found {}", key, format(o, false)));
        const Value *v = obj->find(key);
        if (!v) error(at, std::format("{} has no {}", format(o, false), key));
        return *v;
    }

private:
    std::unordered_map<std::string, Fn *> globals_;
    std::unordered_map<std::string, const Node *> aliases_;
    std::unordered_map<std::string, Fn *> accessors_;
    std::unordered_map<const Node *, ObjType> object_types_;
    std::vector<NodePtr> programs_;               // the trees: types and positions point into them
    std::vector<Value> stack_;
    std::size_t floor_ = 0;
    std::vector<std::size_t> marks_;
    std::vector<Builder> builders_;
    std::vector<Frame> frames_;
    Fn *apply_fn_;
    Clauses no_clauses_;
    Pos current_;
    Env *pending_ = nullptr;                      // the Env the next clause tried binds into
    std::vector<std::pair<const Clause *, Env *>> others_;   // invoke's, kept to reuse its memory

    Fn *verb(const std::string &name) {
        auto &fn = globals_[name];
        if (!fn) {
            fn = heap().make_permanent<Fn>();
            fn->name = name;
            fn->owned = std::make_shared<Clauses>();
            fn->clauses = fn->owned.get();
        }
        return fn;
    }

    static void add_clause(Fn &fn, Clause c) {
        c.index = fn.clauses->size();
        fn.clauses->push_back(std::move(c));
        fn.clauses->invalidate();
    }

    // inputs... name => body ;
    void load_clause(const Node *def) {
        const auto &items = def->a->kids;
        const Node *name_item = items.back().get();
        if (name_item->text.empty() || name_item->text == "_" || name_item->b)
            fail(name_item, "a definition ends with the name it defines");
        std::vector<const Node *> inputs;
        for (std::size_t i = 0; i + 1 < items.size(); i++) inputs.push_back(items[i].get());
        add_clause(*verb(name_item->text), compile_clause(inputs, def->b->kids, def));
    }

    void load_decl(const Node *def) {
        const auto &items = def->a->kids;
        if (items.size() != 1) return;            // a head without a body: a promise
        const Node *item = items[0].get();
        if (!item->text.empty() && item->text[0] == '\'') {
            Fn *fn = verb(item->text.substr(1));
            if (!item->b) return;                 // 'f : type ; a promise
            switch (item->b->kind) {
                case NodeKind::Func:
                case NodeKind::Block:
                    for (auto &c : *compile_function(item->b.get())) add_clause(*fn, std::move(c));
                    return;
                case NodeKind::Object:
                    fn->native = native_clause(item);
                    return;
                default:
                    fail(item->b.get(), std::format("'{} = needs a function literal or a native clause", fn->name));
            }
        }
        if (!item->text.empty() && item->a && item->a->kind == NodeKind::TName && item->a->text == "type" && item->b)
            aliases_[item->text] = item->b.get();     // name:type = T ;
        // anything else, like pi:number ; is a promise
    }

    // 'f : {ins => outs} = (#native lib="..." name="...") ;
    Native native_clause(const Node *item) {
        const Node *o = item->b.get();
        auto field = [&](const std::string &key) -> std::string {
            for (const auto &k : o->kids) {
                if (k->text == key && k->b) {
                    auto v = literal_value(k->b.get());
                    if (v && v->string()) return *v->string();
                }
            }
            return "undefined";
        };
        bool is_native = std::any_of(o->kids.begin(), o->kids.end(), [](const NodePtr &k) {
            return k->text.empty() && k->b && k->b->kind == NodeKind::Tag && k->b->text == "#native";
        });
        if (!is_native) fail(o, "a clause given as an object must be (#native lib= name=)");
        if (!item->a || item->a->kind != NodeKind::TFunc) fail(item, "a native clause needs a signature, {inputs => results}");
        std::string key = field("lib") + "." + field("name");
        auto it = natives().find(key);
        if (it == natives().end()) fail(o, std::format("there's no native {}", key));
        return Native{item->a->a->kids.size(), it->second};
    }

    // --- Running -----------------------------------------------------------------

    Value pop(Pos at) {
        if (stack_.size() <= floor_)
            error(at, stack_.empty() ? "the stack is empty" : "this takes a value from below the builder's mark");
        Value v = std::move(stack_.back());
        stack_.pop_back();
        return v;
    }

    std::string describe_top(std::size_t n) const {
        std::size_t from = std::max(floor_, stack_.size() >= n ? stack_.size() - n : 0);
        if (from >= stack_.size()) return "an empty stack";
        std::string out;
        for (std::size_t i = from; i < stack_.size(); i++) {
            if (i > from) out += ' ';
            out += format(stack_[i], false);
        }
        return out;
    }

    std::string fn_name(const Fn &fn) const { return fn.name.empty() ? "the function" : fn.name; }

    // Calls fn on the stack: the most specific clause that matches runs; the native clause, if no other matches
    void invoke(Fn *fnp, Pos at) {
        if (fnp->apply) {
            Value f = pop(at);
            Fn *g = f.fn();
            if (!g) error(at, std::format(". needs a function on top, found {}", format(f, false)));
            return invoke(g, at);
        }
        const Fn &fn = *fnp;
        const std::size_t available = stack_.size() - floor_;
        const Clause *best = nullptr;
        Env *best_env = nullptr;
        auto &others = others_;      // the matching clauses, when more than one matches
        others.clear();
        auto try_clause = [&](const Clause &c) {
            if (c.arity > available) return;
            // Bindings go straight into an Env, which becomes the frame's if this clause runs
            if (!pending_) pending_ = new Env;
            pending_->vars.clear();
            if (!match_clause(c, stack_.size() - c.arity, pending_->vars)) return;
            if (!best) {
                best = &c;
                best_env = pending_;
            } else {
                if (others.empty()) others.emplace_back(best, best_env);
                others.emplace_back(&c, pending_);
            }
            pending_ = nullptr;
        };
        if (const auto *some = candidates(*fn.clauses, available)) {
            for (const Clause *c : *some) try_clause(*c);
        } else {
            for (const Clause &c : *fn.clauses) try_clause(c);
        }
        // Only needed for errors: the most inputs a clause takes, and whether one would reach below the mark
        bool below_mark = false;
        std::size_t max_arity = 0;
        if (!best || !others.empty()) {
            for (const Clause &c : *fn.clauses) {
                max_arity = std::max(max_arity, c.arity);
                if (c.arity > available && c.arity <= stack_.size()) below_mark = true;
            }
        }
        if (!others.empty()) {
            std::size_t winners = 0, winner = 0;
            for (std::size_t m = 0; m < others.size(); m++) {
                bool wins = true;
                for (std::size_t o = 0; o < others.size() && wins; o++)
                    if (o != m && cmp_clause(*others[m].first, *others[o].first) != 1) wins = false;
                if (wins) {
                    winners++;
                    winner = m;
                }
            }
            if (winners != 1) {
                std::string where;
                for (std::size_t m = 0; m < others.size(); m++)
                    where += (m ? ", line " : "line ") + std::to_string(others[m].first->at.line);
                error(at, std::format("{} is ambiguous for {}: the clauses at {} all match", fn_name(fn),
                                      describe_top(max_arity), where));
            }
            best = others[winner].first;
            best_env = others[winner].second;
            for (std::size_t m = 0; m < others.size(); m++)
                if (m != winner) release(others[m].second);
        }
        if (!best) {
            if (fn.native && fn.native->arity <= available) return call_native(fn, at);
            if (fn.native) max_arity = std::max(max_arity, fn.native->arity);
            if (below_mark || (fn.native && fn.native->arity <= stack_.size()))
                error(at, std::format("{} takes values from below the builder's mark", fn_name(fn)));
            if (fn.clauses->empty() && !fn.native) error(at, std::format("{} has no clauses", fn.name));
            error(at, std::format("no clause of {} matches {}", fn_name(fn), describe_top(max_arity)));
        }
        stack_.resize(stack_.size() - best->arity);
        Env *env = best_env;
        env->parent = fn.env;
        if (fn.literal) env->vars.push(Binding{REC, Value(fnp), true});
        // A tail call: the caller has nothing left to do, so its frame goes
        if (!frames_.empty() && frames_.back().ip >= frames_.back().code->size()) pop_frame();
        frames_.push_back(Frame{&best->code, 0, env});
    }

    // An Env no closure captured has nothing left that can reach it
    static void release(Env *env) {
        if (env && !env->listed) delete env;
    }

    void pop_frame() {
        release(frames_.back().env);
        frames_.pop_back();
    }

    // The clauses worth trying, or null for all of them. With an index: those whose literal at the indexed input
    // is the value there, and those with no literal there. The others can't match, so the result is the same.
    const std::vector<const Clause *> *candidates(const Clauses &clauses, std::size_t available) {
        if (!clauses.indexed) {
            clauses.index = build_index(clauses);
            clauses.indexed = true;
        }
        if (!clauses.index || clauses.index->arity > available) return nullptr;
        const ClauseIndex &index = *clauses.index;
        const Value &v = stack_[stack_.size() - index.arity + index.position];
        if (v.num() || v.boolean() || v.tagp() || v.string()) {
            for (const auto &[lit, group] : index.buckets)
                if (equal(lit, v)) return &group;
        }
        return &index.generic;
    }

    static std::optional<ClauseIndex> build_index(const Clauses &clauses) {
        if (clauses.size() < 2) return std::nullopt;
        const std::size_t arity = clauses[0].arity;
        if (arity == 0) return std::nullopt;
        for (const Clause &c : clauses)
            if (c.arity != arity) return std::nullopt;
        std::size_t position = 0, most = 0;
        for (std::size_t p = 0; p < arity; p++) {
            std::size_t count = 0;
            for (const Clause &c : clauses) count += is_lit(c.patterns[p]);
            if (count > most) {
                most = count;
                position = p;
            }
        }
        if (most == 0) return std::nullopt;
        ClauseIndex index;
        index.arity = arity;
        index.position = position;
        for (const Clause &c : clauses)
            if (!is_lit(c.patterns[position])) index.generic.push_back(&c);
        for (const Clause &c : clauses) {
            if (!is_lit(c.patterns[position])) continue;
            const Value &key = c.patterns[position].sub->lit;
            bool seen = std::any_of(index.buckets.begin(), index.buckets.end(), [&](const auto &b) { return equal(b.first, key); });
            if (seen) continue;
            std::vector<const Clause *> group;
            for (const Clause &d : clauses)
                if (!is_lit(d.patterns[position]) || equal(d.patterns[position].sub->lit, key)) group.push_back(&d);
            index.buckets.emplace_back(key, std::move(group));
        }
        return index;
    }

    void call_native(const Fn &fn, Pos at) {
        const Native &native = *fn.native;
        std::optional<Value> result;
        try {
            result = native.impl(stack_.data() + (stack_.size() - native.arity), *this);
        } catch (const NoMatch &) {
            error(at, std::format("no clause of {} matches {}", fn.name, describe_top(native.arity)));
        }
        stack_.resize(stack_.size() - native.arity);
        if (result) stack_.push_back(std::move(*result));
    }

    bool match_clause(const Clause &c, std::size_t base, Vars &b) {
        for (std::size_t i = 0; i < c.arity; i++)
            if (!match(c.patterns[i], stack_[base + i], b)) return false;
        return true;
    }

    bool match(const Pattern &p, const Value &v, Vars &b) {
        if (p.verb && !v.fn()) return false;
        if (p.type && !match_type(p.type, v, 0)) return false;
        if (p.sub && !match_sub(*p.sub, v, b)) return false;
        return bind(p.bind, p.verb, v, b);
    }

    // A name seen before in the same clause means the same value
    static bool bind(const std::string *name, bool verb, const Value &v, Vars &b) {
        if (!name) return true;
        if (const Binding *seen = b.find(name)) return equal(seen->value, v);
        b.push(Binding{name, v, verb});
        return true;
    }

    bool match_sub(const Sub &s, const Value &v, Vars &b) {
        switch (s.kind) {
            case Sub::Lit:
                return equal(s.lit, v);
            case Sub::Alias:
                return bind(s.alias, false, v, b);
            case Sub::List: {
                const List *l = v.listp();
                if (!l) return false;
                std::size_t fixed = s.before.size() + s.after.size();
                if (s.has_rest ? l->size() < fixed : l->size() != fixed) return false;
                for (std::size_t i = 0; i < s.before.size(); i++)
                    if (!match(s.before[i], (*l)[i], b)) return false;
                std::size_t tail = l->size() - s.after.size();
                for (std::size_t i = 0; i < s.after.size(); i++)
                    if (!match(s.after[i], (*l)[tail + i], b)) return false;
                if (!s.has_rest) return true;
                // The type of a repeated item is a promise: at runtime, matchers don't iterate over repetitions
                if (!s.rest.bind) return true;
                return bind(s.rest.bind, false, Value(l->slice(s.before.size(), tail)), b);
            }
            case Sub::Object: {
                const Obj *o = v.obj();
                if (!o) return false;
                if (s.tag ? o->tag != s.tag : o->tag && !s.has_rest) return false;
                for (const auto &[key, p] : s.fields) {
                    const Value *x = o->find(key);
                    if (!x || !match(p, *x, b)) return false;
                }
                if (!s.has_rest) return o->fields.size() == s.fields.size();
                if (!s.rest.bind) return true;
                Obj *rest = heap().make<Obj>();
                rest->tag = s.tag ? nullptr : o->tag;
                for (const auto &[k, x] : o->fields) {
                    bool named = std::any_of(s.fields.begin(), s.fields.end(), [&](const auto &f) { return f.first == k; });
                    if (!named) rest->fields.emplace_back(k, x);
                }
                return bind(s.rest.bind, false, Value(rest), b);
            }
        }
        return false;
    }

    const ObjType &object_type(const Node *t) {
        auto it = object_types_.find(t);
        if (it != object_types_.end()) return it->second;
        ObjType o;
        for (const auto &kid : t->kids) {
            if (kid->kind == NodeKind::Repeat) o.has_rest = true;
            else if (kid->text.empty() && kid->b && kid->b->kind == NodeKind::Tag) o.tag = tag(kid->b->text);
            else if (!kid->text.empty()) o.fields.emplace_back(kid->text, kid->a.get());
        }
        return object_types_[t] = o;
    }

    bool match_type(const Node *t, const Value &v, int depth) {
        switch (t->kind) {
            case NodeKind::TName: {
                const std::string &name = t->text;
                if (name == "number") return v.num() != nullptr;
                if (name == "string") return v.string() != nullptr;
                if (name == "boolean") return v.boolean() != nullptr;
                if (name == "_" || name == "type") return true;
                auto alias = aliases_.find(name);      // a recursive alias is checked one level deep
                if (alias != aliases_.end()) return depth > 0 || match_type(alias->second, v, depth + 1);
                return true;                           // a type variable: it only exists before running
            }
            case NodeKind::TLiteral:
                return equal(*literal_value(t->a.get(), false), v);
            case NodeKind::TUnion:
                return std::any_of(t->kids.begin(), t->kids.end(), [&](const NodePtr &k) { return match_type(k.get(), v, depth); });
            case NodeKind::TList: {
                const List *l = v.listp();
                if (!l) return false;
                const auto &kids = t->kids;
                auto r = std::find_if(kids.begin(), kids.end(), [](const NodePtr &k) { return k->kind == NodeKind::Repeat; });
                if (r == kids.end()) {
                    if (l->size() != kids.size()) return false;
                    for (std::size_t i = 0; i < kids.size(); i++)
                        if (!match_type(kids[i].get(), (*l)[i], depth)) return false;
                    return true;
                }
                std::size_t ri = static_cast<std::size_t>(r - kids.begin()), after = kids.size() - ri - 1;
                if (l->size() < kids.size() - 1) return false;
                for (std::size_t i = 0; i < ri; i++)
                    if (!match_type(kids[i].get(), (*l)[i], depth)) return false;
                for (std::size_t i = 0; i < after; i++)
                    if (!match_type(kids[ri + 1 + i].get(), (*l)[l->size() - after + i], depth)) return false;
                return true;
            }
            case NodeKind::TObject: {
                const Obj *o = v.obj();
                if (!o) return false;
                const ObjType &ot = object_type(t);
                if (ot.tag ? o->tag != ot.tag : o->tag && !ot.has_rest) return false;
                for (const auto &[key, type] : ot.fields) {
                    const Value *x = o->find(key);
                    if (!x) return false;
                    if (type && !match_type(type, *x, depth)) return false;
                }
                return ot.has_rest || o->fields.size() == ot.fields.size();
            }
            case NodeKind::TFunc:
                return v.fn() != nullptr;
            default:
                return false;
        }
    }

    Fn *accessor(const std::string &key) {
        auto &fn = accessors_[key];
        if (!fn) {
            fn = heap().make_permanent<Fn>();
            fn->name = "." + key;
            fn->clauses = &no_clauses_;
            fn->native = Native{1, [key](const Value *a, VM &vm) -> std::optional<Value> {
                                    return {vm.field(a[0], key, vm.current())};
                                }};
        }
        return fn;
    }

    // The roots: the stack, the frames' environments, the builders and the Env being bound into.
    // Top-level verbs, accessors and literals are permanent, so they aren't roots.
    void collect() {
        std::vector<GcObj *> work;
        for (const auto &v : stack_) trace_value(v, work);
        for (const auto &f : frames_)
            if (f.env) work.push_back(f.env);
        for (const auto &b : builders_) {
            for (const auto &[k, v] : b.spread) trace_value(v, work);
            for (const auto &[k, v] : b.fields) trace_value(v, work);
        }
        if (pending_) work.push_back(pending_);
        heap().collect(work);
    }

    void execute() {
        while (!frames_.empty()) {
            if (heap().should_collect()) collect();     // between instructions: every live value is in a root
            Frame &f = frames_.back();
            if (f.ip >= f.code->size()) {
                pop_frame();
                continue;
            }
            const Ins &i = (*f.code)[f.ip++];
            current_ = i.at;
            switch (i.op) {
                case Op::Push:
                    stack_.push_back(i.value);
                    break;
                case Op::Word: {
                    const Binding *local = f.env ? f.env->lookup(i.sym) : nullptr;
                    if (local) {
                        if (local->verb) invoke(local->value.fn(), i.at);
                        else stack_.push_back(local->value);
                    } else {
                        if (!i.global) {
                            auto it = globals_.find(i.name);
                            if (it == globals_.end()) error(i.at, std::format("unknown word {}", i.name));
                            i.global = it->second;
                        }
                        invoke(i.global, i.at);
                    }
                    break;
                }
                case Op::QName: {
                    if (i.name == ".") {
                        stack_.push_back(Value(apply_fn_));
                    } else if (i.name[0] == '.') {
                        stack_.push_back(Value(accessor(i.name.substr(1))));
                    } else {
                        const Binding *local = f.env ? f.env->lookup(i.sym) : nullptr;
                        if (local && !local->verb) error(i.at, std::format("'{}: {} is a value, not a verb", i.name, i.name));
                        if (local) {
                            stack_.push_back(local->value);
                        } else {
                            auto it = globals_.find(i.name);
                            if (it == globals_.end()) error(i.at, std::format("unknown word {}", i.name));
                            stack_.push_back(Value(it->second));
                        }
                    }
                    break;
                }
                case Op::Apply: {
                    Value v = pop(i.at);
                    Fn *fn = v.fn();
                    if (!fn) error(i.at, std::format(". needs a function on top, found {}", format(v, false)));
                    invoke(fn, i.at);
                    break;
                }
                case Op::Access: {
                    Value o = pop(i.at);
                    stack_.push_back(field(o, i.name, i.at));
                    break;
                }
                case Op::Spread: {
                    Value v = pop(i.at);
                    if (const List *l = v.listp()) {
                        for (const auto &x : *l) stack_.push_back(x);
                    } else if (v.obj()) {
                        error(i.at, "an object can only be spread in an object builder");
                    } else {
                        error(i.at, std::format("... needs a list, found {}", format(v, false)));
                    }
                    break;
                }
                case Op::Mark:
                    marks_.push_back(floor_);
                    floor_ = stack_.size();
                    break;
                case Op::List: {
                    std::vector<Value> items(std::make_move_iterator(stack_.begin() + static_cast<std::ptrdiff_t>(floor_)),
                               std::make_move_iterator(stack_.end()));
                    stack_.resize(floor_);
                    floor_ = marks_.back();
                    marks_.pop_back();
                    stack_.push_back(Value::list(std::move(items)));
                    break;
                }
                case Op::ObjBegin:
                    marks_.push_back(floor_);
                    floor_ = stack_.size();
                    builders_.emplace_back();
                    break;
                case Op::ObjSpread: {
                    Value v = pop(i.at);
                    const Obj *o = v.obj();
                    if (!o) error(i.at, std::format("only objects can be spread here, found {}", format(v, false)));
                    Builder &b = builders_.back();
                    for (const auto &[k, x] : o->fields) set_field(b.spread, k, x);
                    if (o->tag) b.spread_tag = o->tag;
                    break;
                }
                case Op::ObjTag: {                  // what's left before the first key: the tag
                    Builder &b = builders_.back();
                    for (std::size_t k = floor_; k < stack_.size(); k++) {
                        const Tag *t = stack_[k].tagp();
                        if (!t) error(i.at, std::format("before the first key, an object builder takes a tag or spreads, found {}", format(stack_[k], false)));
                        if (b.tag) error(i.at, "an object has at most one tag");
                        b.tag = t;
                    }
                    stack_.resize(floor_);
                    break;
                }
                case Op::Field: {
                    std::size_t left = stack_.size() - floor_;
                    if (left != 1) error(i.at, std::format("{}= must leave one value, it left {}", i.name, left));
                    set_field(builders_.back().fields, i.name, stack_.back());
                    stack_.pop_back();
                    break;
                }
                case Op::ObjEnd: {
                    Builder b = std::move(builders_.back());
                    builders_.pop_back();
                    Obj *o = heap().make<Obj>();
                    o->tag = b.tag ? b.tag : b.spread_tag;
                    o->fields = std::move(b.spread);
                    for (const auto &[k, x] : b.fields) set_field(o->fields, k, x);
                    floor_ = marks_.back();
                    marks_.pop_back();
                    stack_.push_back(Value(o));
                    break;
                }
                case Op::Closure: {
                    Fn *fn = heap().make<Fn>();
                    fn->clauses = i.clauses.get();
                    // A literal that uses none of the names bound around it needs no Env, and leaves it uncaptured.
                    // The Envs around an instruction always bind the same names, so the answer is worked out once.
                    if (i.captures < 0) {
                        i.captures = 0;
                        for (const std::string *name : i.clauses->free)
                            if (f.env && f.env->lookup(name)) i.captures = 1;
                    }
                    if (i.captures) {
                        fn->env = f.env;
                        if (f.env && !f.env->listed) heap().adopt(f.env);    // captured: the heap owns it now
                    }
                    fn->literal = true;
                    stack_.push_back(Value(fn));
                    break;
                }
            }
        }
    }
};

std::optional<std::string> read_line() {
    std::string line;
    if (!std::getline(std::cin, line)) return std::nullopt;
    if (!line.empty() && line.back() == '\r') line.pop_back();
    return line;
}

const std::unordered_map<std::string, Impl> &natives() {
    static const std::unordered_map<std::string, Impl> table = {
        {"core.add", [](const Value *a, VM &) -> std::optional<Value> {
             if (a[0].num() && a[1].num()) return {Value(*a[0].num() + *a[1].num())};
             if (a[0].string() && a[1].string()) return {Value::str(*a[0].string() + *a[1].string())};
             throw NoMatch{};
         }},
        {"core.sub", numbers([](double a, double b) { return a - b; })},
        {"core.mul", numbers([](double a, double b) { return a * b; })},
        {"core.div", numbers([](double a, double b) { return a / b; })},
        {"core.mod", numbers([](double a, double b) { return std::fmod(a, b); })},
        {"core.lt", ordered([](const auto &a, const auto &b) { return a < b; })},
        {"core.gt", ordered([](const auto &a, const auto &b) { return a > b; })},
        {"core.le", ordered([](const auto &a, const auto &b) { return a <= b; })},
        {"core.ge", ordered([](const auto &a, const auto &b) { return a >= b; })},
        {"core.eq", [](const Value *a, VM &) -> std::optional<Value> { return {Value(equal(a[0], a[1]))}; }},
        {"core.ne", [](const Value *a, VM &) -> std::optional<Value> { return {Value(!equal(a[0], a[1]))}; }},
        {"core.toString", [](const Value *a, VM &) -> std::optional<Value> { return {Value::str(format(a[0]))}; }},
        {"core.nth", [](const Value *a, VM &) -> std::optional<Value> {
             const List *l = a[0].listp();
             const double *i = a[1].num();
             if (!l || !i) throw NoMatch{};
             if (*i >= 0 && *i < static_cast<double>(l->size()) && *i == std::floor(*i))
                 return (*l)[static_cast<std::size_t>(*i)];
             return Value(tag("#outside"));
         }},
        {"core.setAt", [](const Value *a, VM &) -> std::optional<Value> {
             const List *l = a[0].listp();
             const double *i = a[1].num();
             if (!l || !i || *i < 0 || *i >= static_cast<double>(l->size()) || *i != std::floor(*i)) throw NoMatch{};
             std::vector<Value> copy(l->begin(), l->end());
             copy[static_cast<std::size_t>(*i)] = a[2];
             return Value::list(std::move(copy));
         }},
        {"core.toNumber", [](const Value *a, VM &) -> std::optional<Value> {
             const std::string *s = a[0].string();
             if (!s) throw NoMatch{};
             auto n = parse_number(*s);
             return {n ? Value(*n) : Value(tag("#none"))};
         }},
        {"io.show", [](const Value *a, VM &) -> std::optional<Value> {
             std::cout << format(a[0]) << '\n';
             return {};
         }},
        {"io.readLine", [](const Value *, VM &) -> std::optional<Value> {
             auto line = read_line();
             return {line ? Value::str(*line) : Value(tag("#eof"))};
         }},
    };
    return table;
}

}  // namespace

void run_program(std::string_view src) {
    VM vm;
    vm.load(PRELUDE);
    vm.load(src);
    vm.run("main");
}

}  // namespace fun
