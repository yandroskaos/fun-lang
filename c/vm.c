// A VM for the redesigned fun: a port of cpp/vm.cpp, which (like js/vm.js) it must match output for output.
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
// is reachable from the stack, the frames, the builders and the Env being bound into. Top-level verbs and the
// literals in the code are permanent: never collected. The code itself is never freed.
//
// Value semantics: a list or an object never changes. An update is in place when nothing else can see it: an
// object not marked shared has exactly one reference. Every way a second one appears marks it shared, for good:
// reading a name before its last use (bodies are straight-line, so the last read is known when compiling, and it
// moves the value), reading a name a closure holds, binding a value under two names (a=b), putting a value inside a
// list, an object or a builder, and taking a view of a list.
//
// A call's Env is the exception: only a closure can hold an Env, so one no closure captured is freed as soon as its
// frame ends, still warm in the cache. A captured Env joins the heap. An Env's parent is a closure's Env, so it
// joined the heap when that closure was made.
//
// Names are interned: comparing two names compares pointers. A tag is the interned name of its text ("#red"), and
// a name carries what the program gives it: its top-level verb, its accessor (.name) and its alias.

#define __USE_MINGW_ANSI_STDIO 1   // printf and strtod as the C standard says, on Windows too

#include <math.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "parser.h"
#include "vm.h"

static char const* const PRELUDE =
#include "prelude.inc"
    ;

#ifndef GC_MINIMUM
#define GC_MINIMUM 100000   // objects made before the first collection; a stress build sets it low
#endif

// ---------------------------------------------------------------------------
// Memory, growable arrays and strings
// ---------------------------------------------------------------------------

static void* xmalloc(size_t n)
{
    void* p = malloc(n ? n : 1);
    if (!p)
    {
        fputs("out of memory\n", stderr);
        exit(2);
    }
    return p;
}

static void* xrealloc(void* p, size_t n)
{
    p = realloc(p, n ? n : 1);
    if (!p)
    {
        fputs("out of memory\n", stderr);
        exit(2);
    }
    return p;
}

static void* xcalloc(size_t n)
{
    void* p = xmalloc(n);
    memset(p, 0, n);
    return p;
}

#define VEC(T)      \
    struct          \
    {               \
        T* items;   \
        size_t len; \
        size_t cap; \
    }
#define VEC_GROW(v)                                                       \
    do                                                                    \
    {                                                                     \
        if ((v).len == (v).cap)                                           \
        {                                                                 \
            (v).cap = (v).cap ? (v).cap * 2 : 8;                          \
            (v).items = xrealloc((v).items, sizeof *(v).items * (v).cap); \
        }                                                                 \
    } while (0)
#define VEC_PUSH(v, x)              \
    do                              \
    {                               \
        VEC_GROW(v);                \
        (v).items[(v).len++] = (x); \
    } while (0)
#define VEC_LAST(v) ((v).items[(v).len - 1])

struct Buf
{
    char* s;
    size_t len;
    size_t cap;
};
typedef struct Buf Buf;

static void buf_add(Buf* b, char const* s, size_t n)
{
    if (b->len + n + 1 > b->cap)
    {
        b->cap = (b->len + n + 1) * 2;
        b->s = xrealloc(b->s, b->cap);
    }
    memcpy(b->s + b->len, s, n);
    b->len += n;
    b->s[b->len] = 0;
}

static void buf_str(Buf* b, char const* s)
{
    buf_add(b, s, strlen(s));
}
static void buf_char(Buf* b, char c)
{
    buf_add(b, &c, 1);
}

static void buf_vprintf(Buf* b, char const* fmt, va_list args)
{
    va_list copy;
    va_copy(copy, args);
    int n = vsnprintf(NULL, 0, fmt, copy);
    va_end(copy);
    char* tmp = xmalloc((size_t)n + 1);
    vsnprintf(tmp, (size_t)n + 1, fmt, args);
    buf_add(b, tmp, (size_t)n);
    free(tmp);
}

static void buf_printf(Buf* b, char const* fmt, ...)
{
    va_list args;
    va_start(args, fmt);
    buf_vprintf(b, fmt, args);
    va_end(args);
}

// The text built so far, owned by the caller
static char* buf_take(Buf* b)
{
    if (!b->s) buf_add(b, "", 0);
    char* s = b->s;
    *b = (Buf){0};
    return s;
}

static char* copy_text(char const* s, size_t n)
{
    char* t = xmalloc(n + 1);
    memcpy(t, s, n);
    t[n] = 0;
    return t;
}

// ---------------------------------------------------------------------------
// Errors: a message with its position, then the program ends
// ---------------------------------------------------------------------------

struct Pos
{
    int line;
    int col;
};
typedef struct Pos Pos;

static void finish(Buf* b)
{
    fputs(b->s, stdout);
    fputc('\n', stdout);
    fflush(stdout);
    exit(1);
}

// An error while loading, at a node
static void fail(Node const* n, char const* fmt, ...)
{
    Buf b = {0};
    buf_printf(&b, "line %d, column %d: ", n->line, n->col);
    va_list args;
    va_start(args, fmt);
    buf_vprintf(&b, fmt, args);
    va_end(args);
    finish(&b);
}

// An error while running, at an instruction
static void error(Pos at, char const* fmt, ...)
{
    Buf b = {0};
    buf_printf(&b, "line %d, column %d: Runtime error: ", at.line, at.col);
    va_list args;
    va_start(args, fmt);
    buf_vprintf(&b, fmt, args);
    va_end(args);
    finish(&b);
}

// ---------------------------------------------------------------------------
// Names: interned, with what the program gives each one
// ---------------------------------------------------------------------------

typedef struct Fn Fn;

struct Name
{
    char* text;
    size_t len;
    Fn* global;             // the top-level verb with this name
    Fn* accessor;           // .name as a value, once asked for
    Node const* alias;      // name:type = T ;
};
typedef struct Name Name;

typedef Name Tag;           // a tag is the name of its text, "#red"

static struct
{
    Name** slots;
    size_t cap;
    size_t count;
} names;

static uint64_t hash_text(char const* s, size_t n)
{
    uint64_t h = 1469598103934665603ULL;
    for (size_t i = 0; i < n; i++) h = (h ^ (unsigned char)s[i]) * 1099511628211ULL;
    return h;
}

static Name* intern_n(char const* s, size_t n)
{
    if (names.count * 2 >= names.cap)
    {
        size_t cap = names.cap ? names.cap * 2 : 1024;
        Name** slots = xcalloc(sizeof(Name*) * cap);
        for (size_t i = 0; i < names.cap; i++)
        {
            Name* x = names.slots[i];
            if (!x) continue;
            size_t j = hash_text(x->text, x->len) & (cap - 1);
            while (slots[j]) j = (j + 1) & (cap - 1);
            slots[j] = x;
        }
        free(names.slots);
        names.slots = slots;
        names.cap = cap;
    }
    size_t j = hash_text(s, n) & (names.cap - 1);
    for (Name* x; (x = names.slots[j]); j = (j + 1) & (names.cap - 1))
        if (x->len == n && memcmp(x->text, s, n) == 0) return x;
    Name* x = xcalloc(sizeof(Name));
    x->text = copy_text(s, n);
    x->len = n;
    names.slots[j] = x;
    names.count++;
    return x;
}

static Name* intern(char const* s)
{
    return intern_n(s, strlen(s));
}

// The name with this text, if there is one. Every key of every object is interned, so a string never interned
// isn't a key of any object, and looking it up adds nothing.
static Name* find_name(char const* s, size_t n)
{
    if (!names.cap) return NULL;
    size_t j = hash_text(s, n) & (names.cap - 1);
    for (Name* x; (x = names.slots[j]); j = (j + 1) & (names.cap - 1))
        if (x->len == n && memcmp(x->text, s, n) == 0) return x;
    return NULL;
}

static bool text_eq(char const* a, char const* b)
{
    return a && b && strcmp(a, b) == 0;
}

// ---------------------------------------------------------------------------
// The heap: strings, lists, objects, functions and environments, collected by mark and sweep
// ---------------------------------------------------------------------------

enum GcType
{
    G_STR,
    G_LIST,
    G_OBJ,
    G_FN,
    G_ENV
};
typedef enum GcType GcType;

struct GcObj
{
    struct GcObj* next;
    uint8_t type;
    bool marked;
    bool permanent;      // never collected, and holds nothing collectable
    bool listed;         // in the heap's list; an Env no closure captured isn't
    bool shared;         // a list or object something else may see: updates copy it. It never goes back.
};
typedef struct GcObj GcObj;

typedef struct Str Str;
typedef struct List List;
typedef struct Obj Obj;
typedef struct Env Env;

enum Kind
{
    V_NUM,
    V_BOOL,
    V_TAG,
    V_STR,
    V_LIST,
    V_OBJ,
    V_FN
};
typedef enum Kind Kind;

// A value: a kind and a payload, copied as plain bytes
struct Value
{
    uint8_t kind;
    union
    {
        double d;
        bool b;
        Tag const* t;
        Str* s;
        List* l;
        Obj* o;
        Fn* f;
    };
};
typedef struct Value Value;

static Value num_value(double d)
{
    Value v;
    v.kind = V_NUM;
    v.d = d;
    return v;
}
static Value bool_value(bool b)
{
    Value v;
    v.kind = V_BOOL;
    v.b = b;
    return v;
}
static Value tag_value(Tag const* t)
{
    Value v;
    v.kind = V_TAG;
    v.t = t;
    return v;
}
static Value str_value(Str* s)
{
    Value v;
    v.kind = V_STR;
    v.s = s;
    return v;
}
static Value list_value(List* l)
{
    Value v;
    v.kind = V_LIST;
    v.l = l;
    return v;
}
static Value obj_value(Obj* o)
{
    Value v;
    v.kind = V_OBJ;
    v.o = o;
    return v;
}
static Value fn_value(Fn* f)
{
    Value v;
    v.kind = V_FN;
    v.f = f;
    return v;
}

struct Str
{
    GcObj h;
    size_t len;
    char chars[];        // terminated, for printing
};

// A list: its own items, or a view of another list's. Taking the rest of a list ([x xs...]) makes a view,
// without copying the items.
struct List
{
    GcObj h;
    List const* base;    // the list that owns the items: this one, or the one this is a view of
    Value* items;        // only in a list that owns its items
    uint32_t begin;
    uint32_t end;
};

static size_t list_len(List const* l)
{
    return l->end - l->begin;
}
static Value const* list_at(List const* l, size_t i)
{
    return &l->base->items[l->begin + i];
}

struct Field
{
    Name const* key;
    Value value;
};
typedef struct Field Field;

typedef VEC(Field) Fields;

// An object is an ordered table from keys to values. Its fields are an array in the order the keys were added,
// searched in order while there are few. Past OBJ_LINEAR keys it also gets a hash index: open addressing, each
// slot holding a field's position plus one (0 is empty). Keys are interned, so a key hashes by its address.
#define OBJ_LINEAR 8

struct Obj
{
    GcObj h;
    Tag const* tag;
    Field* fields;       // in key order
    uint32_t count;
    uint32_t cap;
    uint32_t* index;     // NULL while count <= OBJ_LINEAR
    uint32_t index_cap;  // a power of two, at least twice count
};

static inline uint32_t key_hash(Name const* key)
{
    uint64_t h = (uint64_t)(uintptr_t)key * 0x9E3779B97F4A7C15ULL;
    return (uint32_t)(h >> 32);
}

// The field's position, or count when it has no such key
static uint32_t obj_position(Obj const* o, Name const* key)
{
    if (!o->index)
    {
        for (uint32_t i = 0; i < o->count; i++)
            if (o->fields[i].key == key) return i;
        return o->count;
    }
    uint32_t mask = o->index_cap - 1;
    for (uint32_t j = key_hash(key) & mask; o->index[j]; j = (j + 1) & mask)
        if (o->fields[o->index[j] - 1].key == key) return o->index[j] - 1;
    return o->count;
}

static Value const* obj_find(Obj const* o, Name const* key)
{
    uint32_t i = obj_position(o, key);
    return i < o->count ? &o->fields[i].value : NULL;
}

static void index_put(uint32_t* index, uint32_t cap, Name const* key, uint32_t position)
{
    uint32_t j = key_hash(key) & (cap - 1);
    while (index[j]) j = (j + 1) & (cap - 1);
    index[j] = position + 1;
}

// Builds the index again from the fields, or drops it when the object is small enough to search in order
static void obj_reindex(Obj* o)
{
    free(o->index);
    o->index = NULL;
    o->index_cap = 0;
    if (o->count <= OBJ_LINEAR) return;
    uint32_t cap = 16;
    while (cap < o->count * 2) cap *= 2;
    o->index = xcalloc(sizeof(uint32_t) * cap);
    o->index_cap = cap;
    for (uint32_t i = 0; i < o->count; i++) index_put(o->index, cap, o->fields[i].key, i);
}

// A native clause reads its inputs in place on the stack and leaves at most one result. out is where the result
// goes: the slot of its first input, so a native reads all its inputs before it writes the result.
enum
{
    NATIVE_NOTHING,
    NATIVE_VALUE,
    NATIVE_NO_MATCH
};
typedef int (*NativeFn)(Value const* args, Value* out, void const* data);

struct Native
{
    size_t arity;
    NativeFn impl;
    void const* data;
};
typedef struct Native Native;

typedef struct Clauses Clauses;

// A function: a set of clauses, with the environment a literal closes over (null for top-level verbs)
struct Fn
{
    GcObj h;
    char const* name;    // null for a literal
    Clauses* clauses;
    Env* env;
    bool literal;        // a function literal binds rec
    bool apply;          // '.
    bool has_native;     // the native clause, tried when no clause in Fun matches
    Native native;
};

// The values one clause binds, a slot per name, its slots known when it's compiled: inline up to six, so most
// calls allocate nothing but their Env. The parent is the Env of the clause around it, for a literal that uses it.
#define ENV_INLINE 6
#define V_UNBOUND 0xFF       // the kind of a slot not bound yet: never a value

struct Env
{
    GcObj h;
    Env* parent;
    uint32_t count;
    uint32_t extra_cap;
    Value small[ENV_INLINE];
    Value* extra;
};

// A free list per kind of object: objects are made and dropped all the time
struct Pool
{
    void* head;
    size_t size;
};
typedef struct Pool Pool;

static Pool list_pool = {NULL, sizeof(List)}, obj_pool = {NULL, sizeof(Obj)}, fn_pool = {NULL, sizeof(Fn)},
            env_pool = {NULL, sizeof(Env)};

static void* pool_get(Pool* p)
{
    if (p->head)
    {
        void* x = p->head;
        p->head = *(void**)x;
        return x;
    }
    return xmalloc(p->size);
}

static void pool_put(Pool* p, void* x)
{
    *(void**)x = p->head;
    p->head = x;
}

static struct
{
    GcObj* all;
    size_t since;
    size_t threshold;
} heap = {NULL, 0, GC_MINIMUM};

static void heap_link(GcObj* o)
{
    o->listed = true;
    o->next = heap.all;
    heap.all = o;
    heap.since++;
}

static void gc_init(GcObj* o, GcType type, bool permanent)
{
    o->type = type;
    o->marked = false;
    o->permanent = permanent;
    o->listed = false;
    o->shared = false;
    o->next = NULL;
    if (!permanent) heap_link(o);
}

static Str* new_str(char const* s, size_t n, bool permanent)
{
    Str* x = xmalloc(sizeof(Str) + n + 1);
    gc_init(&x->h, G_STR, permanent);
    x->len = n;
    memcpy(x->chars, s, n);
    x->chars[n] = 0;
    return x;
}

// A list that owns items, an array of n values from xmalloc
static List* new_list(Value* items, size_t n)
{
    List* l = pool_get(&list_pool);
    gc_init(&l->h, G_LIST, false);
    l->base = l;
    l->items = items;
    l->begin = 0;
    l->end = (uint32_t)n;
    return l;
}

static List* list_slice(List const* l, size_t from, size_t to)
{
    List* v = pool_get(&list_pool);
    gc_init(&v->h, G_LIST, false);
    v->base = l->base;
    ((List*)l->base)->h.shared = true;       // the view sees its items
    v->items = NULL;
    v->begin = l->begin + (uint32_t)from;
    v->end = l->begin + (uint32_t)to;
    return v;
}

static Obj* new_obj(void)
{
    Obj* o = pool_get(&obj_pool);
    gc_init(&o->h, G_OBJ, false);
    o->tag = NULL;
    o->fields = NULL;
    o->count = o->cap = 0;
    o->index = NULL;
    o->index_cap = 0;
    return o;
}

// Adds a key the object hasn't got, last
static void obj_append(Obj* o, Name const* key, Value v)
{
    if (o->count == o->cap)
    {
        o->cap = o->cap ? o->cap * 2 : 4;
        o->fields = xrealloc(o->fields, sizeof(Field) * o->cap);
    }
    o->fields[o->count++] = (Field){key, v};
    if (o->index && o->count * 2 <= o->index_cap) index_put(o->index, o->index_cap, key, o->count - 1);
    else if (o->count > OBJ_LINEAR) obj_reindex(o);            // the first index, or a bigger one
}

// Sets a field of an object being built, or of one no one else can see
static void obj_set(Obj* o, Name const* key, Value v)
{
    uint32_t i = obj_position(o, key);
    if (i < o->count) o->fields[i].value = v;
    else obj_append(o, key, v);
}

// A copy of the object no one else sees
static Obj* obj_copy(Obj const* o)
{
    Obj* c = new_obj();
    c->tag = o->tag;
    c->cap = o->count + 1;
    c->fields = xmalloc(sizeof(Field) * c->cap);
    memcpy(c->fields, o->fields, sizeof(Field) * o->count);
    c->count = o->count;
    if (o->index)
    {                    // the fields are where they were, so the index stays right
        c->index = xmalloc(sizeof(uint32_t) * o->index_cap);
        memcpy(c->index, o->index, sizeof(uint32_t) * o->index_cap);
        c->index_cap = o->index_cap;
    }
    return c;
}

// A second reference to v is made: from now on, an update copies it
static void share(Value v)
{
    if (v.kind == V_LIST) v.l->h.shared = true;
    else if (v.kind == V_OBJ) v.o->h.shared = true;
}

static Fn* new_fn(bool permanent)
{
    Fn* f = pool_get(&fn_pool);
    memset(f, 0, sizeof *f);
    gc_init(&f->h, G_FN, permanent);
    return f;
}

// A frame's Env: outside the heap until a closure captures it
static Env* new_env(void)
{
    Env* e = pool_get(&env_pool);
    gc_init(&e->h, G_ENV, true);
    e->h.permanent = false;
    e->parent = NULL;
    e->count = 0;
    e->extra_cap = 0;
    e->extra = NULL;
    return e;
}

static void free_object(GcObj* o)
{
    switch ((GcType)o->type)
    {
        case G_STR:
            free(o);
            break;
        case G_LIST:
        {
            List* l = (List*)o;
            if (l->base == l) free(l->items);
            pool_put(&list_pool, l);
            break;
        }
        case G_OBJ:
            free(((Obj*)o)->fields);
            free(((Obj*)o)->index);
            pool_put(&obj_pool, o);
            break;
        case G_FN:
            pool_put(&fn_pool, o);
            break;
        case G_ENV:
            free(((Env*)o)->extra);
            pool_put(&env_pool, o);
            break;
    }
}

// An Env no closure captured has nothing left that can reach it
static void release_env(Env* e)
{
    if (e && !e->h.listed) free_object(&e->h);
}

static Value* env_slot(Env* e, uint32_t k)
{
    return k < ENV_INLINE ? &e->small[k] : &e->extra[k - ENV_INLINE];
}

// Ready for a clause with n slots, none bound yet
static void env_reset(Env* e, uint32_t n)
{
    if (n > ENV_INLINE && n - ENV_INLINE > e->extra_cap)
    {
        e->extra_cap = n - ENV_INLINE;
        e->extra = xrealloc(e->extra, sizeof(Value) * e->extra_cap);
    }
    e->count = n;
    for (uint32_t k = 0; k < n; k++) env_slot(e, k)->kind = V_UNBOUND;
}

typedef VEC(GcObj*) Work;

static void work_value(Work* w, Value v)
{
    switch (v.kind)
    {
        case V_STR: VEC_PUSH(*w, &v.s->h); break;
        case V_LIST: VEC_PUSH(*w, &v.l->h); break;
        case V_OBJ: VEC_PUSH(*w, &v.o->h); break;
        case V_FN: VEC_PUSH(*w, &v.f->h); break;
        default: break;
    }
}

// Pushes the objects o holds
static void trace(GcObj const* o, Work* w)
{
    switch ((GcType)o->type)
    {
        case G_STR:
            break;
        case G_LIST:
        {
            List const* l = (List const*)o;
            if (l->base != l) VEC_PUSH(*w, (GcObj*)&l->base->h);
            else
                for (uint32_t i = 0; i < l->end; i++) work_value(w, l->items[i]);
            break;
        }
        case G_OBJ:
        {
            Obj const* x = (Obj const*)o;
            for (uint32_t i = 0; i < x->count; i++) work_value(w, x->fields[i].value);
            break;
        }
        case G_FN:
        {
            Fn const* f = (Fn const*)o;
            if (f->env) VEC_PUSH(*w, &f->env->h);
            break;
        }
        case G_ENV:
        {
            Env const* e = (Env const*)o;
            for (uint32_t i = 0; i < e->count; i++)
                work_value(w, i < ENV_INLINE ? e->small[i] : e->extra[i - ENV_INLINE]);   // unbound: not a heap kind
            if (e->parent) VEC_PUSH(*w, &e->parent->h);
            break;
        }
    }
}

// Marks everything reachable from the roots in work, then frees the rest
static void heap_collect(Work* w)
{
    while (w->len)
    {
        GcObj* o = w->items[--w->len];
        if (!o || o->marked || o->permanent) continue;
        if (!o->listed)
        {            // a frame's Env: reached only from the roots, so no cycle comes back to it
            trace(o, w);
            continue;
        }
        o->marked = true;
        trace(o, w);
    }
    size_t live = 0;
    GcObj** link = &heap.all;
    while (*link)
    {
        GcObj* o = *link;
        if (o->marked)
        {
            o->marked = false;
            live++;
            link = &o->next;
        }
        else
        {
            *link = o->next;
            free_object(o);
        }
    }
    heap.since = 0;
    heap.threshold = live > GC_MINIMUM ? live : GC_MINIMUM;   // the next collection, once the heap has doubled
}

// ---------------------------------------------------------------------------
// Equality and printing
// ---------------------------------------------------------------------------

static bool equal(Value a, Value b)
{
    if (a.kind != b.kind) return false;
    switch ((Kind)a.kind)
    {
        case V_NUM: return a.d == b.d;
        case V_BOOL: return a.b == b.b;
        case V_TAG: return a.t == b.t;
        case V_STR: return a.s->len == b.s->len && memcmp(a.s->chars, b.s->chars, a.s->len) == 0;
        case V_LIST:
        {
            List const* x = a.l;
            List const* y = b.l;
            if (x == y || (x->base == y->base && x->begin == y->begin && x->end == y->end)) return true;
            size_t n = list_len(x);
            if (n != list_len(y)) return false;
            for (size_t i = 0; i < n; i++)
                if (!equal(*list_at(x, i), *list_at(y, i))) return false;
            return true;
        }
        case V_OBJ:
        {
            Obj const* x = a.o;
            Obj const* y = b.o;
            if (x->tag != y->tag || x->count != y->count) return false;
            for (uint32_t i = 0; i < x->count; i++)
            {
                Value const* w = obj_find(y, x->fields[i].key);
                if (!w || !equal(x->fields[i].value, *w)) return false;
            }
            return true;
        }
        case V_FN: return a.f == b.f;
    }
    return false;
}

// As JavaScript prints numbers: 120, 3.14159, 0.30000000000000004, 1e+21
static void format_number(Buf* b, double d)
{
    if (isnan(d))
    {
        buf_str(b, "NaN");
        return;
    }
    if (isinf(d))
    {
        buf_str(b, d > 0 ? "Infinity" : "-Infinity");
        return;
    }
    if (d == 0)
    {
        buf_str(b, "0");
        return;
    }
    // The fewest digits that read back as the same number
    char tmp[64];
    for (int p = 0; p < 17; p++)
    {
        snprintf(tmp, sizeof tmp, "%.*e", p, d);
        if (strtod(tmp, NULL) == d) break;
    }
    char const* s = tmp;
    if (*s == '-')
    {
        buf_char(b, '-');
        s++;
    }
    char digits[32];
    int k = 0;
    for (; *s && *s != 'e'; s++)
        if (*s != '.') digits[k++] = *s;
    int e = atoi(s + 1);
    while (k > 1 && digits[k - 1] == '0') k--;
    int n = e + 1;   // where the decimal point goes, counted in digits
    if (k <= n && n <= 21)
    {
        buf_add(b, digits, (size_t)k);
        for (int i = k; i < n; i++) buf_char(b, '0');
    }
    else if (0 < n && n <= 21)
    {
        buf_add(b, digits, (size_t)n);
        buf_char(b, '.');
        buf_add(b, digits + n, (size_t)(k - n));
    }
    else if (-6 < n && n <= 0)
    {
        buf_str(b, "0.");
        for (int i = n; i < 0; i++) buf_char(b, '0');
        buf_add(b, digits, (size_t)k);
    }
    else
    {
        buf_char(b, digits[0]);
        if (k > 1)
        {
            buf_char(b, '.');
            buf_add(b, digits + 1, (size_t)(k - 1));
        }
        buf_printf(b, "e%c%d", n - 1 >= 0 ? '+' : '-', abs(n - 1));
    }
}

static void format_value(Buf* b, Value v, bool top)
{
    switch ((Kind)v.kind)
    {
        case V_STR:
            if (top)
            {
                buf_add(b, v.s->chars, v.s->len);
            }
            else
            {
                buf_char(b, '"');
                for (size_t i = 0; i < v.s->len; i++)
                {
                    char c = v.s->chars[i];
                    if (c == '"' || c == '\\') buf_char(b, '\\');
                    buf_char(b, c);
                }
                buf_char(b, '"');
            }
            return;
        case V_NUM: format_number(b, v.d); return;
        case V_BOOL: buf_str(b, v.b ? "true" : "false"); return;
        case V_TAG: buf_str(b, v.t->text); return;
        case V_LIST:
            buf_char(b, '[');
            for (size_t i = 0; i < list_len(v.l); i++)
            {
                if (i) buf_char(b, ' ');
                format_value(b, *list_at(v.l, i), false);
            }
            buf_char(b, ']');
            return;
        case V_OBJ:
        {
            buf_char(b, '(');
            bool first = true;
            if (v.o->tag)
            {
                buf_str(b, v.o->tag->text);
                first = false;
            }
            for (uint32_t i = 0; i < v.o->count; i++)
            {
                if (!first) buf_char(b, ' ');
                first = false;
                buf_str(b, v.o->fields[i].key->text);
                buf_char(b, '=');
                format_value(b, v.o->fields[i].value, false);
            }
            buf_char(b, ')');
            return;
        }
        case V_FN:
            if (v.f->name)
            {
                buf_char(b, '\'');
                buf_str(b, v.f->name);
            }
            else
            {
                buf_str(b, "{...}");
            }
            return;
    }
}

// The text of a value, owned by the caller
static char* show(Value v, bool top)
{
    Buf b = {0};
    format_value(&b, v, top);
    return buf_take(&b);
}

// ---------------------------------------------------------------------------
// Patterns and instructions
// ---------------------------------------------------------------------------

typedef struct Sub Sub;

// slot: where the value goes in the clause's Env (-1 for _); verb: bound with ' (only matches functions);
// type: a type node to match; sub: a literal, a structure or another name
struct Pattern
{
    int slot;
    bool verb;
    Node const* type;
    Sub* sub;
};
typedef struct Pattern Pattern;

typedef VEC(Pattern) Patterns;

struct SubField
{
    Name const* key;
    Pattern p;
};
typedef struct SubField SubField;

enum SubKind
{
    S_LIT,
    S_ALIAS,
    S_LIST,
    S_OBJECT
};
typedef enum SubKind SubKind;

struct Sub
{
    SubKind kind;
    Value lit;
    int alias_slot;                  // =name
    Patterns before;          // lists
    Patterns after;
    Pattern rest;                    // lists and objects
    bool has_rest;
    Tag const* tag;                  // objects
    VEC(SubField)
    fields;
};

enum Op
{
    OP_PUSH,
    OP_LOCAL,
    OP_WORD,
    OP_QLOCAL,
    OP_QNAME,
    OP_APPLY,
    OP_ACCESS,
    OP_SPREAD,
    OP_MARK,
    OP_LIST,
    OP_OBJ_BEGIN,
    OP_OBJ_SPREAD,
    OP_OBJ_TAG,
    OP_FIELD,
    OP_OBJ_END,
    OP_CLOSURE,
    OP_BIND
};
typedef enum Op Op;

struct Ins
{
    Op op;
    Pos at;
    Value value;                 // Push
    Name const* sym;             // Local, Word, QLocal, QName, Access, Field: the name
    Clauses* clauses;            // Closure
    Patterns* bind;              // Bind: the patterns after ->, matched against the top values
    uint32_t depth;        // Local, QLocal: how many Envs up the name is bound, and its slot there
    uint32_t slot;
    bool verb;                   // Local, QLocal: bound with '
    bool move;                   // Local: the last read of the name, which hands the value over instead of sharing it
};
typedef struct Ins Ins;

typedef VEC(Ins) Code;
typedef VEC(Name const*) NameList;

struct Clause
{
    size_t index;                // its place among its function's clauses
    signed char* order;          // cached comparisons with the other clauses, by index
    size_t order_len;
    size_t arity;
    Patterns patterns;
    int eq_count;                // repeated names: each repetition is an equality, more specific
    uint32_t slots;              // the size of its Env: a slot per name it binds
    int rec_slot;                // a literal's clause: where rec goes (-1 if it has none)
    Code code;
    Pos at;
};
typedef struct Clause Clause;

typedef VEC(Clause const*) ClauseRefs;

// Clauses indexed by their literals. For a function whose clauses all take the same number of inputs, the index
// picks the input where most clauses have a literal, and groups the clauses by it. Each group keeps, in their
// original order, the clauses with that literal and those with no literal there; a value with no group tries those.
struct Bucket
{
    Value key;
    ClauseRefs group;
};
typedef struct Bucket Bucket;

struct ClauseIndex
{
    size_t arity;
    size_t position;
    VEC(Bucket)
    buckets;
    ClauseRefs generic;
};
typedef struct ClauseIndex ClauseIndex;

struct Clauses
{
    Clause* items;
    size_t len;
    size_t cap;
    bool captures;               // a literal's: it uses a name bound around it, so keeps the Env it's made in
    bool indexed;                // the index was worked out (it may not be worth having)
    ClauseIndex* index;
};

static Name* REC;

// Literals in the code are permanent; one made while running (a literal type being matched) is collectable
static bool literal_value(Node const* n, bool permanent, Value* out)
{
    switch (n->kind)
    {
        case N_NUMBER: *out = num_value(strtod(n->text, NULL)); return true;
        case N_STRING: *out = str_value(new_str(n->text + 1, strlen(n->text) - 2, permanent)); return true;
        case N_BOOL: *out = bool_value(strcmp(n->text, "true") == 0); return true;
        case N_TAG: *out = tag_value(intern(n->text)); return true;
        default: return false;
    }
}

// ---------------------------------------------------------------------------
// Scopes: every name is resolved while compiling, to a slot in the Env of its clause or of one around it
// ---------------------------------------------------------------------------

// The names one clause binds, by slot. Scopes nest as literals do.
struct Scope
{
    NameList names;
    VEC(bool)
    verbs;
    VEC(bool)
    captured;          // read by a literal inside the clause: every read shares the value
    Node const* arrow;           // while compiling -> : the names before fresh can't be bound again
    size_t fresh;
    int eq_count;                // names bound again: each repetition is an equality
    Clauses* owner;              // the literal the clause belongs to (null at the top level)
    struct Scope* parent;
};
typedef struct Scope Scope;

static int scope_find(Scope const* s, Name const* name)
{
    for (size_t k = 0; k < s->names.len; k++)
        if (s->names.items[k] == name) return (int)k;
    return -1;
}

// The slot for a name a pattern binds: a name bound again in the same clause means the same value
static int scope_bind(Scope* s, Name const* name, bool verb)
{
    int slot = scope_find(s, name);
    if (slot >= 0 && s->arrow && (size_t)slot < s->fresh)
        fail(s->arrow, "%s is already bound in this clause, so -> can't bind it again", name->text);
    if (slot >= 0)
    {
        s->eq_count++;
        return slot;
    }
    VEC_PUSH(s->names, name);
    VEC_PUSH(s->verbs, verb);
    VEC_PUSH(s->captured, false);
    return (int)s->names.len - 1;
}

// The names -> bound inside a builder end with it: their slots stay, but no name finds them
static void scope_hide(Scope* s, size_t from)
{
    for (size_t k = from; k < s->names.len; k++) s->names.items[k] = NULL;
}

// Where a name used in a body is bound: how many Envs up, and in which slot. False for a global.
// Each literal the name crosses on the way out uses a name bound around it, so it keeps the Env it's made in.
static bool resolve(Scope const* s, Name const* name, Ins* i)
{
    uint32_t depth = 0;
    for (Scope const* t = s; t; t = t->parent, depth++)
    {
        int k = scope_find(t, name);
        if (k < 0) continue;
        for (Scope const* u = s; u != t; u = u->parent) u->owner->captures = true;
        if (t != s) ((Scope*)t)->captured.items[k] = true;
        i->depth = depth;
        i->slot = (uint32_t)k;
        i->verb = t->verbs.items[k];
        return true;
    }
    return false;
}

// ---------------------------------------------------------------------------
// Compiling patterns
// ---------------------------------------------------------------------------

static Sub* compile_sub(Node const* v, Scope* s);

static Pattern compile_pattern(Node const* item, Scope* s)
{
    Pattern p = {-1, false, item->a, NULL};
    Name const* name = NULL;
    if (item->text)
    {
        if (item->text[0] == '\'')
        {
            name = intern(item->text + 1);
            p.verb = true;
        }
        else if (strcmp(item->text, "_") != 0)
        {
            name = intern(item->text);
        }
    }
    if (item->b) p.sub = compile_sub(item->b, s);
    if (name) p.slot = scope_bind(s, name, p.verb);
    return p;
}

static Sub* compile_sub(Node const* v, Scope* s)
{
    Value lit;
    if (literal_value(v, true, &lit))
    {
        Sub* sub = xcalloc(sizeof(Sub));
        sub->kind = S_LIT;
        sub->lit = lit;
        return sub;
    }
    switch (v->kind)
    {
        case N_ANY:
            return NULL;
        case N_NAME:
        {               // =name: binds the same value under another name
            Sub* sub = xcalloc(sizeof(Sub));
            sub->kind = S_ALIAS;
            sub->alias_slot = scope_bind(s, intern(v->text), false);
            return sub;
        }
        case N_LIST:
        {
            Sub* sub = xcalloc(sizeof(Sub));
            sub->kind = S_LIST;
            for (int i = 0; i < v->count; i++)
            {
                Node const* kid = v->kids[i];
                if (kid->kind == N_REPEAT)
                {
                    if (sub->has_rest) fail(kid, "a list pattern can have only one ...");
                    sub->has_rest = true;
                    sub->rest = compile_pattern(kid->a, s);
                }
                else if (sub->has_rest)
                {
                    VEC_PUSH(sub->after, compile_pattern(kid, s));
                }
                else
                {
                    VEC_PUSH(sub->before, compile_pattern(kid, s));
                }
            }
            return sub;
        }
        case N_OBJECT:
        {
            Sub* sub = xcalloc(sizeof(Sub));
            sub->kind = S_OBJECT;
            for (int i = 0; i < v->count; i++)
            {
                Node const* kid = v->kids[i];
                if (kid->kind == N_REPEAT)
                {
                    if (sub->has_rest) fail(kid, "an object pattern can have only one ...");
                    sub->has_rest = true;
                    sub->rest = compile_pattern(kid->a, s);
                }
                else if (!kid->text && kid->b && kid->b->kind == N_TAG)
                {
                    sub->tag = intern(kid->b->text);
                }
                else if (kid->text && strcmp(kid->text, "_") != 0 && kid->text[0] != '\'')
                {
                    // (x): key x, bound to x; (x=p): bound to p; (x=0), (pos=(...)): the field must match
                    Name const* key = intern(kid->text);
                    Name const* name = key;
                    Pattern p = {-1, false, kid->a, NULL};
                    if (kid->b && kid->b->kind == N_NAME)
                    {
                        name = intern(kid->b->text);
                    }
                    else if (kid->b)
                    {
                        name = NULL;
                        p.sub = compile_sub(kid->b, s);
                    }
                    if (name) p.slot = scope_bind(s, name, false);
                    for (size_t f = 0; f < sub->fields.len; f++)
                        if (sub->fields.items[f].key == key) fail(kid, "the key %s appears twice", kid->text);
                    SubField field = {key, p};
                    VEC_PUSH(sub->fields, field);
                }
                else
                {
                    fail(kid, "an object pattern holds keys, a tag and one ...");
                }
            }
            return sub;
        }
        default:
            fail(v, "this kind of pattern isn't supported yet");
            return NULL;
    }
}

// ---------------------------------------------------------------------------
// Compiling bodies to instructions
// ---------------------------------------------------------------------------

static void compile_expr(Node const* n, Code* code, Scope* s);

static bool name_listed(NameList const* list, Name const* name)
{
    for (size_t i = 0; i < list->len; i++)
        if (list->items[i] == name) return true;
    return false;
}

// literal: the clause belongs to a function literal, so it binds rec
static Clause compile_clause(Node* const* items, int count, Node* const* body, int body_count, Node const* at,
                             Scope* parent, Clauses* owner, bool literal)
{
    Clause c = {0};
    Scope s = {0};
    s.parent = parent;
    s.owner = owner;
    for (int i = 0; i < count; i++) VEC_PUSH(c.patterns, compile_pattern(items[i], &s));
    c.arity = c.patterns.len;
    c.eq_count = s.eq_count;
    c.rec_slot = literal && scope_find(&s, REC) < 0 ? scope_bind(&s, REC, true) : -1;   // a pattern's rec wins
    for (int i = 0; i < body_count; i++) compile_expr(body[i], &c.code, &s);
    c.slots = (uint32_t)s.names.len;
    // The last read of each name moves the value: the body is straight-line code, so nothing reads it after
    for (uint32_t k = 0; k < c.slots; k++)
    {
        if (s.captured.items[k]) continue;
        for (size_t j = c.code.len; j-- > 0;)
        {
            Ins* x = &c.code.items[j];
            if (x->op == OP_LOCAL && x->depth == 0 && x->slot == k)
            {
                x->move = true;
                break;
            }
        }
    }
    c.at = (Pos){at->line, at->col};
    free(s.names.items);
    free(s.verbs.items);
    free(s.captured.items);
    return c;
}

static Ins ins(Op op, Node const* n)
{
    Ins i = {0};
    i.op = op;
    i.at = (Pos){n->line, n->col};
    return i;
}

static Ins named(Op op, Node const* n, char const* name)
{
    Ins i = ins(op, n);
    i.sym = intern(name);
    return i;
}

// A name in a body: a local (pushed, or called if it's a verb) or a global verb
static void compile_word(Node const* n, char const* name, Code* code, Scope* s)
{
    Ins i = named(OP_WORD, n, name);
    if (resolve(s, i.sym, &i)) i.op = OP_LOCAL;
    VEC_PUSH(*code, i);
}

static void push_clause(Clauses* clauses, Clause c)
{
    if (clauses->len == clauses->cap)
    {
        clauses->cap = clauses->cap ? clauses->cap * 2 : 4;
        clauses->items = xrealloc(clauses->items, sizeof(Clause) * clauses->cap);
    }
    c.index = clauses->len;
    clauses->items[clauses->len++] = c;
    clauses->indexed = false;        // the index, if any, is worked out again
    clauses->index = NULL;
}

static Clauses* compile_function(Node const* n, Scope* parent, bool literal)
{
    Clauses* clauses = xcalloc(sizeof(Clauses));
    if (n->kind == N_BLOCK)
    {
        push_clause(clauses, compile_clause(NULL, 0, n->kids, n->count, n, parent, clauses, literal));
    }
    else
    {
        for (int i = 0; i < n->count; i++)
        {
            Node const* c = n->kids[i];
            push_clause(clauses, compile_clause(c->a->kids, c->a->count, c->b->kids, c->b->count, c, parent, clauses, literal));
        }
    }
    return clauses;
}

// (tag  spreads...  key= code  name...  key= code ...)
// Before the first key: code that leaves the tag, and computed spreads (code then ...). Written keys win over
// spreads wherever they are, and between spreads the later one wins.
static void compile_object_builder(Node const* n, Code* code, Scope* s)
{
    VEC_PUSH(*code, ins(OP_OBJ_BEGIN, n));
    bool before = true;
    NameList keys = {0};
    for (int k = 0; k < n->count; k++)
    {
        Node const* kid = n->kids[k];
        if (kid->kind == N_FIELD)
        {
            Name const* key = intern(kid->text);
            if (name_listed(&keys, key)) fail(kid, "the key %s appears twice", kid->text);
            VEC_PUSH(keys, key);
            if (before) VEC_PUSH(*code, ins(OP_OBJ_TAG, kid));
            before = false;
            for (int j = 0; j < kid->count; j++) compile_expr(kid->kids[j], code, s);
            VEC_PUSH(*code, named(OP_FIELD, kid, kid->text));
        }
        else if (kid->kind == N_SPREAD)
        {
            if (kid->a) compile_word(kid->a, kid->a->text, code, s);
            VEC_PUSH(*code, ins(OP_OBJ_SPREAD, kid));
        }
        else
        {
            compile_expr(kid, code, s);
        }
    }
    free(keys.items);
    if (before) VEC_PUSH(*code, ins(OP_OBJ_TAG, n));
    VEC_PUSH(*code, ins(OP_OBJ_END, n));
}

static void compile_expr(Node const* n, Code* code, Scope* s)
{
    Value lit;
    if (literal_value(n, true, &lit))
    {
        Ins i = ins(OP_PUSH, n);
        i.value = lit;
        VEC_PUSH(*code, i);
        return;
    }
    switch (n->kind)
    {
        case N_NAME:
            if (strcmp(n->text, ".") == 0) VEC_PUSH(*code, ins(OP_APPLY, n));
            else compile_word(n, n->text, code, s);
            return;
        case N_QNAME:
        {              // 'name: a local verb, a global one, an accessor ('.x) or apply ('.)
            Ins i = named(OP_QNAME, n, n->text + 1);
            if (n->text[1] != '.' && resolve(s, i.sym, &i)) i.op = OP_QLOCAL;
            VEC_PUSH(*code, i);
            return;
        }
        case N_ACCESS:
            VEC_PUSH(*code, named(OP_ACCESS, n, n->text + 1));
            return;
        case N_SPREAD:
            VEC_PUSH(*code, ins(OP_SPREAD, n));
            return;
        case N_LIST:
        {
            size_t names = s->names.len;
            VEC_PUSH(*code, ins(OP_MARK, n));
            for (int k = 0; k < n->count; k++) compile_expr(n->kids[k], code, s);
            VEC_PUSH(*code, ins(OP_LIST, n));
            scope_hide(s, names);
            return;
        }
        case N_OBJECT:
        {
            size_t names = s->names.len;
            compile_object_builder(n, code, s);
            scope_hide(s, names);
            return;
        }
        case N_BIND:
        {               // the values go into new slots of this clause's Env: no closure, no call
            Ins i = ins(OP_BIND, n);
            i.bind = xcalloc(sizeof(Patterns));
            s->arrow = n;
            s->fresh = s->names.len;
            for (int k = 0; k < n->count; k++) VEC_PUSH(*i.bind, compile_pattern(n->kids[k], s));
            s->arrow = NULL;
            VEC_PUSH(*code, i);
            return;
        }
        case N_FUNC:
        case N_BLOCK:
        {
            Ins i = ins(OP_CLOSURE, n);
            i.clauses = compile_function(n, s, true);
            VEC_PUSH(*code, i);
            return;
        }
        case N_TYPED:                // :type=value: the type is a promise
            compile_expr(n->b, code, s);
            return;
        default:
            fail(n, "this can't be run yet");
    }
}

// ---------------------------------------------------------------------------
// Specificity: of the clauses that match, the most specific runs
// ---------------------------------------------------------------------------
// Comparisons give 1 (more specific), -1 (less), 0 (the same) or INC (incomparable).

#define INC 2

// Combines comparisons: more specific in one place and less in another is incomparable
struct Acc
{
    bool more;
    bool less;
    bool inc;
};
typedef struct Acc Acc;

static void acc_add(Acc* a, int r)
{
    if (r == INC) a->inc = true;
    else if (r > 0) a->more = true;
    else if (r < 0) a->less = true;
}

static int acc_result(Acc a)
{
    if (a.inc || (a.more && a.less)) return INC;
    return a.more ? 1 : a.less ? -1
                               : 0;
}

static bool is_lit(Pattern const* p)
{
    return p->sub && p->sub->kind == S_LIT;
}

static int cmp_sub(Sub const* a, Sub const* b);
static int cmp_type(Node const* a, Node const* b);

static int cmp_pattern(Pattern const* p, Pattern const* q)
{
    // A literal is a single value: more specific than anything else that matched it
    if (is_lit(p) || is_lit(q)) return is_lit(p) && is_lit(q) ? 0 : is_lit(p) ? 1
                                                                              : -1;
    Acc a = {0};
    acc_add(&a, cmp_sub(p->sub, q->sub));
    acc_add(&a, cmp_type(p->type, q->type));
    acc_add(&a, p->verb == q->verb ? 0 : p->verb ? 1
                                                 : -1);
    return acc_result(a);
}

static int cmp_list(Sub const* a, Sub const* b)
{
    if (a->after.len || b->after.len) return INC;
    size_t fa = a->before.len;
    size_t fb = b->before.len;
    Acc r = {0};
    for (size_t i = 0; i < fa && i < fb; i++) acc_add(&r, cmp_pattern(&a->before.items[i], &b->before.items[i]));
    // Extra fixed items are more specific than the other's rest, unless that rest is typed and they aren't:
    // [x xs...] against [x:number...] is incomparable
    if (fa > fb)
    {
        acc_add(&r, 1);
        for (size_t i = fb; i < fa; i++)
            if (b->has_rest) acc_add(&r, cmp_pattern(&a->before.items[i], &b->rest));
    }
    else if (fa < fb)
    {
        acc_add(&r, -1);
        for (size_t i = fa; i < fb; i++)
            if (a->has_rest) acc_add(&r, cmp_pattern(&a->rest, &b->before.items[i]));
    }
    else if (a->has_rest != b->has_rest)
    {
        acc_add(&r, a->has_rest ? -1 : 1);     // [i] is more specific than [i is...]
    }
    if (a->has_rest && b->has_rest) acc_add(&r, cmp_pattern(&a->rest, &b->rest));
    return acc_result(r);
}

static Pattern const* sub_field(Sub const* s, Name const* key)
{
    for (size_t i = 0; i < s->fields.len; i++)
        if (s->fields.items[i].key == key) return &s->fields.items[i].p;
    return NULL;
}

static int cmp_object(Sub const* a, Sub const* b)
{
    Acc r = {0};
    if (a->tag != b->tag) acc_add(&r, !b->tag ? 1 : !a->tag ? -1
                                                            : INC);
    for (size_t i = 0; i < a->fields.len; i++)
    {
        Pattern const* q = sub_field(b, a->fields.items[i].key);
        acc_add(&r, q ? cmp_pattern(&a->fields.items[i].p, q) : 1);
    }
    for (size_t i = 0; i < b->fields.len; i++)
        if (!sub_field(a, b->fields.items[i].key)) acc_add(&r, -1);
    if (a->has_rest != b->has_rest) acc_add(&r, a->has_rest ? -1 : 1);
    return acc_result(r);
}

static int cmp_sub(Sub const* a, Sub const* b)
{
    if (a && a->kind == S_ALIAS) a = NULL;
    if (b && b->kind == S_ALIAS) b = NULL;
    if (!a && !b) return 0;
    if (!b) return 1;
    if (!a) return -1;
    if (a->kind == S_LIST && b->kind == S_LIST) return cmp_list(a, b);
    if (a->kind == S_OBJECT && b->kind == S_OBJECT) return cmp_object(a, b);
    return INC;
}

static bool same_text(char const* a, char const* b)
{
    if (!a || !b) return (!a || !*a) && (!b || !*b);
    return strcmp(a, b) == 0;
}

static bool same_type(Node const* a, Node const* b)
{
    if (!a || !b) return a == b;
    if (a->kind != b->kind || !same_text(a->text, b->text) || a->count != b->count) return false;
    if (!same_type(a->a, b->a) || !same_type(a->b, b->b)) return false;
    for (int i = 0; i < a->count; i++)
        if (!same_type(a->kids[i], b->kids[i])) return false;
    return true;
}

static bool union_has(Node const* u, Node const* t)
{
    if (u->kind != N_TUNION) return false;
    for (int i = 0; i < u->count; i++)
        if (same_type(u->kids[i], t)) return true;
    return false;
}

static int cmp_type(Node const* a, Node const* b)
{
    if (!a && !b) return 0;
    if (!b) return 1;
    if (!a) return -1;
    if (same_type(a, b)) return 0;
    if (union_has(b, a)) return 1;
    if (union_has(a, b)) return -1;
    return INC;
}

static int cmp_clause_uncached(Clause const* a, Clause const* b)
{
    if (a->arity != b->arity) return INC;
    Acc r = {0};
    for (size_t i = 0; i < a->arity; i++) acc_add(&r, cmp_pattern(&a->patterns.items[i], &b->patterns.items[i]));
    acc_add(&r, a->eq_count > b->eq_count ? 1 : a->eq_count < b->eq_count ? -1
                                                                          : 0);
    return acc_result(r);
}

// Two clauses always compare the same way, so each comparison is worked out once
static int cmp_clause(Clause const* a, Clause const* b)
{
    enum
    {
        UNKNOWN = 3
    };
    Clause* ma = (Clause*)a;
    if (ma->order_len <= b->index)
    {
        size_t len = b->index + 1;
        ma->order = xrealloc(ma->order, len);
        for (size_t i = ma->order_len; i < len; i++) ma->order[i] = UNKNOWN;
        ma->order_len = len;
    }
    if (ma->order[b->index] == UNKNOWN) ma->order[b->index] = (signed char)cmp_clause_uncached(a, b);
    return ma->order[b->index];
}

// ---------------------------------------------------------------------------
// Types at runtime: a matcher checks everything bounded by the type, without iterating over repetitions
// ---------------------------------------------------------------------------

struct TypeField
{
    Name const* key;
    Node const* type;
};
typedef struct TypeField TypeField;

struct ObjType
{
    Tag const* tag;
    VEC(TypeField)
    fields;
    bool has_rest;
};
typedef struct ObjType ObjType;

// Object types, worked out once per type node: a table keyed by the node
static struct
{
    Node const** keys;
    ObjType** values;
    size_t cap;
    size_t count;
} object_types;

static size_t hash_ptr(void const* p)
{
    uintptr_t x = (uintptr_t)p;
    x ^= x >> 33;
    x *= 0xff51afd7ed558ccdULL;
    x ^= x >> 33;
    return (size_t)x;
}

static void object_types_put(Node const* key, ObjType* value)
{
    if (object_types.count * 2 >= object_types.cap)
    {
        size_t cap = object_types.cap ? object_types.cap * 2 : 64;
        Node const** keys = xcalloc(sizeof(Node*) * cap);
        ObjType** values = xcalloc(sizeof(ObjType*) * cap);
        for (size_t i = 0; i < object_types.cap; i++)
        {
            if (!object_types.keys[i]) continue;
            size_t j = hash_ptr(object_types.keys[i]) & (cap - 1);
            while (keys[j]) j = (j + 1) & (cap - 1);
            keys[j] = object_types.keys[i];
            values[j] = object_types.values[i];
        }
        free(object_types.keys);
        free(object_types.values);
        object_types.keys = keys;
        object_types.values = values;
        object_types.cap = cap;
    }
    size_t j = hash_ptr(key) & (object_types.cap - 1);
    while (object_types.keys[j]) j = (j + 1) & (object_types.cap - 1);
    object_types.keys[j] = key;
    object_types.values[j] = value;
    object_types.count++;
}

static ObjType const* object_type(Node const* t)
{
    if (object_types.cap)
    {
        for (size_t j = hash_ptr(t) & (object_types.cap - 1); object_types.keys[j]; j = (j + 1) & (object_types.cap - 1))
            if (object_types.keys[j] == t) return object_types.values[j];
    }
    ObjType* o = xcalloc(sizeof(ObjType));
    for (int i = 0; i < t->count; i++)
    {
        Node const* kid = t->kids[i];
        if (kid->kind == N_REPEAT)
        {
            o->has_rest = true;
        }
        else if (!kid->text && kid->b && kid->b->kind == N_TAG)
        {
            o->tag = intern(kid->b->text);
        }
        else if (kid->text)
        {
            TypeField f = {intern(kid->text), kid->a};
            VEC_PUSH(o->fields, f);
        }
    }
    object_types_put(t, o);
    return o;
}

static bool match_type(Node const* t, Value v, int depth)
{
    switch (t->kind)
    {
        case N_TNAME:
        {
            char const* name = t->text;
            if (strcmp(name, "number") == 0) return v.kind == V_NUM;
            if (strcmp(name, "string") == 0) return v.kind == V_STR;
            if (strcmp(name, "boolean") == 0) return v.kind == V_BOOL;
            if (strcmp(name, "_") == 0 || strcmp(name, "type") == 0) return true;
            Node const* alias = intern(name)->alias;   // a recursive alias is checked one level deep
            if (alias) return depth > 0 || match_type(alias, v, depth + 1);
            return true;                                // a type variable: it only exists before running
        }
        case N_TLITERAL:
        {
            Value lit;
            return literal_value(t->a, false, &lit) && equal(lit, v);
        }
        case N_TUNION:
            for (int i = 0; i < t->count; i++)
                if (match_type(t->kids[i], v, depth)) return true;
            return false;
        case N_TLIST:
        {
            if (v.kind != V_LIST) return false;
            List const* l = v.l;
            size_t n = list_len(l);
            size_t count = (size_t)t->count;
            size_t r = count;
            for (size_t i = 0; i < count; i++)
                if (t->kids[i]->kind == N_REPEAT)
                {
                    r = i;
                    break;
                }
            if (r == count)
            {
                if (n != count) return false;
                for (size_t i = 0; i < count; i++)
                    if (!match_type(t->kids[i], *list_at(l, i), depth)) return false;
                return true;
            }
            size_t after = count - r - 1;
            if (n < count - 1) return false;
            for (size_t i = 0; i < r; i++)
                if (!match_type(t->kids[i], *list_at(l, i), depth)) return false;
            for (size_t i = 0; i < after; i++)
                if (!match_type(t->kids[r + 1 + i], *list_at(l, n - after + i), depth)) return false;
            return true;
        }
        case N_TOBJECT:
        {
            if (v.kind != V_OBJ) return false;
            Obj const* o = v.o;
            ObjType const* ot = object_type(t);
            if (ot->tag ? o->tag != ot->tag : o->tag && !ot->has_rest) return false;
            for (size_t i = 0; i < ot->fields.len; i++)
            {
                Value const* x = obj_find(o, ot->fields.items[i].key);
                if (!x) return false;
                if (ot->fields.items[i].type && !match_type(ot->fields.items[i].type, *x, depth)) return false;
            }
            return ot->has_rest || o->count == ot->fields.len;
        }
        case N_TFUNC:
            return v.kind == V_FN;
        default:
            return false;
    }
}

// ---------------------------------------------------------------------------
// The VM's state
// ---------------------------------------------------------------------------

struct Frame
{
    Ins* code;
    size_t len;
    size_t ip;
    Env* env;
};
typedef struct Frame Frame;

struct Builder
{
    Tag const* tag;
    Tag const* spread_tag;
    Obj* base;                   // what the spreads add up to: the first one itself when no one else sees it, or a copy
    Fields fields;               // the written keys, which win over spreads wherever they are
};
typedef struct Builder Builder;

struct Match
{
    Clause const* clause;
    Env* env;
};
typedef struct Match Match;

static VEC(Value) stack;
static size_t floor_;
static VEC(size_t) marks;
static VEC(Builder) builders;        // kept when popped, to reuse their memory
static VEC(Frame) frames;
static VEC(Match) others;            // invoke's: the matching clauses, when more than one matches
static Fn* apply_fn;
static Clauses no_clauses;
static Pos current = {1, 1};
static Env* pending;                 // the Env the next clause tried binds into

static Value pop(Pos at)
{
    if (stack.len <= floor_)
        error(at, stack.len == 0 ? "the stack is empty" : "this takes a value from below the builder's mark");
    return stack.items[--stack.len];
}

static void grow_stack(void)
{
    VEC_GROW(stack);
}

// Inline, so a value goes from registers to the stack: through a copy in memory, the copy is read back right after
// it's written, field by field, and the CPU stalls until the writes land
static inline void push(Value v)
{
    if (stack.len == stack.cap) grow_stack();
    stack.items[stack.len++] = v;
}

static Value const* field(Value o, Name const* key, Pos at)
{
    if (o.kind != V_OBJ) error(at, ".%s needs an object, found %s", key->text, show(o, false));
    Value const* v = obj_find(o.o, key);
    if (!v) error(at, "%s has no %s", show(o, false), key->text);
    return v;
}

static void set_field(Fields* fields, Name const* key, Value v)
{
    for (size_t i = 0; i < fields->len; i++)
    {
        if (fields->items[i].key == key)
        {
            fields->items[i].value = v;
            return;
        }
    }
    Field f = {key, v};
    VEC_PUSH(*fields, f);
}

// ---------------------------------------------------------------------------
// Natives: the C side of the prelude's (#native lib= name=) clauses
// ---------------------------------------------------------------------------

#define NUMBERS(name, expr)                                                   \
    static int name(const Value* a, Value* out, const void* data)             \
    {                                                                         \
        (void)data;                                                           \
        if (a[0].kind != V_NUM || a[1].kind != V_NUM) return NATIVE_NO_MATCH; \
        double x = a[0].d;                                                    \
        double y = a[1].d;                                                    \
        *out = num_value(expr);                                               \
        return NATIVE_VALUE;                                                  \
    }

NUMBERS(native_sub, x - y)
NUMBERS(native_mul, x* y)
NUMBERS(native_div, x / y)
NUMBERS(native_mod, fmod(x, y))

static int compare_str(Str const* a, Str const* b)
{
    size_t n = a->len < b->len ? a->len : b->len;
    int c = memcmp(a->chars, b->chars, n);
    if (c) return c;
    return a->len < b->len ? -1 : a->len > b->len ? 1
                                                  : 0;
}

// Numbers or strings, in order
#define ORDERED(name, op)                                                                                       \
    static int name(const Value* a, Value* out, const void* data)                                               \
    {                                                                                                           \
        (void)data;                                                                                             \
        if (a[0].kind == V_NUM && a[1].kind == V_NUM) *out = bool_value(a[0].d op a[1].d);                      \
        else if (a[0].kind == V_STR && a[1].kind == V_STR) *out = bool_value(compare_str(a[0].s, a[1].s) op 0); \
        else return NATIVE_NO_MATCH;                                                                            \
        return NATIVE_VALUE;                                                                                    \
    }

ORDERED(native_lt, <)
ORDERED(native_gt, >)
ORDERED(native_le, <=)
ORDERED(native_ge, >=)

static int native_add(Value const* a, Value* out, void const* data)
{
    (void)data;
    if (a[0].kind == V_NUM && a[1].kind == V_NUM)
    {
        *out = num_value(a[0].d + a[1].d);
    }
    else if (a[0].kind == V_STR && a[1].kind == V_STR)
    {
        Str* s = new_str(a[0].s->chars, a[0].s->len + a[1].s->len, false);
        memcpy(s->chars + a[0].s->len, a[1].s->chars, a[1].s->len);
        s->chars[s->len] = 0;
        *out = str_value(s);
    }
    else
    {
        return NATIVE_NO_MATCH;
    }
    return NATIVE_VALUE;
}

static int native_eq(Value const* a, Value* out, void const* data)
{
    (void)data;
    *out = bool_value(equal(a[0], a[1]));
    return NATIVE_VALUE;
}

static int native_ne(Value const* a, Value* out, void const* data)
{
    (void)data;
    *out = bool_value(!equal(a[0], a[1]));
    return NATIVE_VALUE;
}

static int native_to_string(Value const* a, Value* out, void const* data)
{
    (void)data;
    char* s = show(a[0], true);
    *out = str_value(new_str(s, strlen(s), false));
    free(s);
    return NATIVE_VALUE;
}

// get, set, has, keys, remove: a list is a table from indices to values and an object one from strings to values,
// so one verb works on both. Every value inside a list or an object is already shared, so reading one out needs no
// marking, and one put in is marked. An update is in place when no one else sees the list or object.

// The list's index i, or NULL
static Value const* list_slot(List const* l, Value i)
{
    if (i.kind != V_NUM) return NULL;
    double d = i.d;
    if (d < 0 || d >= (double)list_len(l) || d != floor(d)) return NULL;
    return list_at(l, (size_t)d);
}

// The object's value at the key, or NULL
static Value const* obj_slot(Obj const* o, Value key)
{
    if (key.kind != V_STR) return NULL;
    Name const* k = find_name(key.s->chars, key.s->len);
    return k ? obj_find(o, k) : NULL;
}

// a b range: [a a+1 ... ] while below b, made in one step
static int native_range(Value const* a, Value* out, void const* data)
{
    (void)data;
    if (a[0].kind != V_NUM || a[1].kind != V_NUM) return NATIVE_NO_MATCH;
    double from = a[0].d;
    double to = a[1].d;
    double count = to > from ? ceil(to - from) : 0;
    if (count > 4e9) return NATIVE_NO_MATCH;
    size_t n = (size_t)count;
    Value* items = xmalloc(sizeof(Value) * (n ? n : 1));
    for (size_t k = 0; k < n; k++) items[k] = num_value(from + (double)k);
    *out = list_value(new_list(items, n));
    return NATIVE_VALUE;
}

// l i get, o k get: the value there, or #none
static int native_get(Value const* a, Value* out, void const* data)
{
    (void)data;
    Value const* v;
    if (a[0].kind == V_LIST && a[1].kind == V_NUM) v = list_slot(a[0].l, a[1]);
    else if (a[0].kind == V_OBJ && a[1].kind == V_STR) v = obj_slot(a[0].o, a[1]);
    else return NATIVE_NO_MATCH;
    *out = v ? *v : tag_value(intern("#none"));
    return NATIVE_VALUE;
}

// l i v set: the list with its index i replaced, which must be in it. o k v set: the object with the key k added or
// replaced, as (o... k= v) does.
static int native_set(Value const* a, Value* out, void const* data)
{
    (void)data;
    if (a[0].kind == V_LIST)
    {
        List const* l = a[0].l;
        Value const* slot = list_slot(l, a[1]);
        if (!slot) return NATIVE_NO_MATCH;
        size_t i = (size_t)(slot - list_at(l, 0));
        size_t n = list_len(l);
        share(a[2]);
        if (l->base == l && !l->h.shared)
        {       // no one else sees it: in place, and the result is the list itself
            l->items[i] = a[2];
            return NATIVE_VALUE;
        }
        Value* items = xmalloc(sizeof(Value) * n);
        memcpy(items, list_at(l, 0), sizeof(Value) * n);
        items[i] = a[2];
        *out = list_value(new_list(items, n));
        return NATIVE_VALUE;
    }
    if (a[0].kind != V_OBJ || a[1].kind != V_STR) return NATIVE_NO_MATCH;
    Obj* o = a[0].o;
    share(a[2]);
    if (o->h.shared) o = obj_copy(o);
    obj_set(o, intern_n(a[1].s->chars, a[1].s->len), a[2]);
    *out = obj_value(o);
    return NATIVE_VALUE;
}

// l i has, o k has: whether there's a value there
static int native_has(Value const* a, Value* out, void const* data)
{
    (void)data;
    if (a[0].kind == V_LIST && a[1].kind == V_NUM) *out = bool_value(list_slot(a[0].l, a[1]) != NULL);
    else if (a[0].kind == V_OBJ && a[1].kind == V_STR) *out = bool_value(obj_slot(a[0].o, a[1]) != NULL);
    else return NATIVE_NO_MATCH;
    return NATIVE_VALUE;
}

static int compare_keys(void const* x, void const* y)
{
    Name const* a = *(Name const* const*)x;
    Name const* b = *(Name const* const*)y;
    int c = memcmp(a->text, b->text, a->len < b->len ? a->len : b->len);
    return c ? c : (a->len > b->len) - (a->len < b->len);
}

// o keys: the object's keys, as strings, sorted by their bytes. An object is a set of keys, so equal objects give
// equal lists; the order they were written in is only how show prints them.
static int native_keys(Value const* a, Value* out, void const* data)
{
    (void)data;
    if (a[0].kind != V_OBJ) return NATIVE_NO_MATCH;
    Obj const* o = a[0].o;
    Name const** sorted = xmalloc(sizeof(Name*) * (o->count ? o->count : 1));
    for (uint32_t i = 0; i < o->count; i++) sorted[i] = o->fields[i].key;
    qsort(sorted, o->count, sizeof(Name*), compare_keys);
    Value* items = xmalloc(sizeof(Value) * (o->count ? o->count : 1));
    for (uint32_t i = 0; i < o->count; i++) items[i] = str_value(new_str(sorted[i]->text, sorted[i]->len, false));
    free(sorted);
    *out = list_value(new_list(items, o->count));
    return NATIVE_VALUE;
}

static int compare_fields(void const* x, void const* y)
{
    return compare_keys(&((Field const*)x)->key, &((Field const*)y)->key);
}

// o sort: the same object with its keys in sorted order, the order keys gives. It's == to o: the order is only how
// show prints it, so this makes equal objects print the same.
static int native_sort(Value const* a, Value* out, void const* data)
{
    (void)data;
    if (a[0].kind != V_OBJ) return NATIVE_NO_MATCH;
    Obj* o = a[0].o;
    if (o->h.shared) o = obj_copy(o);
    qsort(o->fields, o->count, sizeof(Field), compare_fields);
    if (o->index) obj_reindex(o);                   // the fields moved
    *out = obj_value(o);
    return NATIVE_VALUE;
}

// o k remove: the object without the key k, the same object if it hasn't got it
static int native_remove(Value const* a, Value* out, void const* data)
{
    (void)data;
    if (a[0].kind != V_OBJ || a[1].kind != V_STR) return NATIVE_NO_MATCH;
    Obj* o = a[0].o;
    Name const* k = find_name(a[1].s->chars, a[1].s->len);
    uint32_t i = k ? obj_position(o, k) : o->count;
    if (i == o->count) return NATIVE_VALUE;         // nothing to remove: out already holds the object
    if (o->h.shared) o = obj_copy(o);
    memmove(o->fields + i, o->fields + i + 1, sizeof(Field) * (o->count - i - 1));   // the others keep their order
    o->count--;
    if (o->index) obj_reindex(o);                   // the fields after it moved
    *out = obj_value(o);
    return NATIVE_VALUE;
}

// "12", " -3.5 ": a number; anything else isn't
static bool parse_number(char const* s, size_t n, double* out)
{
    size_t i = 0;
    while (i < n && (s[i] == ' ' || (s[i] >= '\t' && s[i] <= '\r'))) i++;
    size_t start = i;
    if (i < n && s[i] == '-') i++;
    size_t digits = i;
    while (i < n && s[i] >= '0' && s[i] <= '9') i++;
    if (i == digits) return false;
    if (i < n && s[i] == '.')
    {
        i++;
        size_t frac = i;
        while (i < n && s[i] >= '0' && s[i] <= '9') i++;
        if (i == frac) return false;
    }
    size_t end = i;
    while (i < n && (s[i] == ' ' || (s[i] >= '\t' && s[i] <= '\r'))) i++;
    if (i != n) return false;
    char* text = copy_text(s + start, end - start);
    *out = strtod(text, NULL);
    free(text);
    return true;
}

static int native_to_number(Value const* a, Value* out, void const* data)
{
    (void)data;
    if (a[0].kind != V_STR) return NATIVE_NO_MATCH;
    double d;
    *out = parse_number(a[0].s->chars, a[0].s->len, &d) ? num_value(d) : tag_value(intern("#none"));
    return NATIVE_VALUE;
}

static int native_show(Value const* a, Value* out, void const* data)
{
    (void)out;
    (void)data;
    char* s = show(a[0], true);
    fputs(s, stdout);
    fputc('\n', stdout);
    free(s);
    return NATIVE_NOTHING;
}

static int native_read_line(Value const* a, Value* out, void const* data)
{
    (void)a;
    (void)data;
    fflush(stdout);                  // a prompt shows before the answer is read
    Buf b = {0};
    int c;
    bool any = false;
    while ((c = getchar()) != EOF)
    {
        any = true;
        if (c == '\n') break;
        buf_char(&b, (char)c);
    }
    if (!any)
    {
        *out = tag_value(intern("#eof"));
        return NATIVE_VALUE;
    }
    if (b.len && b.s[b.len - 1] == '\r') b.s[--b.len] = 0;
    *out = str_value(new_str(b.s ? b.s : "", b.len, false));
    free(b.s);
    return NATIVE_VALUE;
}

// .x as a function: reads the field x
static int native_access(Value const* a, Value* out, void const* data)
{
    *out = *field(a[0], (Name const*)data, current);
    return NATIVE_VALUE;
}

static const struct
{
    char const* key;
    NativeFn impl;
} NATIVES[] = {
    {"core.add", native_add},
    {"core.sub", native_sub},
    {"core.mul", native_mul},
    {"core.div", native_div},
    {"core.mod", native_mod},
    {"core.lt", native_lt},
    {"core.gt", native_gt},
    {"core.le", native_le},
    {"core.ge", native_ge},
    {"core.eq", native_eq},
    {"core.ne", native_ne},
    {"core.toString", native_to_string},
    {"core.get", native_get},
    {"core.set", native_set},
    {"core.has", native_has},
    {"core.keys", native_keys},
    {"core.remove", native_remove},
    {"core.sort", native_sort},
    {"core.range", native_range},
    {"core.toNumber", native_to_number},
    {"io.show", native_show},
    {"io.readLine", native_read_line},
};

// ---------------------------------------------------------------------------
// Loading
// ---------------------------------------------------------------------------

static Fn* verb(char const* text)
{
    Name* name = intern(text);
    if (!name->global)
    {
        Fn* fn = new_fn(true);
        fn->name = name->text;
        fn->clauses = xcalloc(sizeof(Clauses));
        name->global = fn;
    }
    return name->global;
}

// inputs... name => body ;
static void load_clause(Node const* def)
{
    Node const* items = def->a;
    Node const* name_item = items->kids[items->count - 1];
    if (!name_item->text || strcmp(name_item->text, "_") == 0 || name_item->b)
        fail(name_item, "a definition ends with the name it defines");
    Clause c = compile_clause(items->kids, items->count - 1, def->b->kids, def->b->count, def, NULL, NULL, false);
    push_clause(verb(name_item->text)->clauses, c);
}

// 'f : {ins => outs} = (#native lib="..." name="...") ;
static Native native_clause(Node const* item)
{
    Node const* o = item->b;
    char const* lib = "undefined";
    char const* name = "undefined";
    bool is_native = false;
    for (int i = 0; i < o->count; i++)
    {
        Node const* k = o->kids[i];
        if (!k->text && k->b && k->b->kind == N_TAG && strcmp(k->b->text, "#native") == 0) is_native = true;
        Value v;
        if (k->text && k->b && literal_value(k->b, true, &v) && v.kind == V_STR)
        {
            if (strcmp(k->text, "lib") == 0) lib = v.s->chars;
            if (strcmp(k->text, "name") == 0) name = v.s->chars;
        }
    }
    if (!is_native) fail(o, "a clause given as an object must be (#native lib= name=)");
    if (!item->a || item->a->kind != N_TFUNC) fail(item, "a native clause needs a signature, {inputs => results}");
    Buf key = {0};
    buf_printf(&key, "%s.%s", lib, name);
    for (size_t i = 0; i < sizeof NATIVES / sizeof NATIVES[0]; i++)
        if (strcmp(NATIVES[i].key, key.s) == 0) return (Native){(size_t)item->a->a->count, NATIVES[i].impl, NULL};
    fail(o, "there's no native %s", key.s);
    return (Native){0};
}

static void load_decl(Node const* def)
{
    Node const* items = def->a;
    if (items->count != 1) return;             // a head without a body: a promise
    Node const* item = items->kids[0];
    if (item->text && item->text[0] == '\'')
    {
        Fn* fn = verb(item->text + 1);
        if (!item->b) return;                  // 'f : type ; a promise
        switch (item->b->kind)
        {
            case N_FUNC:
            case N_BLOCK:
            {
                Clauses* cs = compile_function(item->b, NULL, false);
                for (size_t i = 0; i < cs->len; i++) push_clause(fn->clauses, cs->items[i]);
                return;
            }
            case N_OBJECT:
                fn->native = native_clause(item);
                fn->has_native = true;
                return;
            default:
                fail(item->b, "'%s = needs a function literal or a native clause", fn->name);
        }
    }
    if (item->text && item->a && item->a->kind == N_TNAME && text_eq(item->a->text, "type") && item->b)
        intern(item->text)->alias = item->b;   // name:type = T ;
    // anything else, like pi:number ; is a promise
}

static void load(char const* src)
{
    Node* program = parse_program(src);   // a syntax error is printed already
    if (!program)
    {
        fflush(stdout);
        exit(1);
    }
    for (int i = 0; i < program->count; i++)
    {
        Node const* def = program->kids[i];
        if (def->kind == N_CLAUSE) load_clause(def);
        else load_decl(def);
    }
}

// ---------------------------------------------------------------------------
// Calling: the most specific clause that matches runs; the native clause, if no other matches
// ---------------------------------------------------------------------------

static char* describe_top(size_t n)
{
    size_t from = stack.len >= n ? stack.len - n : 0;
    if (from < floor_) from = floor_;
    if (from >= stack.len) return copy_text("an empty stack", 14);
    Buf b = {0};
    for (size_t i = from; i < stack.len; i++)
    {
        if (i > from) buf_char(&b, ' ');
        format_value(&b, stack.items[i], false);
    }
    return buf_take(&b);
}

static char const* fn_name(Fn const* fn)
{
    return fn->name ? fn->name : "the function";
}

static bool match(Pattern const* p, Value v, Env* b);

// A name seen before in the same clause means the same value
static bool bind(int slot, Value v, Env* b)
{
    if (slot < 0) return true;
    Value* s = env_slot(b, (uint32_t)slot);
    if (s->kind == V_UNBOUND)
    {
        *s = v;
        return true;
    }
    return equal(*s, v);
}

static bool match_sub(Sub const* s, Value v, Env* b)
{
    switch (s->kind)
    {
        case S_LIT:
            return equal(s->lit, v);
        case S_ALIAS:                    // the same value under two names
            share(v);
            return bind(s->alias_slot, v, b);
        case S_LIST:
        {
            if (v.kind != V_LIST) return false;
            List const* l = v.l;
            size_t n = list_len(l);
            size_t fixed = s->before.len + s->after.len;
            if (s->has_rest ? n < fixed : n != fixed) return false;
            for (size_t i = 0; i < s->before.len; i++)
                if (!match(&s->before.items[i], *list_at(l, i), b)) return false;
            size_t tail = n - s->after.len;
            for (size_t i = 0; i < s->after.len; i++)
                if (!match(&s->after.items[i], *list_at(l, tail + i), b)) return false;
            if (!s->has_rest) return true;
            // The type of a repeated item is a promise: at runtime, matchers don't iterate over repetitions
            if (s->rest.slot < 0) return true;
            return bind(s->rest.slot, list_value(list_slice(l, s->before.len, tail)), b);
        }
        case S_OBJECT:
        {
            if (v.kind != V_OBJ) return false;
            Obj const* o = v.o;
            if (s->tag ? o->tag != s->tag : o->tag && !s->has_rest) return false;
            for (size_t i = 0; i < s->fields.len; i++)
            {
                Value const* x = obj_find(o, s->fields.items[i].key);
                if (!x || !match(&s->fields.items[i].p, *x, b)) return false;
            }
            if (!s->has_rest) return o->count == s->fields.len;
            if (s->rest.slot < 0) return true;
            Obj* rest = new_obj();
            rest->tag = s->tag ? NULL : o->tag;
            rest->fields = xmalloc(sizeof(Field) * (o->count ? o->count : 1));
            rest->cap = o->count;
            for (uint32_t i = 0; i < o->count; i++)
                if (!sub_field(s, o->fields[i].key)) rest->fields[rest->count++] = o->fields[i];
            obj_reindex(rest);
            return bind(s->rest.slot, obj_value(rest), b);
        }
    }
    return false;
}

static bool match(Pattern const* p, Value v, Env* b)
{
    if (p->verb && v.kind != V_FN) return false;
    if (p->type && !match_type(p->type, v, 0)) return false;
    if (p->sub && !match_sub(p->sub, v, b)) return false;
    return bind(p->slot, v, b);
}

static bool match_clause(Clause const* c, size_t base, Env* b)
{
    for (size_t i = 0; i < c->arity; i++)
        if (!match(&c->patterns.items[i], stack.items[base + i], b)) return false;
    return true;
}

static ClauseIndex* build_index(Clauses const* clauses)
{
    if (clauses->len < 2) return NULL;
    size_t arity = clauses->items[0].arity;
    if (arity == 0) return NULL;
    for (size_t k = 0; k < clauses->len; k++)
        if (clauses->items[k].arity != arity) return NULL;
    size_t position = 0;
    size_t most = 0;
    for (size_t p = 0; p < arity; p++)
    {
        size_t count = 0;
        for (size_t k = 0; k < clauses->len; k++) count += is_lit(&clauses->items[k].patterns.items[p]);
        if (count > most)
        {
            most = count;
            position = p;
        }
    }
    if (most == 0) return NULL;
    ClauseIndex* index = xcalloc(sizeof(ClauseIndex));
    index->arity = arity;
    index->position = position;
    for (size_t k = 0; k < clauses->len; k++)
        if (!is_lit(&clauses->items[k].patterns.items[position])) VEC_PUSH(index->generic, &clauses->items[k]);
    for (size_t k = 0; k < clauses->len; k++)
    {
        Pattern const* p = &clauses->items[k].patterns.items[position];
        if (!is_lit(p)) continue;
        Value key = p->sub->lit;
        bool seen = false;
        for (size_t j = 0; j < index->buckets.len && !seen; j++) seen = equal(index->buckets.items[j].key, key);
        if (seen) continue;
        Bucket bucket = {key, {0}};
        for (size_t d = 0; d < clauses->len; d++)
        {
            Pattern const* q = &clauses->items[d].patterns.items[position];
            if (!is_lit(q) || equal(q->sub->lit, key)) VEC_PUSH(bucket.group, &clauses->items[d]);
        }
        VEC_PUSH(index->buckets, bucket);
    }
    return index;
}

// The clauses worth trying, or null for all of them. With an index: those whose literal at the indexed input
// is the value there, and those with no literal there. The others can't match, so the result is the same.
static ClauseRefs const* candidates(Clauses* clauses, size_t available)
{
    if (!clauses->indexed)
    {
        clauses->index = build_index(clauses);
        clauses->indexed = true;
    }
    ClauseIndex const* index = clauses->index;
    if (!index || index->arity > available) return NULL;
    Value v = stack.items[stack.len - index->arity + index->position];
    if (v.kind == V_NUM || v.kind == V_BOOL || v.kind == V_TAG || v.kind == V_STR)
    {
        for (size_t j = 0; j < index->buckets.len; j++)
            if (equal(index->buckets.items[j].key, v)) return &index->buckets.items[j].group;
    }
    return &index->generic;
}

// The result is written in its place on the stack: copying it there after the native wrote it elsewhere would
// read it back right after it was written, and stall
static void call_native(Fn const* fn, Pos at)
{
    Native const* native = &fn->native;
    if (stack.len == stack.cap) grow_stack();          // a native with no inputs writes past the top
    Value* args = stack.items + (stack.len - native->arity);
    int got = native->impl(args, args, native->data);
    if (got == NATIVE_NO_MATCH) error(at, "no clause of %s matches %s", fn->name, describe_top(native->arity));
    stack.len -= native->arity;
    if (got == NATIVE_VALUE) stack.len++;
}

static void pop_frame(void)
{
    release_env(VEC_LAST(frames).env);
    frames.len--;
}

// Tries one clause: its bindings go straight into an Env, which becomes the frame's if this clause runs
static void try_clause(Clause const* c, size_t available, Clause const** best, Env** best_env)
{
    if (c->arity > available) return;
    if (!pending) pending = new_env();
    env_reset(pending, (uint32_t)c->slots);
    if (!match_clause(c, stack.len - c->arity, pending)) return;
    if (!*best)
    {
        *best = c;
        *best_env = pending;
    }
    else
    {
        if (others.len == 0) VEC_PUSH(others, ((Match){*best, *best_env}));
        VEC_PUSH(others, ((Match){c, pending}));
    }
    pending = NULL;
}

static void invoke(Fn* fn, Pos at)
{
    while (fn->apply)
    {
        Value f = pop(at);
        if (f.kind != V_FN) error(at, ". needs a function on top, found %s", show(f, false));
        fn = f.f;
    }
    size_t available = stack.len - floor_;
    Clause const* best = NULL;
    Env* best_env = NULL;
    others.len = 0;
    ClauseRefs const* some = candidates(fn->clauses, available);
    if (some)
    {
        for (size_t k = 0; k < some->len; k++) try_clause(some->items[k], available, &best, &best_env);
    }
    else
    {
        for (size_t k = 0; k < fn->clauses->len; k++) try_clause(&fn->clauses->items[k], available, &best, &best_env);
    }
    // Only needed for errors: the most inputs a clause takes, and whether one would reach below the mark
    bool below_mark = false;
    size_t max_arity = 0;
    if (!best || others.len)
    {
        for (size_t k = 0; k < fn->clauses->len; k++)
        {
            size_t arity = fn->clauses->items[k].arity;
            if (arity > max_arity) max_arity = arity;
            if (arity > available && arity <= stack.len) below_mark = true;
        }
    }
    if (others.len)
    {
        size_t winners = 0;
        size_t winner = 0;
        for (size_t m = 0; m < others.len; m++)
        {
            bool wins = true;
            for (size_t o = 0; o < others.len && wins; o++)
                if (o != m && cmp_clause(others.items[m].clause, others.items[o].clause) != 1) wins = false;
            if (wins)
            {
                winners++;
                winner = m;
            }
        }
        if (winners != 1)
        {
            Buf where = {0};
            for (size_t m = 0; m < others.len; m++)
                buf_printf(&where, "%sline %d", m ? ", " : "", others.items[m].clause->at.line);
            error(at, "%s is ambiguous for %s: the clauses at %s all match", fn_name(fn), describe_top(max_arity), where.s);
        }
        best = others.items[winner].clause;
        best_env = others.items[winner].env;
        for (size_t m = 0; m < others.len; m++)
            if (m != winner) release_env(others.items[m].env);
    }
    if (!best)
    {
        if (fn->has_native && fn->native.arity <= available)
        {
            call_native(fn, at);
            return;
        }
        if (fn->has_native && fn->native.arity > max_arity) max_arity = fn->native.arity;
        if (below_mark || (fn->has_native && fn->native.arity <= stack.len))
            error(at, "%s takes values from below the builder's mark", fn_name(fn));
        if (fn->clauses->len == 0 && !fn->has_native) error(at, "%s has no clauses", fn->name);
        error(at, "no clause of %s matches %s", fn_name(fn), describe_top(max_arity));
    }
    stack.len -= best->arity;
    Env* env = best_env;
    env->parent = fn->env;
    if (best->rec_slot >= 0) *env_slot(env, (uint32_t)best->rec_slot) = fn_value(fn);   // a literal's clause
    // A tail call: the caller has nothing left to do, so its frame goes
    if (frames.len && VEC_LAST(frames).ip >= VEC_LAST(frames).len) pop_frame();
    Frame frame = {best->code.items, best->code.len, 0, env};
    VEC_PUSH(frames, frame);
}

static Fn* accessor(Name const* key)
{
    Name* name = (Name*)key;
    if (!name->accessor)
    {
        Fn* fn = new_fn(true);
        Buf b = {0};
        buf_printf(&b, ".%s", key->text);
        fn->name = buf_take(&b);
        fn->clauses = &no_clauses;
        fn->has_native = true;
        fn->native = (Native){1, native_access, key};
        name->accessor = fn;
    }
    return name->accessor;
}

// The roots: the stack, the frames' environments, the builders and the Env being bound into.
// Top-level verbs, accessors and literals are permanent, so they aren't roots.
static void collect(void)
{
    static Work work;
    work.len = 0;
    for (size_t i = 0; i < stack.len; i++) work_value(&work, stack.items[i]);
    for (size_t i = 0; i < frames.len; i++)
        if (frames.items[i].env) VEC_PUSH(work, &frames.items[i].env->h);
    for (size_t i = 0; i < builders.len; i++)
    {
        Builder const* b = &builders.items[i];
        if (b->base) VEC_PUSH(work, &b->base->h);
        for (size_t k = 0; k < b->fields.len; k++) work_value(&work, b->fields.items[k].value);
    }
    if (pending) VEC_PUSH(work, &pending->h);
    heap_collect(&work);
}

// ---------------------------------------------------------------------------
// Running
// ---------------------------------------------------------------------------

static void execute(void)
{
    while (frames.len)
    {
        if (heap.since >= heap.threshold) collect();     // between instructions: every live value is in a root
        Frame* f = &VEC_LAST(frames);
        if (f->ip >= f->len)
        {
            pop_frame();
            continue;
        }
        Ins* i = &f->code[f->ip++];
        current = i->at;
        switch (i->op)
        {
            case OP_PUSH:
            {
                push(i->value);
                break;
            }
            case OP_LOCAL:
            {                    // a name bound by a pattern: pushed, or called if it's a verb
                Env* e = f->env;
                for (uint32_t d = i->depth; d; d--) e = e->parent;
                Value v = *env_slot(e, i->slot);
                if (i->verb)
                {
                    invoke(v.f, i->at);
                }
                else
                {
                    if (!i->move) share(v);
                    push(v);
                }
                break;
            }
            case OP_WORD:
            {                     // a global verb
                if (!i->sym->global) error(i->at, "unknown word %s", i->sym->text);
                invoke(i->sym->global, i->at);
                break;
            }
            case OP_QLOCAL:
            {                   // 'f for a verb bound by a pattern
                if (!i->verb) error(i->at, "'%s: %s is a value, not a verb", i->sym->text, i->sym->text);
                Env* e = f->env;
                for (uint32_t d = i->depth; d; d--) e = e->parent;
                push(*env_slot(e, i->slot));
                break;
            }
            case OP_QNAME:
            {                    // '. , '.x or a global verb
                char const* text = i->sym->text;
                if (strcmp(text, ".") == 0)
                {
                    push(fn_value(apply_fn));
                }
                else if (text[0] == '.')
                {
                    push(fn_value(accessor(intern(text + 1))));
                }
                else
                {
                    if (!i->sym->global) error(i->at, "unknown word %s", text);
                    push(fn_value(i->sym->global));
                }
                break;
            }
            case OP_APPLY:
            {
                Value v = pop(i->at);
                if (v.kind != V_FN) error(i->at, ". needs a function on top, found %s", show(v, false));
                invoke(v.f, i->at);
                break;
            }
            case OP_ACCESS:
            {
                Value o = pop(i->at);
                push(*field(o, i->sym, i->at));
                break;
            }
            case OP_SPREAD:
            {
                Value v = pop(i->at);
                if (v.kind == V_LIST)
                {
                    for (size_t k = 0; k < list_len(v.l); k++) push(*list_at(v.l, k));
                }
                else if (v.kind == V_OBJ)
                {
                    error(i->at, "an object can only be spread in an object builder");
                }
                else
                {
                    error(i->at, "... needs a list, found %s", show(v, false));
                }
                break;
            }
            case OP_MARK:
            {
                VEC_PUSH(marks, floor_);
                floor_ = stack.len;
                break;
            }
            case OP_LIST:
            {
                size_t n = stack.len - floor_;
                Value* items = xmalloc(sizeof(Value) * (n ? n : 1));
                memcpy(items, stack.items + floor_, sizeof(Value) * n);
                for (size_t k = 0; k < n; k++) share(items[k]);
                stack.len = floor_;
                floor_ = VEC_LAST(marks);
                marks.len--;
                push(list_value(new_list(items, n)));
                break;
            }
            case OP_OBJ_BEGIN:
            {
                VEC_PUSH(marks, floor_);
                floor_ = stack.len;
                if (builders.len == builders.cap)
                {
                    size_t cap = builders.cap ? builders.cap * 2 : 8;
                    builders.items = xrealloc(builders.items, sizeof(Builder) * cap);
                    memset(builders.items + builders.cap, 0, sizeof(Builder) * (cap - builders.cap));
                    builders.cap = cap;
                }
                Builder* b = &builders.items[builders.len++];
                b->tag = b->spread_tag = NULL;
                b->base = NULL;
                b->fields.len = 0;
                break;
            }
            case OP_OBJ_SPREAD:
            {
                Value v = pop(i->at);
                if (v.kind != V_OBJ) error(i->at, "only objects can be spread here, found %s", show(v, false));
                Builder* b = &VEC_LAST(builders);
                if (!b->base)                               // the first spread: built on, or on a copy
                    b->base = v.o->h.shared ? obj_copy(v.o) : v.o;
                else                                        // a later one wins over the earlier ones
                    for (uint32_t k = 0; k < v.o->count; k++) obj_set(b->base, v.o->fields[k].key, v.o->fields[k].value);
                if (v.o->tag) b->spread_tag = v.o->tag;
                break;
            }
            case OP_OBJ_TAG:
            {                  // what's left before the first key: the tag
                Builder* b = &VEC_LAST(builders);
                for (size_t k = floor_; k < stack.len; k++)
                {
                    if (stack.items[k].kind != V_TAG)
                        error(i->at, "before the first key, an object builder takes a tag or spreads, found %s",
                              show(stack.items[k], false));
                    if (b->tag) error(i->at, "an object has at most one tag");
                    b->tag = stack.items[k].t;
                }
                stack.len = floor_;
                break;
            }
            case OP_FIELD:
            {
                size_t left = stack.len - floor_;
                if (left != 1) error(i->at, "%s= must leave one value, it left %zu", i->sym->text, left);
                share(VEC_LAST(stack));                    // it goes inside the object
                set_field(&VEC_LAST(builders).fields, i->sym, VEC_LAST(stack));
                stack.len--;
                break;
            }
            case OP_OBJ_END:
            {
                Builder* b = &VEC_LAST(builders);
                builders.len--;
                Obj* o = b->base ? b->base : new_obj();
                b->base = NULL;
                for (size_t k = 0; k < b->fields.len; k++) obj_set(o, b->fields.items[k].key, b->fields.items[k].value);
                o->tag = b->tag ? b->tag : b->spread_tag;
                floor_ = VEC_LAST(marks);
                marks.len--;
                push(obj_value(o));
                break;
            }
            case OP_BIND:
            {                     // -> p: the top values, bound by patterns into this clause's Env
                size_t n = i->bind->len;
                if (stack.len - floor_ < n)
                {
                    if (stack.len >= n) error(i->at, "-> takes values from below the builder's mark");
                    error(i->at, "-> needs %zu value%s, found %s", n, n == 1 ? "" : "s", describe_top(n));
                }
                size_t base = stack.len - n;
                for (size_t k = 0; k < n; k++)
                    if (!match(&i->bind->items[k], stack.items[base + k], f->env))
                        error(i->at, "%s doesn't match the pattern after ->", describe_top(n));
                stack.len = base;
                break;
            }
            case OP_CLOSURE:
            {
                Fn* fn = new_fn(false);
                fn->clauses = i->clauses;
                // A literal that uses none of the names bound around it needs no Env, and leaves it uncaptured
                if (i->clauses->captures)
                {
                    fn->env = f->env;
                    if (f->env && !f->env->h.listed) heap_link(&f->env->h);   // captured: the heap owns it now
                }
                fn->literal = true;
                push(fn_value(fn));
                break;
            }
        }
    }
}

void run_program(char const* src)
{
    REC = intern("rec");
    apply_fn = new_fn(true);
    apply_fn->name = ".";
    apply_fn->clauses = &no_clauses;
    apply_fn->apply = true;
    load(PRELUDE);
    load(src);
    Name* main_name = intern("main");
    if (!main_name->global)
    {
        fputs("there's no main to run\n", stdout);
        fflush(stdout);
        exit(1);
    }
    invoke(main_name->global, (Pos){1, 1});
    execute();
    fflush(stdout);
}
