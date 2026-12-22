// A VM for the redesigned fun. It began as a port of cpp/vm.cpp; now it's the one that moves (the JavaScript and
// C++ VMs are frozen, and lag behind).
//
// Loading: every definition joins its verb: clauses (head => body ;), literals ('f = {...} ;),
// native clauses ('f : {...} = (#native lib= name=) ;) and aliases (name:type = T ;).
// Signatures and result types are promises checked before running, so the VM skips them;
// types in input patterns are matchers, and the VM checks them.
//
// Running: each body is compiled to a flat list of instructions. Frames hold (code, instruction_index,
// environment), and a call that is the last instruction of its frame replaces it, so every tail call runs in
// constant space. Builders mark the
// stack height ("the floor"): taking a value from below it is an error.
//
// Memory: a value is a kind and a payload, copied as plain bytes. Strings, lists, objects, functions and environments
// live in a heap collected by mark and sweep. Collection only happens between instructions, where everything alive
// is reachable from the stack, the frames, the builders and the Environment being bound into. Top-level verbs and the
// literals in the code are permanent: never collected. The code itself is never freed.
//
// Value semantics: a list or an object never changes. An update is in place when nothing else can see it: an
// object not marked shared has exactly one reference. Every way a second one appears marks it shared, for good:
// reading a name before its last use (bodies are straight-line, so the last read is known when compiling, and it
// moves the value), reading a name a closure holds, binding a value under two names (a=b), putting a value inside a
// list, an object or a builder, and taking a view of a list.
//
// A call's Environment is the exception: only a closure can hold an Environment, so one no closure captured is
// freed as soon as its frame ends, still warm in the cache. A captured Environment joins the heap. An
// Environment's parent is a closure's Environment, so it joined the heap when that closure was made.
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

#ifndef HEAP_MINIMUM
#define HEAP_MINIMUM 100000   // objects made before the first collection; a stress build sets it low
#endif

// ---------------------------------------------------------------------------
// Memory, growable arrays and strings
// ---------------------------------------------------------------------------

// malloc, realloc and calloc that never return NULL: running out of memory ends the program (exit code 2).
// A size of 0 still gets a block, so a NULL result always means failure.
static void* allocate(size_t const size)
{
    void* memory = malloc(size ? size : 1);
    if (!memory)
    {
        fputs("out of memory\n", stderr);
        exit(2);
    }
    return memory;
}

static void* reallocate(void* memory, size_t const size)
{
    memory = realloc(memory, size ? size : 1);
    if (!memory)
    {
        fputs("out of memory\n", stderr);
        exit(2);
    }
    return memory;
}

static void* allocate_zeroed(size_t const size)
{
    void* memory = allocate(size);
    memset(memory, 0, size);
    return memory;
}

// A growable array of T: VECTOR(Value) is a struct with items, length and capacity. VECTOR_PUSH doubles the
// capacity when it's full (starting at 8); VECTOR_LAST is the last item.
#define VECTOR(T)        \
    struct               \
    {                    \
        T* items;        \
        size_t length;   \
        size_t capacity; \
    }
#define VECTOR_GROW(value)                                                                       \
    do                                                                                           \
    {                                                                                            \
        if ((value).length == (value).capacity)                                                  \
        {                                                                                        \
            (value).capacity = (value).capacity ? (value).capacity * 2 : 8;                      \
            (value).items = reallocate((value).items, sizeof *(value).items * (value).capacity); \
        }                                                                                        \
    } while (0)
#define VECTOR_PUSH(value, x)                  \
    do                                         \
    {                                          \
        VECTOR_GROW(value);                    \
        (value).items[(value).length++] = (x); \
    } while (0)
#define VECTOR_LAST(value) ((value).items[(value).length - 1])

// A growing C string: text is always terminated (once something was added), so it can be printed as it is
struct CharBuffer
{
    char* text;
    size_t length;
    size_t capacity;
};
typedef struct CharBuffer CharBuffer;

static void buffer_add(CharBuffer* const buffer, char const* const text, size_t const length)
{
    if (buffer->length + length + 1 > buffer->capacity)
    {
        buffer->capacity = (buffer->length + length + 1) * 2;
        buffer->text = reallocate(buffer->text, buffer->capacity);
    }
    memcpy(buffer->text + buffer->length, text, length);
    buffer->length += length;
    buffer->text[buffer->length] = 0;
}

static void buffer_add_string(CharBuffer* const buffer, char const* const text)
{
    buffer_add(buffer, text, strlen(text));
}
static void buffer_add_char(CharBuffer* const buffer, char const character)
{
    buffer_add(buffer, &character, 1);
}

// printf into the buffer: measures the text first, then formats it into a scratch block of the right size
static void buffer_format_list(CharBuffer* const buffer, char const* const format, va_list args)
{
    va_list copy;
    va_copy(copy, args);
    int length = vsnprintf(NULL, 0, format, copy);
    va_end(copy);
    char* scratch = allocate((size_t)length + 1);
    vsnprintf(scratch, (size_t)length + 1, format, args);
    buffer_add(buffer, scratch, (size_t)length);
    free(scratch);
}

static void buffer_format(CharBuffer* const buffer, char const* const format, ...)
{
    va_list args;
    va_start(args, format);
    buffer_format_list(buffer, format, args);
    va_end(args);
}

// The text built so far, owned by the caller
static char* buffer_take(CharBuffer* const buffer)
{
    if (!buffer->text)
        buffer_add(buffer, "", 0);
    char* text = buffer->text;
    *buffer = (CharBuffer){0};
    return text;
}

// A terminated copy of length characters of text
static char* copy_text(char const* const text, size_t const length)
{
    char* copy = allocate(length + 1);
    memcpy(copy, text, length);
    copy[length] = 0;
    return copy;
}

// ---------------------------------------------------------------------------
// Errors: a message with its position, then the program ends
// ---------------------------------------------------------------------------

struct Position
{
    int line;
    int column;
};
typedef struct Position Position;

// Prints an error message and ends the program with exit code 1 (what the error-* tests expect)
static void finish(CharBuffer const* const buffer)
{
    fputs(buffer->text, stdout);
    fputc('\n', stdout);
    fflush(stdout);
    exit(1);
}

// An error while loading, at a node
static void load_error(Node const* const node, char const* const format, ...)
{
    CharBuffer buffer = {0};
    buffer_format(&buffer, "line %d, column %d: ", node->line, node->column);
    va_list args;
    va_start(args, format);
    buffer_format_list(&buffer, format, args);
    va_end(args);
    finish(&buffer);
}

// An error while running, at an instruction
static void runtime_error(Position const at, char const* const format, ...)
{
    CharBuffer buffer = {0};
    buffer_format(&buffer, "line %d, column %d: Runtime error: ", at.line, at.column);
    va_list args;
    va_start(args, format);
    buffer_format_list(&buffer, format, args);
    va_end(args);
    finish(&buffer);
}

// ---------------------------------------------------------------------------
// Names: interned, with what the program gives each one
// ---------------------------------------------------------------------------

typedef struct Function Function;

struct Name
{
    char* text;          // terminated
    size_t length;
    Function* global;    // the top-level verb with this name
    Function* accessor;  // .name as a value, once asked for
    Node const* alias;   // name:type = T ;
};
typedef struct Name Name;

typedef Name Tag;           // a tag is the name of its text, "#red"

// The interned names: an open-addressing hash table, kept at most half full
static struct
{
    Name** slots;
    size_t capacity;
    size_t count;
} names = {0};

// FNV-1a: simple, and good enough for names
static uint64_t hash_text(char const* const text, size_t const length)
{
    uint64_t hash = 1469598103934665603ULL;
    for (size_t i = 0; i < length; i++)
        hash = (hash ^ (unsigned char)text[i]) * 1099511628211ULL;
    return hash;
}

// The one Name with this text, made the first time it's asked for. Doubles the table when it's half full.
static Name* intern_length(char const* const text, size_t const length)
{
    if (names.count * 2 >= names.capacity)
    {
        size_t capacity = names.capacity ? names.capacity * 2 : 1024;
        Name** slots = allocate_zeroed(sizeof(Name*) * capacity);
        for (size_t i = 0; i < names.capacity; i++)
        {
            Name* name = names.slots[i];
            if (!name)
                continue;
            size_t j = hash_text(name->text, name->length) & (capacity - 1);
            while (slots[j])
                j = (j + 1) & (capacity - 1);
            slots[j] = name;
        }
        free(names.slots);
        names.slots = slots;
        names.capacity = capacity;
    }
    size_t j = hash_text(text, length) & (names.capacity - 1);
    for (Name* name = NULL; (name = names.slots[j]); j = (j + 1) & (names.capacity - 1))
        if (name->length == length && memcmp(name->text, text, length) == 0)
            return name;
    Name* name = allocate_zeroed(sizeof(Name));
    name->text = copy_text(text, length);
    name->length = length;
    names.slots[j] = name;
    names.count++;
    return name;
}

static Name* intern(char const* const text)
{
    return intern_length(text, strlen(text));
}

// The name with this text, if there is one. Every key of every object is interned, so a string never interned
// isn't a key of any object, and looking it up adds nothing.
static Name* find_name(char const* const text, size_t const length)
{
    if (!names.capacity)
        return NULL;
    size_t j = hash_text(text, length) & (names.capacity - 1);
    for (Name* name = NULL; (name = names.slots[j]); j = (j + 1) & (names.capacity - 1))
        if (name->length == length && memcmp(name->text, text, length) == 0)
            return name;
    return NULL;
}

// Equal C strings; NULL equals nothing, not even NULL
static bool text_equals(char const* const first, char const* const second)
{
    return first && second && strcmp(first, second) == 0;
}

// ---------------------------------------------------------------------------
// The heap: strings, lists, objects, functions and environments, collected by mark and sweep
// ---------------------------------------------------------------------------

enum HeapType
{
    HEAP_STRING,
    HEAP_LIST,
    HEAP_OBJECT,
    HEAP_FUNCTION,
    HEAP_ENVIRONMENT
};
typedef enum HeapType HeapType;

struct HeapObject
{
    struct HeapObject* next;  // the next object in the heap's list, which the sweep walks
    uint8_t type;             // a HeapType
    bool marked;              // reached in the current collection
    bool permanent;           // never collected, and holds nothing collectable
    bool listed;              // in the heap's list; an Environment no closure captured isn't
    bool shared;              // a list or object something else may see: updates copy it. It never goes back.
};
typedef struct HeapObject HeapObject;

typedef struct String String;
typedef struct List List;
typedef struct Object Object;
typedef struct Environment Environment;

enum ValueKind
{
    VALUE_NUMBER,
    VALUE_BOOLEAN,
    VALUE_TAG,
    VALUE_STRING,
    VALUE_LIST,
    VALUE_OBJECT,
    VALUE_FUNCTION
};
typedef enum ValueKind ValueKind;

// A value: a kind and a payload, copied as plain bytes
struct Value
{
    uint8_t kind;
    union
    {
        double number;
        bool boolean;
        Tag const* tag;
        String* string;
        List* list;
        Object* object;
        Function* function;
    };
};
typedef struct Value Value;

static Value number_value(double const number)
{
    return (Value){.kind = VALUE_NUMBER, .number = number};
}
static Value boolean_value(bool const boolean)
{
    return (Value){.kind = VALUE_BOOLEAN, .boolean = boolean};
}
static Value tag_value(Tag const* const tag)
{
    return (Value){.kind = VALUE_TAG, .tag = tag};
}
static Value string_value(String* const string)
{
    return (Value){.kind = VALUE_STRING, .string = string};
}
static Value list_value(List* const list)
{
    return (Value){.kind = VALUE_LIST, .list = list};
}
static Value object_value(Object* const object)
{
    return (Value){.kind = VALUE_OBJECT, .object = object};
}
static Value function_value(Function* const function)
{
    return (Value){.kind = VALUE_FUNCTION, .function = function};
}

struct String
{
    HeapObject header;
    size_t length;
    char chars[];  // terminated, for printing
};

// A list: its own items, or a view of another list's. Taking the rest of a list ([x xs...]) makes a view,
// without copying the items.
struct List
{
    HeapObject header;
    List const* base;  // the list that owns the items: this one, or the one this is a view of
    Value* items;      // only in a list that owns its items
    uint32_t begin;    // the items are base->items[begin] up to (not including) base->items[end]
    uint32_t end;
    bool references;   // in a list that owns its items: some item points into the heap, so tracing looks at them
};

static size_t list_length(List const* const list)
{
    return list->end - list->begin;
}
static Value const* list_at(List const* const list, size_t const index)
{
    return &list->base->items[list->begin + index];
}

struct Field
{
    Name const* key;
    Value value;
};
typedef struct Field Field;

typedef VECTOR(Field) Fields;

// An object is an ordered table from keys to values. Its fields are an array in the order the keys were added,
// searched in order while there are few. Past OBJECT_LINEAR_LIMIT keys it also gets a hash index: open addressing, each
// slot holding a field's position plus one (0 is empty). Keys are interned, so a key hashes by its address.
#define OBJECT_LINEAR_LIMIT 8

struct Object
{
    HeapObject header;
    Tag const* tag;           // (#circle r=1) has the tag #circle; NULL for an untagged object
    Field* fields;            // in the order the keys were added
    uint32_t count;
    uint32_t capacity;
    uint32_t* index;          // NULL while count <= OBJECT_LINEAR_LIMIT
    uint32_t index_capacity;  // a power of two, at least twice count
};

// Fibonacci hashing of the key's address: the high bits of address times 2^64 / golden ratio
static inline uint32_t key_hash(Name const* const key)
{
    uint64_t hash = (uint64_t)(uintptr_t)key * 0x9E3779B97F4A7C15ULL;
    return (uint32_t)(hash >> 32);
}

// The field's position, or count when it has no such key
static uint32_t object_position(Object const* const object, Name const* const key)
{
    if (!object->index)
    {
        for (uint32_t i = 0; i < object->count; i++)
            if (object->fields[i].key == key)
                return i;
        return object->count;
    }
    uint32_t mask = object->index_capacity - 1;
    for (uint32_t j = key_hash(key) & mask; object->index[j]; j = (j + 1) & mask)
        if (object->fields[object->index[j] - 1].key == key)
            return object->index[j] - 1;
    return object->count;
}

// The value under the key, or NULL
static Value const* object_find(Object const* const object, Name const* const key)
{
    uint32_t i = object_position(object, key);
    return i < object->count ? &object->fields[i].value : NULL;
}

// Records a field's position in the index, at the first free slot from the key's hash
static void index_put(uint32_t* const index, uint32_t const capacity, Name const* const key, uint32_t const position)
{
    uint32_t j = key_hash(key) & (capacity - 1);
    while (index[j])
        j = (j + 1) & (capacity - 1);
    index[j] = position + 1;
}

// Builds the index again from the fields, or drops it when the object is small enough to search in order
static void object_reindex(Object* const object)
{
    free(object->index);
    object->index = NULL;
    object->index_capacity = 0;
    if (object->count <= OBJECT_LINEAR_LIMIT)
        return;
    uint32_t capacity = 16;
    while (capacity < object->count * 2)
        capacity *= 2;
    object->index = allocate_zeroed(sizeof(uint32_t) * capacity);
    object->index_capacity = capacity;
    for (uint32_t i = 0; i < object->count; i++)
        index_put(object->index, capacity, object->fields[i].key, i);
}

// A native clause reads its inputs in place on the stack and leaves at most one result. out is where the result
// goes: the slot of its first input, so a native reads all its inputs before it writes the result.
enum
{
    NATIVE_NOTHING,
    NATIVE_VALUE,
    NATIVE_NO_MATCH
};
typedef int (*NativeFunction)(Value const* args, Value* out, void const* data);

struct Native
{
    size_t arity;      // how many inputs it reads from the stack
    NativeFunction implementation;
    void const* data;  // passed to the implementation: the key, for an accessor
};
typedef struct Native Native;

typedef struct Clauses Clauses;

// A function: a set of clauses, with the environment a literal closes over (null for top-level verbs)
struct Function
{
    HeapObject header;
    char const* name;  // null for a literal
    Clauses* clauses;
    Environment* environment;
    bool literal;      // a function literal binds rec
    bool apply;        // '.
    bool has_native;   // the native clause, tried when no clause in Fun matches
    Native native;
};

// The values one clause binds, a slot per name, its slots known when it's compiled: inline up to six, so most
// calls allocate nothing but their Environment. The parent is the Environment of the clause around it, for a literal that uses it.
#define ENVIRONMENT_INLINE_SLOTS 6
#define VALUE_UNBOUND 0xFF       // the kind of a slot not bound yet: never a value

struct Environment
{
    HeapObject header;
    Environment* parent;
    uint32_t count;       // slots in use: inline first, then extra
    uint32_t extra_capacity;
    Value inline_values[ENVIRONMENT_INLINE_SLOTS];
    Value* extra_values;  // slots past the inline ones, for clauses that bind more
};

// A free list per kind of object: objects are made and dropped all the time
struct Pool
{
    void* head;
    size_t size;
};
typedef struct Pool Pool;

static Pool list_pool = {.size = sizeof(List)};
static Pool object_pool = {.size = sizeof(Object)};
static Pool function_pool = {.size = sizeof(Function)};
static Pool environment_pool = {.size = sizeof(Environment)};

// A block from the free list (its first word links to the next), or a new one when the list is empty
static void* pool_get(Pool* const pool)
{
    if (pool->head)
    {
        void* item = pool->head;
        pool->head = *(void**)item;
        return item;
    }
    return allocate(pool->size);
}

// Gives a block back to the free list
static void pool_put(Pool* const pool, void* const item)
{
    *(void**)item = pool->head;
    pool->head = item;
}

// Every collectable object, linked through their headers. A collection runs when since (objects made since
// the last one) reaches threshold, which then becomes how many survived (never below HEAP_MINIMUM): the heap
// can double before the next collection, so collecting costs a constant per object made.
static struct
{
    HeapObject* all;
    size_t since;
    size_t threshold;
} heap = {.threshold = HEAP_MINIMUM};

// Puts an object in the heap's list, where collections can see it
static void heap_link(HeapObject* const object)
{
    object->listed = true;
    object->next = heap.all;
    heap.all = object;
    heap.since++;
}

// A fresh header. A permanent object stays out of the list: it's never collected, so the sweep needn't see it.
static void heap_init(HeapObject* const object, HeapType const type, bool const permanent)
{
    *object = (HeapObject){.type = type, .permanent = permanent};
    if (!permanent)
        heap_link(object);
}

// A string of length characters, terminated, for the caller to fill in
static String* new_blank_string(size_t const length, bool const permanent)
{
    String* string = allocate(sizeof(String) + length + 1);
    heap_init(&string->header, HEAP_STRING, permanent);
    string->length = length;
    string->chars[length] = 0;
    return string;
}

// A string with a copy of length characters of text
static String* new_string(char const* const text, size_t const length, bool const permanent)
{
    String* string = new_blank_string(length, permanent);
    memcpy(string->chars, text, length);
    return string;
}

// Does the value point into the heap? Numbers, booleans and tags live in the value itself.
static bool is_reference(Value const value)
{
    return value.kind == VALUE_STRING || value.kind == VALUE_LIST || value.kind == VALUE_OBJECT || value.kind == VALUE_FUNCTION;
}

// A list that owns items: an array of count values from allocate, which the list frees when it's collected. It
// notes whether any item points into the heap: a list of numbers costs a collection nothing, however long it is.
static List* new_list(Value* const items, size_t const count)
{
    List* list = pool_get(&list_pool);
    *list = (List){.base = list, .items = items, .begin = 0, .end = (uint32_t)count};
    for (size_t i = 0; i < count && !list->references; i++)
        list->references = is_reference(items[i]);
    heap_init(&list->header, HEAP_LIST, false);
    return list;
}

// A view of items from up to to of a list, sharing its items: making it costs the same whatever the length
static List* list_slice(List const* const list, size_t const from, size_t const to)
{
    List* view = pool_get(&list_pool);
    *view = (List){.base = list->base, .begin = list->begin + (uint32_t)from, .end = list->begin + (uint32_t)to};
    heap_init(&view->header, HEAP_LIST, false);
    ((List*)list->base)->header.shared = true;       // the view sees its items
    return view;
}

// An empty object, without a tag
static Object* new_object(void)
{
    Object* object = pool_get(&object_pool);
    *object = (Object){0};
    heap_init(&object->header, HEAP_OBJECT, false);
    return object;
}

// Adds a key the object hasn't got, last
static void object_append(Object* const object, Name const* const key, Value const value)
{
    if (object->count == object->capacity)
    {
        object->capacity = object->capacity ? object->capacity * 2 : 4;
        object->fields = reallocate(object->fields, sizeof(Field) * object->capacity);
    }
    object->fields[object->count++] = (Field){.key = key, .value = value};
    // The index stays at most half full: add to it while there's room, build a bigger one when there isn't
    if (object->index && object->count * 2 <= object->index_capacity)
        index_put(object->index, object->index_capacity, key, object->count - 1);
    else if (object->count > OBJECT_LINEAR_LIMIT)
        object_reindex(object);            // the first index, or a bigger one
}

// Sets a field of an object being built, or of one no one else can see
static void object_set(Object* const object, Name const* const key, Value const value)
{
    uint32_t i = object_position(object, key);
    if (i < object->count)
        object->fields[i].value = value;
    else
        object_append(object, key, value);
}

// A copy of the object no one else sees
static Object* object_copy(Object const* const object)
{
    Object* copy = new_object();
    copy->tag = object->tag;
    copy->capacity = object->count + 1;
    copy->fields = allocate(sizeof(Field) * copy->capacity);
    memcpy(copy->fields, object->fields, sizeof(Field) * object->count);
    copy->count = object->count;
    if (object->index)
    {                    // the fields are where they were, so the index stays right
        copy->index = allocate(sizeof(uint32_t) * object->index_capacity);
        memcpy(copy->index, object->index, sizeof(uint32_t) * object->index_capacity);
        copy->index_capacity = object->index_capacity;
    }
    return copy;
}

// A second reference to the value is made: from now on, an update copies it. Only lists and objects are ever
// updated, so they're the only ones that carry the mark.
static void share(Value const value)
{
    if (value.kind == VALUE_LIST)
        value.list->header.shared = true;
    else if (value.kind == VALUE_OBJECT)
        value.object->header.shared = true;
}

// A function with no clauses yet: top-level verbs are permanent, literals made while running are collectable
static Function* new_function(bool const permanent)
{
    Function* function = pool_get(&function_pool);
    *function = (Function){0};
    heap_init(&function->header, HEAP_FUNCTION, permanent);
    return function;
}

// A frame's Environment: outside the heap until a closure captures it
static Environment* new_environment(void)
{
    Environment* environment = pool_get(&environment_pool);
    environment->header = (HeapObject){.type = HEAP_ENVIRONMENT};   // not in the heap's list
    environment->parent = NULL;
    environment->count = 0;
    environment->extra_capacity = 0;
    environment->extra_values = NULL;
    return environment;
}

// Gives an object's memory back: the parts it owns to free, the object itself to its pool (a string isn't pooled:
// its size varies). A view of a list doesn't own its items.
static void free_object(HeapObject* const object)
{
    switch ((HeapType)object->type)
    {
        case HEAP_STRING:
            free(object);
            break;
        case HEAP_LIST:
        {
            List* list = (List*)object;
            if (list->base == list)
                free(list->items);
            pool_put(&list_pool, list);
            break;
        }
        case HEAP_OBJECT:
            free(((Object*)object)->fields);
            free(((Object*)object)->index);
            pool_put(&object_pool, object);
            break;
        case HEAP_FUNCTION:
            pool_put(&function_pool, object);
            break;
        case HEAP_ENVIRONMENT:
            free(((Environment*)object)->extra_values);
            pool_put(&environment_pool, object);
            break;
    }
}

// An Environment no closure captured has nothing left that can reach it
static void release_environment(Environment* const environment)
{
    if (environment && !environment->header.listed)
        free_object(&environment->header);
}

// Slot k of an Environment: the first ENVIRONMENT_INLINE_SLOTS inline, the rest in extra_values
static Value* environment_slot(Environment* const environment, uint32_t const slot)
{
    return slot < ENVIRONMENT_INLINE_SLOTS ? &environment->inline_values[slot] : &environment->extra_values[slot - ENVIRONMENT_INLINE_SLOTS];
}

// Ready for a clause with this many slots, none bound yet. The extra room only grows, so trying clause after
// clause in the same Environment allocates at most once.
static void environment_reset(Environment* const environment, uint32_t const slots)
{
    if (slots > ENVIRONMENT_INLINE_SLOTS && slots - ENVIRONMENT_INLINE_SLOTS > environment->extra_capacity)
    {
        environment->extra_capacity = slots - ENVIRONMENT_INLINE_SLOTS;
        environment->extra_values = reallocate(environment->extra_values, sizeof(Value) * environment->extra_capacity);
    }
    environment->count = slots;
    for (uint32_t k = 0; k < slots; k++)
        environment_slot(environment, k)->kind = VALUE_UNBOUND;
}

// The objects a collection still has to look inside
typedef VECTOR(HeapObject*) Work;

// Adds what a value points to, if it points to anything: numbers, booleans and tags live in the value itself
static void work_value(Work* const work, Value const value)
{
    switch (value.kind)
    {
        case VALUE_STRING: VECTOR_PUSH(*work, &value.string->header); break;
        case VALUE_LIST: VECTOR_PUSH(*work, &value.list->header); break;
        case VALUE_OBJECT: VECTOR_PUSH(*work, &value.object->header); break;
        case VALUE_FUNCTION: VECTOR_PUSH(*work, &value.function->header); break;
        default: break;
    }
}

// Adds the objects this one holds. A view holds its base list, which holds the items.
static void trace(HeapObject const* const heap_object, Work* const work)
{
    switch ((HeapType)heap_object->type)
    {
        case HEAP_STRING:
            break;
        case HEAP_LIST:
        {
            List const* list = (List const*)heap_object;
            if (list->base != list)
                VECTOR_PUSH(*work, (HeapObject*)&list->base->header);
            else if (list->references)
                for (uint32_t i = 0; i < list->end; i++)
                    work_value(work, list->items[i]);
            break;
        }
        case HEAP_OBJECT:
        {
            Object const* object = (Object const*)heap_object;
            for (uint32_t i = 0; i < object->count; i++)
                work_value(work, object->fields[i].value);
            break;
        }
        case HEAP_FUNCTION:
        {
            Function const* function = (Function const*)heap_object;
            if (function->environment)
                VECTOR_PUSH(*work, &function->environment->header);
            break;
        }
        case HEAP_ENVIRONMENT:
        {
            Environment const* environment = (Environment const*)heap_object;
            for (uint32_t i = 0; i < environment->count; i++)
                work_value(work, i < ENVIRONMENT_INLINE_SLOTS ? environment->inline_values[i] : environment->extra_values[i - ENVIRONMENT_INLINE_SLOTS]);   // unbound: not a heap kind
            if (environment->parent)
                VECTOR_PUSH(*work, &environment->parent->header);
            break;
        }
    }
}

// Marks everything reachable from the roots in work, then frees the rest
static void heap_collect(Work* const work)
{
    while (work->length)
    {
        HeapObject* heap_object = work->items[--work->length];
        if (!heap_object || heap_object->marked || heap_object->permanent)
            continue;
        if (!heap_object->listed)
        {            // a frame's Environment: reached only from the roots, so no cycle comes back to it
            trace(heap_object, work);
            continue;
        }
        heap_object->marked = true;
        trace(heap_object, work);
    }
    size_t live = 0;
    HeapObject** link = &heap.all;
    while (*link)
    {
        HeapObject* heap_object = *link;
        if (heap_object->marked)
        {
            heap_object->marked = false;
            live++;
            link = &heap_object->next;
        }
        else
        {
            *link = heap_object->next;
            free_object(heap_object);
        }
    }
    heap.since = 0;
    heap.threshold = live > HEAP_MINIMUM ? live : HEAP_MINIMUM;   // the next collection, once the heap has doubled
}

// ---------------------------------------------------------------------------
// Equality and printing
// ---------------------------------------------------------------------------

// Structural equality, the meaning of ==: lists item by item, objects as sets of keys (the same tag, the same keys
// with equal values, whatever their order), functions only when they're the same function.
static bool equal(Value const first, Value const second)
{
    if (first.kind != second.kind)
        return false;
    switch ((ValueKind)first.kind)
    {
        case VALUE_NUMBER: return first.number == second.number;
        case VALUE_BOOLEAN: return first.boolean == second.boolean;
        case VALUE_TAG: return first.tag == second.tag;
        case VALUE_STRING: return first.string->length == second.string->length && memcmp(first.string->chars, second.string->chars, first.string->length) == 0;
        case VALUE_LIST:
        {
            List const* first_list = first.list;
            List const* second_list = second.list;
            // The same items, seen the same way: equal without looking at them
            if (first_list == second_list || (first_list->base == second_list->base && first_list->begin == second_list->begin && first_list->end == second_list->end))
                return true;
            size_t length = list_length(first_list);
            if (length != list_length(second_list))
                return false;
            for (size_t i = 0; i < length; i++)
                if (!equal(*list_at(first_list, i), *list_at(second_list, i)))
                    return false;
            return true;
        }
        case VALUE_OBJECT:
        {
            Object const* first_object = first.object;
            Object const* second_object = second.object;
            if (first_object->tag != second_object->tag || first_object->count != second_object->count)
                return false;
            for (uint32_t i = 0; i < first_object->count; i++)
            {
                Value const* other = object_find(second_object, first_object->fields[i].key);
                if (!other || !equal(first_object->fields[i].value, *other))
                    return false;
            }
            return true;
        }
        case VALUE_FUNCTION: return first.function == second.function;
    }
    return false;
}

// As JavaScript prints numbers: 120, 3.14159, 0.30000000000000004, 1e+21
static void format_number(CharBuffer* const buffer, double const number)
{
    if (isnan(number))
    {
        buffer_add_string(buffer, "NaN");
        return;
    }
    if (isinf(number))
    {
        buffer_add_string(buffer, number > 0 ? "Infinity" : "-Infinity");
        return;
    }
    if (number == 0)
    {
        buffer_add_string(buffer, "0");
        return;
    }
    // The fewest digits that read back as the same number
    char scratch[64] = {0};
    for (int precision = 0; precision < 17; precision++)
    {
        snprintf(scratch, sizeof scratch, "%.*e", precision, number);
        if (strtod(scratch, NULL) == number)
            break;
    }
    // scratch is d.ddde+x: take the sign, the digits without the point, and the exponent, then lay them out
    // as JavaScript does: plain up to 21 digits before the point, 0.00000ddd with up to 5 zeros after it, else
    // d.ddde+x
    char const* cursor = scratch;
    if (*cursor == '-')
    {
        buffer_add_char(buffer, '-');
        cursor++;
    }
    char digits[32] = {0};
    int digit_count = 0;
    for (; *cursor && *cursor != 'e'; cursor++)
        if (*cursor != '.')
            digits[digit_count++] = *cursor;
    int exponent = atoi(cursor + 1);
    while (digit_count > 1 && digits[digit_count - 1] == '0')
        digit_count--;
    int point = exponent + 1;   // where the decimal point goes, counted in digits
    if (digit_count <= point && point <= 21)
    {
        buffer_add(buffer, digits, (size_t)digit_count);
        for (int i = digit_count; i < point; i++)
            buffer_add_char(buffer, '0');
    }
    else if (0 < point && point <= 21)
    {
        buffer_add(buffer, digits, (size_t)point);
        buffer_add_char(buffer, '.');
        buffer_add(buffer, digits + point, (size_t)(digit_count - point));
    }
    else if (-6 < point && point <= 0)
    {
        buffer_add_string(buffer, "0.");
        for (int i = point; i < 0; i++)
            buffer_add_char(buffer, '0');
        buffer_add(buffer, digits, (size_t)digit_count);
    }
    else
    {
        buffer_add_char(buffer, digits[0]);
        if (digit_count > 1)
        {
            buffer_add_char(buffer, '.');
            buffer_add(buffer, digits + 1, (size_t)(digit_count - 1));
        }
        buffer_format(buffer, "e%c%d", point - 1 >= 0 ? '+' : '-', abs(point - 1));
    }
}

// A value as show prints it. top: the value itself is being shown, so a string prints as its text; inside a
// list or an object, strings print quoted, as they're written in code.
static void format_value(CharBuffer* const buffer, Value const value, bool const top)
{
    switch ((ValueKind)value.kind)
    {
        case VALUE_STRING:
            if (top)
            {
                buffer_add(buffer, value.string->chars, value.string->length);
            }
            else
            {
                buffer_add_char(buffer, '"');
                for (size_t i = 0; i < value.string->length; i++)
                {
                    char character = value.string->chars[i];
                    if (character == '"' || character == '\\')
                        buffer_add_char(buffer, '\\');
                    buffer_add_char(buffer, character);
                }
                buffer_add_char(buffer, '"');
            }
            return;
        case VALUE_NUMBER: format_number(buffer, value.number); return;
        case VALUE_BOOLEAN: buffer_add_string(buffer, value.boolean ? "true" : "false"); return;
        case VALUE_TAG: buffer_add_string(buffer, value.tag->text); return;
        case VALUE_LIST:
            buffer_add_char(buffer, '[');
            for (size_t i = 0; i < list_length(value.list); i++)
            {
                if (i)
                    buffer_add_char(buffer, ' ');
                format_value(buffer, *list_at(value.list, i), false);
            }
            buffer_add_char(buffer, ']');
            return;
        case VALUE_OBJECT:
        {
            buffer_add_char(buffer, '(');
            bool first = true;
            if (value.object->tag)
            {
                buffer_add_string(buffer, value.object->tag->text);
                first = false;
            }
            for (uint32_t i = 0; i < value.object->count; i++)
            {
                if (!first)
                    buffer_add_char(buffer, ' ');
                first = false;
                buffer_add_string(buffer, value.object->fields[i].key->text);
                buffer_add_char(buffer, '=');
                format_value(buffer, value.object->fields[i].value, false);
            }
            buffer_add_char(buffer, ')');
            return;
        }
        case VALUE_FUNCTION:
            if (value.function->name)
            {
                buffer_add_char(buffer, '\'');
                buffer_add_string(buffer, value.function->name);
            }
            else
            {
                buffer_add_string(buffer, "{...}");
            }
            return;
    }
}

// The text of a value, owned by the caller
static char* show(Value const value, bool const top)
{
    CharBuffer buffer = {0};
    format_value(&buffer, value, top);
    return buffer_take(&buffer);
}

// ---------------------------------------------------------------------------
// Patterns and instructions
// ---------------------------------------------------------------------------

typedef struct Subpattern Subpattern;

// One input of a clause, as in name:type=value. slot: where the value goes in the clause's Environment (-1 for _
// and for no name); verb: bound with ' (only matches functions); type: a type node to match; subpattern: a
// literal, a structure or another name (NULL for none)
struct Pattern
{
    int slot;
    bool verb;
    Node const* type;
    Subpattern* subpattern;
};
typedef struct Pattern Pattern;

typedef VECTOR(Pattern) Patterns;

// A key in an object pattern, and the pattern its value must match
struct SubpatternField
{
    Name const* key;
    Pattern pattern;
};
typedef struct SubpatternField SubpatternField;

enum SubpatternKind
{
    SUBPATTERN_LITERAL,  // =0, ="x", =#red: the value must equal the literal
    SUBPATTERN_ALIAS,    // =name: the value is bound under a second name too
    SUBPATTERN_LIST,     // =[a b rest...]
    SUBPATTERN_OBJECT    // =(#tag x y=p rest...)
};
typedef enum SubpatternKind SubpatternKind;

struct Subpattern
{
    SubpatternKind kind;
    Value literal;
    int alias_slot;   // =name
    Patterns before;  // lists: the items before the rest...
    Patterns after;   // and those after it, matched from the end
    Pattern rest;     // lists and objects
    bool has_rest;
    Tag const* tag;   // objects
    VECTOR(SubpatternField) fields;
};

// What an instruction does. Builders compile to a start, their contents, and an end: [a b] is MARK a b LIST, and
// (#t x= 1) is OBJECT_BEGIN #t OBJECT_TAG 1 FIELD x OBJECT_END.
enum Operation
{
    OPERATION_PUSH,           // pushes a literal
    OPERATION_LOCAL,          // a name a pattern bound: pushes its value, or calls it if it's a verb
    OPERATION_WORD,           // calls a top-level verb
    OPERATION_QUOTED_LOCAL,   // 'f for a verb a pattern bound: pushes it as a value
    OPERATION_QUOTED_NAME,    // 'f for a top-level verb, '.x for an accessor, '. for apply: pushes it
    OPERATION_APPLY,          // . : calls the function on top
    OPERATION_ACCESS,         // .x : replaces the object on top with its field x
    OPERATION_SPREAD,         // ... in a list builder: pushes the items of the list on top
    OPERATION_MARK,           // [ : a list builder starts; what's below the mark can't be taken
    OPERATION_LIST,           // ] : everything above the mark becomes a list
    OPERATION_OBJECT_BEGIN,   // ( : an object builder starts
    OPERATION_OBJECT_SPREAD,  // name... : adds an object's fields to the one being built
    OPERATION_OBJECT_TAG,     // at the first key= (or the end): what's above the mark is the tag
    OPERATION_FIELD,          // after key= code: the one value the code left becomes the field
    OPERATION_OBJECT_END,     // ) : the object is made
    OPERATION_CLOSURE,        // {...} : pushes a function literal, with the Environment it closes over
    OPERATION_BIND            // -> p : the top values bound by patterns into this clause's Environment
};
typedef enum Operation Operation;

struct Instruction
{
    Operation operation;
    Position at;       // where it came from in the source, for errors
    Value value;       // PUSH: the literal
    Name const* name;  // LOCAL, WORD, QUOTED_LOCAL, QUOTED_NAME, ACCESS, FIELD: the name
    Clauses* clauses;  // CLOSURE: the literal's clauses
    Patterns* bind;    // BIND: the patterns after ->, matched against the top values
    uint32_t depth;    // LOCAL, QUOTED_LOCAL: how many Environments up the name is bound, and its slot there
    uint32_t slot;
    bool verb;         // LOCAL, QUOTED_LOCAL: bound with '
    bool move;         // LOCAL: the last read of the name, which hands the value over instead of sharing it
};
typedef struct Instruction Instruction;

typedef VECTOR(Instruction) Code;
typedef VECTOR(Name const*) NameList;

// One clause of a function: its input patterns and its compiled body
struct Clause
{
    size_t index;        // its place among its function's clauses
    signed char* order;  // cached comparisons with the other clauses, by index
    size_t order_length;
    size_t arity;        // how many inputs it takes from the stack
    Patterns patterns;
    int equality_count;  // repeated names: each repetition is an equality, more specific
    uint32_t slots;      // the size of its Environment: a slot per name it binds
    int rec_slot;        // a literal's clause: where rec goes (-1 if it has none)
    Code code;
    Position at;
};
typedef struct Clause Clause;

typedef VECTOR(Clause const*) ClauseReferences;

// Clauses indexed by their literals. For a function whose clauses all take the same number of inputs, the index
// picks the input where most clauses have a literal, and groups the clauses by it. Each group keeps, in their
// original order, the clauses with that literal and those with no literal there; a value with no group tries those.
struct Bucket
{
    Value key;
    ClauseReferences group;
};
typedef struct Bucket Bucket;

struct ClauseIndex
{
    size_t arity;              // what every clause takes
    size_t position;           // the input it looks at, counted from the deepest
    VECTOR(Bucket) buckets;    // a group per literal
    ClauseReferences generic;  // the clauses with no literal there, for any other value
};
typedef struct ClauseIndex ClauseIndex;

// The clauses of a function, in the order they were written
struct Clauses
{
    Clause* items;
    size_t length;
    size_t capacity;
    bool captures;  // a literal's: it uses a name bound around it, so keeps the Environment it's made in
    bool indexed;   // the index was worked out (it may not be worth having)
    ClauseIndex* index;
};

// rec: in a function literal, the literal itself, so an anonymous function can call itself
static Name* REC_NAME = NULL;

// The value of a literal node, if it's one (a number, a string, a boolean or a tag). Literals in the code are
// permanent; one made while running (a literal type being matched) is collectable.
static bool literal_value(Node const* const node, bool const permanent, Value* const out)
{
    switch (node->kind)
    {
        case NODE_NUMBER: *out = number_value(strtod(node->text, NULL)); return true;
        case NODE_STRING: *out = string_value(new_string(node->text + 1, strlen(node->text) - 2, permanent)); return true;
        case NODE_BOOLEAN: *out = boolean_value(strcmp(node->text, "true") == 0); return true;
        case NODE_TAG: *out = tag_value(intern(node->text)); return true;
        default: return false;
    }
}

// ---------------------------------------------------------------------------
// Scopes: every name is resolved while compiling, to a slot in the Environment of its clause or of one around it
// ---------------------------------------------------------------------------

// The names one clause binds, by slot. Scopes nest as literals do.
struct Scope
{
    NameList names;
    VECTOR(bool) verbs;     // bound with ': a read calls it
    VECTOR(bool) captured;  // read by a literal inside the clause: every read shares the value
    Node const* arrow;      // while compiling -> : the names before fresh can't be bound again
    size_t fresh;           // the first slot -> is binding
    int equality_count;     // names bound again: each repetition is an equality
    Clauses* owner;         // the literal the clause belongs to (null at the top level)
    struct Scope* parent;
};
typedef struct Scope Scope;

// The slot of a name in this scope only, or -1
static int scope_find(Scope const* const scope, Name const* const name)
{
    for (size_t k = 0; k < scope->names.length; k++)
        if (scope->names.items[k] == name)
            return (int)k;
    return -1;
}

// The slot for a name a pattern binds: a name bound again in the same clause means the same value
static int scope_bind(Scope* const scope, Name const* const name, bool const verb)
{
    int slot = scope_find(scope, name);
    if (slot >= 0 && scope->arrow && (size_t)slot < scope->fresh)
        load_error(scope->arrow, "%s is already bound in this clause, so -> can't bind it again", name->text);
    if (slot >= 0)
    {
        scope->equality_count++;
        return slot;
    }
    VECTOR_PUSH(scope->names, name);
    VECTOR_PUSH(scope->verbs, verb);
    VECTOR_PUSH(scope->captured, false);
    return (int)scope->names.length - 1;
}

// The names -> bound inside a builder end with it: their slots stay, but no name finds them
static void scope_hide(Scope const* const scope, size_t const from)
{
    for (size_t k = from; k < scope->names.length; k++)
        scope->names.items[k] = NULL;
}

// Where a name used in a body is bound: how many Environments up, and in which slot. False for a global.
// Each literal the name crosses on the way out uses a name bound around it, so it keeps the Environment it's made in.
static bool resolve(Scope const* const scope, Name const* const name, Instruction* const instruction)
{
    uint32_t depth = 0;
    for (Scope const* outer = scope; outer; outer = outer->parent, depth++)
    {
        int slot = scope_find(outer, name);
        if (slot < 0)
            continue;
        for (Scope const* inner = scope; inner != outer; inner = inner->parent)
            inner->owner->captures = true;
        if (outer != scope)
            ((Scope*)outer)->captured.items[slot] = true;
        instruction->depth = depth;
        instruction->slot = (uint32_t)slot;
        instruction->verb = outer->verbs.items[slot];
        return true;
    }
    return false;
}

// ---------------------------------------------------------------------------
// Compiling patterns
// ---------------------------------------------------------------------------

static Subpattern* compile_subpattern(Node const* const node, Scope* const scope);

// name:type=value, 'name (a verb) or _: the pattern for one input
static Pattern compile_pattern(Node const* const item, Scope* const scope)
{
    Pattern pattern = {.slot = -1, .type = item->first};
    Name const* name = NULL;
    if (item->text)
    {
        if (item->text[0] == '\'')
        {
            name = intern(item->text + 1);
            pattern.verb = true;
        }
        else if (strcmp(item->text, "_") != 0)
        {
            name = intern(item->text);
        }
    }
    if (item->second)
        pattern.subpattern = compile_subpattern(item->second, scope);
    if (name)
        pattern.slot = scope_bind(scope, name, pattern.verb);
    return pattern;
}

// The value part of a pattern: a literal, =name, a list or an object pattern. NULL for _, which matches anything.
static Subpattern* compile_subpattern(Node const* const node, Scope* const scope)
{
    Value literal = {0};
    if (literal_value(node, true, &literal))
    {
        Subpattern* subpattern = allocate_zeroed(sizeof(Subpattern));
        subpattern->kind = SUBPATTERN_LITERAL;
        subpattern->literal = literal;
        return subpattern;
    }
    switch (node->kind)
    {
        case NODE_ANY:
            return NULL;
        case NODE_NAME:
        {               // =name: binds the same value under another name
            Subpattern* subpattern = allocate_zeroed(sizeof(Subpattern));
            subpattern->kind = SUBPATTERN_ALIAS;
            subpattern->alias_slot = scope_bind(scope, intern(node->text), false);
            return subpattern;
        }
        case NODE_LIST:
        {
            Subpattern* subpattern = allocate_zeroed(sizeof(Subpattern));
            subpattern->kind = SUBPATTERN_LIST;
            for (int i = 0; i < node->count; i++)
            {
                Node const* child = node->children[i];
                if (child->kind == NODE_REPEAT)
                {
                    if (subpattern->has_rest)
                        load_error(child, "a list pattern can have only one ...");
                    subpattern->has_rest = true;
                    subpattern->rest = compile_pattern(child->first, scope);
                }
                else if (subpattern->has_rest)
                {
                    VECTOR_PUSH(subpattern->after, compile_pattern(child, scope));
                }
                else
                {
                    VECTOR_PUSH(subpattern->before, compile_pattern(child, scope));
                }
            }
            return subpattern;
        }
        case NODE_OBJECT:
        {
            Subpattern* subpattern = allocate_zeroed(sizeof(Subpattern));
            subpattern->kind = SUBPATTERN_OBJECT;
            for (int i = 0; i < node->count; i++)
            {
                Node const* child = node->children[i];
                if (child->kind == NODE_REPEAT)
                {
                    if (subpattern->has_rest)
                        load_error(child, "an object pattern can have only one ...");
                    subpattern->has_rest = true;
                    subpattern->rest = compile_pattern(child->first, scope);
                }
                else if (!child->text && child->second && child->second->kind == NODE_TAG)
                {
                    subpattern->tag = intern(child->second->text);
                }
                else if (child->text && strcmp(child->text, "_") != 0 && child->text[0] != '\'')
                {
                    // (x): key x, bound to x; (x=p): bound to p; (x=0), (pos=(...)): the field must match
                    Name const* key = intern(child->text);
                    Name const* name = key;
                    Pattern pattern = {.slot = -1, .type = child->first};
                    if (child->second && child->second->kind == NODE_NAME)
                    {
                        name = intern(child->second->text);
                    }
                    else if (child->second)
                    {
                        name = NULL;
                        pattern.subpattern = compile_subpattern(child->second, scope);
                    }
                    if (name)
                        pattern.slot = scope_bind(scope, name, false);
                    for (size_t existing = 0; existing < subpattern->fields.length; existing++)
                        if (subpattern->fields.items[existing].key == key)
                            load_error(child, "the key %s appears twice", child->text);
                    SubpatternField field = {.key = key, .pattern = pattern};
                    VECTOR_PUSH(subpattern->fields, field);
                }
                else
                {
                    load_error(child, "an object pattern holds keys, a tag and one ...");
                }
            }
            return subpattern;
        }
        default:
            load_error(node, "this kind of pattern isn't supported yet");
            return NULL;
    }
}

// ---------------------------------------------------------------------------
// Compiling bodies to instructions
// ---------------------------------------------------------------------------

static void compile_expression(Node const* const node, Code* const code, Scope* const scope);

// Is the name in the list?
static bool name_listed(NameList const* const list, Name const* const name)
{
    for (size_t i = 0; i < list->length; i++)
        if (list->items[i] == name)
            return true;
    return false;
}

// One clause: items are its input patterns, body its code. parent is the scope around it (NULL at the top level),
// owner the literal it belongs to. literal: the clause belongs to a function literal, so it binds rec.
static Clause compile_clause(Node* const* const items, int const count, Node* const* const body, int const body_count, Node const* const at, Scope* const parent, Clauses* const owner, bool const literal)
{
    Clause clause = {0};
    Scope scope = {0};
    scope.parent = parent;
    scope.owner = owner;
    for (int i = 0; i < count; i++)
        VECTOR_PUSH(clause.patterns, compile_pattern(items[i], &scope));
    clause.arity = clause.patterns.length;
    clause.equality_count = scope.equality_count;
    clause.rec_slot = literal && scope_find(&scope, REC_NAME) < 0 ? scope_bind(&scope, REC_NAME, true) : -1;   // a pattern's rec wins
    for (int i = 0; i < body_count; i++)
        compile_expression(body[i], &clause.code, &scope);
    clause.slots = (uint32_t)scope.names.length;
    // The last read of each name moves the value: the body is straight-line code, so nothing reads it after
    for (uint32_t k = 0; k < clause.slots; k++)
    {
        if (scope.captured.items[k])
            continue;
        for (size_t j = clause.code.length; j-- > 0;)
        {
            Instruction* instruction = &clause.code.items[j];
            if (instruction->operation == OPERATION_LOCAL && instruction->depth == 0 && instruction->slot == k)
            {
                instruction->move = true;
                break;
            }
        }
    }
    clause.at = (Position){.line = at->line, .column = at->column};
    free(scope.names.items);
    free(scope.verbs.items);
    free(scope.captured.items);
    return clause;
}

// An instruction, with the node's position for errors
static Instruction instruction(Operation const op, Node const* const node)
{
    return (Instruction){.operation = op, .at = {.line = node->line, .column = node->column}};
}

// An instruction that carries a name
static Instruction named_instruction(Operation const op, Node const* const node, char const* const name)
{
    Instruction result = instruction(op, node);
    result.name = intern(name);
    return result;
}

// A name in a body: a local (pushed, or called if it's a verb) or a global verb
static void compile_word(Node const* const node, char const* const name, Code* const code, Scope const* const scope)
{
    Instruction emitted = named_instruction(OPERATION_WORD, node, name);
    if (resolve(scope, emitted.name, &emitted))
        emitted.operation = OPERATION_LOCAL;
    VECTOR_PUSH(*code, emitted);
}

// Adds a clause last, numbering it: its index is how the comparisons cache finds it
static void push_clause(Clauses* const clauses, Clause clause)
{
    if (clauses->length == clauses->capacity)
    {
        clauses->capacity = clauses->capacity ? clauses->capacity * 2 : 4;
        clauses->items = reallocate(clauses->items, sizeof(Clause) * clauses->capacity);
    }
    clause.index = clauses->length;
    clauses->items[clauses->length++] = clause;
    clauses->indexed = false;        // the index, if any, is worked out again
    clauses->index = NULL;
}

// The clauses of {patterns => body ; ...}, or the one clause with no inputs of a block {code}
static Clauses* compile_function(Node const* const node, Scope* const parent, bool const literal)
{
    Clauses* clauses = allocate_zeroed(sizeof(Clauses));
    if (node->kind == NODE_BLOCK)
    {
        push_clause(clauses, compile_clause(NULL, 0, node->children, node->count, node, parent, clauses, literal));
    }
    else
    {
        for (int i = 0; i < node->count; i++)
        {
            Node const* clause_node = node->children[i];
            push_clause(clauses, compile_clause(clause_node->first->children, clause_node->first->count, clause_node->second->children, clause_node->second->count, clause_node, parent, clauses, literal));
        }
    }
    return clauses;
}

// (tag  spreads...  key= code  name...  key= code ...)
// Before the first key: code that leaves the tag, and computed spreads (code then ...). Written keys win over
// spreads wherever they are, and between spreads the later one wins.
static void compile_object_builder(Node const* const node, Code* const code, Scope* const scope)
{
    VECTOR_PUSH(*code, instruction(OPERATION_OBJECT_BEGIN, node));
    bool before = true;
    NameList keys = {0};
    for (int k = 0; k < node->count; k++)
    {
        Node const* child = node->children[k];
        if (child->kind == NODE_FIELD)
        {
            Name const* key = intern(child->text);
            if (name_listed(&keys, key))
                load_error(child, "the key %s appears twice", child->text);
            VECTOR_PUSH(keys, key);
            if (before)
                VECTOR_PUSH(*code, instruction(OPERATION_OBJECT_TAG, child));
            before = false;
            for (int j = 0; j < child->count; j++)
                compile_expression(child->children[j], code, scope);
            VECTOR_PUSH(*code, named_instruction(OPERATION_FIELD, child, child->text));
        }
        else if (child->kind == NODE_SPREAD)
        {
            if (child->first)
                compile_word(child->first, child->first->text, code, scope);
            VECTOR_PUSH(*code, instruction(OPERATION_OBJECT_SPREAD, child));
        }
        else
        {
            compile_expression(child, code, scope);
        }
    }
    free(keys.items);
    if (before)
        VECTOR_PUSH(*code, instruction(OPERATION_OBJECT_TAG, node));
    VECTOR_PUSH(*code, instruction(OPERATION_OBJECT_END, node));
}

// Compiles one element of a body. Names bound by -> inside a builder end with it: scope_hide.
static void compile_expression(Node const* const node, Code* const code, Scope* const scope)
{
    Value literal = {0};
    if (literal_value(node, true, &literal))
    {
        Instruction emitted = instruction(OPERATION_PUSH, node);
        emitted.value = literal;
        VECTOR_PUSH(*code, emitted);
        return;
    }
    switch (node->kind)
    {
        case NODE_NAME:
            if (strcmp(node->text, ".") == 0)
                VECTOR_PUSH(*code, instruction(OPERATION_APPLY, node));
            else
                compile_word(node, node->text, code, scope);
            return;
        case NODE_QUOTED_NAME:
        {              // 'name: a local verb, a global one, an accessor ('.x) or apply ('.)
            Instruction emitted = named_instruction(OPERATION_QUOTED_NAME, node, node->text + 1);
            if (node->text[1] != '.' && resolve(scope, emitted.name, &emitted))
                emitted.operation = OPERATION_QUOTED_LOCAL;
            VECTOR_PUSH(*code, emitted);
            return;
        }
        case NODE_ACCESS:
            VECTOR_PUSH(*code, named_instruction(OPERATION_ACCESS, node, node->text + 1));
            return;
        case NODE_SPREAD:
            VECTOR_PUSH(*code, instruction(OPERATION_SPREAD, node));
            return;
        case NODE_LIST:
        {
            size_t names = scope->names.length;
            VECTOR_PUSH(*code, instruction(OPERATION_MARK, node));
            for (int k = 0; k < node->count; k++)
                compile_expression(node->children[k], code, scope);
            VECTOR_PUSH(*code, instruction(OPERATION_LIST, node));
            scope_hide(scope, names);
            return;
        }
        case NODE_OBJECT:
        {
            size_t names = scope->names.length;
            compile_object_builder(node, code, scope);
            scope_hide(scope, names);
            return;
        }
        case NODE_BIND:
        {               // the values go into new slots of this clause's Environment: no closure, no call
            Instruction emitted = instruction(OPERATION_BIND, node);
            emitted.bind = allocate_zeroed(sizeof(Patterns));
            scope->arrow = node;
            scope->fresh = scope->names.length;
            for (int k = 0; k < node->count; k++)
                VECTOR_PUSH(*emitted.bind, compile_pattern(node->children[k], scope));
            scope->arrow = NULL;
            VECTOR_PUSH(*code, emitted);
            return;
        }
        case NODE_FUNCTION:
        case NODE_BLOCK:
        {
            Instruction emitted = instruction(OPERATION_CLOSURE, node);
            emitted.clauses = compile_function(node, scope, true);
            VECTOR_PUSH(*code, emitted);
            return;
        }
        case NODE_TYPED:                // :type=value: the type is a promise
            compile_expression(node->second, code, scope);
            return;
        default:
            load_error(node, "this can't be run yet");
    }
}

// ---------------------------------------------------------------------------
// Specificity: of the clauses that match, the most specific runs
// ---------------------------------------------------------------------------
// Comparisons give 1 (more specific), -1 (less), 0 (the same) or INCOMPARABLE (incomparable).

#define INCOMPARABLE 2

// Combines comparisons: more specific in one place and less in another is incomparable
struct SpecificityAccumulator
{
    bool more;
    bool less;
    bool incomparable;
};
typedef struct SpecificityAccumulator SpecificityAccumulator;

static void accumulate(SpecificityAccumulator* const accumulator, int const comparison)
{
    if (comparison == INCOMPARABLE)
        accumulator->incomparable = true;
    else if (comparison > 0)
        accumulator->more = true;
    else if (comparison < 0)
        accumulator->less = true;
}

// 1 when first is the greater, -1 when it's the smaller, 0 when they're equal. Flags count as 0 and 1, so
// (is_literal(first), is_literal(second)) gives 1 when only the first is a literal.
static int compare_numbers(size_t const first, size_t const second)
{
    return (first > second) - (first < second);
}

static int accumulated_result(SpecificityAccumulator const accumulator)
{
    if (accumulator.incomparable || (accumulator.more && accumulator.less))
        return INCOMPARABLE;
    if (accumulator.more)
        return 1;
    return accumulator.less ? -1 : 0;
}

// Is the pattern just a literal, like 0 or #red? The clause index groups clauses by these.
static bool is_literal(Pattern const* const pattern)
{
    return pattern->subpattern && pattern->subpattern->kind == SUBPATTERN_LITERAL;
}

static int compare_subpatterns(Subpattern const* first, Subpattern const* second);
static int compare_types(Node const* const first, Node const* const second);

static int compare_patterns(Pattern const* const first, Pattern const* const second)
{
    // A literal is a single value: more specific than anything else that matched it
    if (is_literal(first) || is_literal(second))
        return compare_numbers(is_literal(first), is_literal(second));
    SpecificityAccumulator accumulator = {0};
    accumulate(&accumulator, compare_subpatterns(first->subpattern, second->subpattern));
    accumulate(&accumulator, compare_types(first->type, second->type));
    accumulate(&accumulator, compare_numbers(first->verb, second->verb));
    return accumulated_result(accumulator);
}

// [a b] against [a b rest...] and the like. Patterns with items after the rest ([xs... last]) are incomparable.
static int compare_lists(Subpattern const* const first, Subpattern const* const second)
{
    if (first->after.length || second->after.length)
        return INCOMPARABLE;
    size_t first_fixed = first->before.length;
    size_t second_fixed = second->before.length;
    SpecificityAccumulator accumulator = {0};
    for (size_t i = 0; i < first_fixed && i < second_fixed; i++)
        accumulate(&accumulator, compare_patterns(&first->before.items[i], &second->before.items[i]));
    // Extra fixed items are more specific than the other's rest, unless that rest is typed and they aren't:
    // [x xs...] against [x:number...] is incomparable
    if (first_fixed > second_fixed)
    {
        accumulate(&accumulator, 1);
        for (size_t i = second_fixed; i < first_fixed; i++)
            if (second->has_rest)
                accumulate(&accumulator, compare_patterns(&first->before.items[i], &second->rest));
    }
    else if (first_fixed < second_fixed)
    {
        accumulate(&accumulator, -1);
        for (size_t i = first_fixed; i < second_fixed; i++)
            if (first->has_rest)
                accumulate(&accumulator, compare_patterns(&first->rest, &second->before.items[i]));
    }
    else if (first->has_rest != second->has_rest)
    {
        accumulate(&accumulator, first->has_rest ? -1 : 1);     // [i] is more specific than [i is...]
    }
    if (first->has_rest && second->has_rest)
        accumulate(&accumulator, compare_patterns(&first->rest, &second->rest));
    return accumulated_result(accumulator);
}

// The pattern for a key in an object pattern, or NULL
static Pattern const* subpattern_field(Subpattern const* const subpattern, Name const* const key)
{
    for (size_t i = 0; i < subpattern->fields.length; i++)
        if (subpattern->fields.items[i].key == key)
            return &subpattern->fields.items[i].pattern;
    return NULL;
}

// A tag, and every key, make a pattern more specific; so does having no rest (it matches fewer objects)
static int compare_objects(Subpattern const* const first, Subpattern const* const second)
{
    SpecificityAccumulator accumulator = {0};
    if (first->tag != second->tag)
    {
        if (!second->tag)
            accumulate(&accumulator, 1);
        else if (!first->tag)
            accumulate(&accumulator, -1);
        else
            accumulate(&accumulator, INCOMPARABLE);     // two different tags
    }
    for (size_t i = 0; i < first->fields.length; i++)
    {
        Pattern const* other = subpattern_field(second, first->fields.items[i].key);
        accumulate(&accumulator, other ? compare_patterns(&first->fields.items[i].pattern, other) : 1);
    }
    for (size_t i = 0; i < second->fields.length; i++)
        if (!subpattern_field(first, second->fields.items[i].key))
            accumulate(&accumulator, -1);
    if (first->has_rest != second->has_rest)
        accumulate(&accumulator, first->has_rest ? -1 : 1);
    return accumulated_result(accumulator);
}

// =name only gives a second name, so it doesn't count; no subpattern at all is the least specific
static int compare_subpatterns(Subpattern const* first, Subpattern const* second)
{
    if (first && first->kind == SUBPATTERN_ALIAS)
        first = NULL;
    if (second && second->kind == SUBPATTERN_ALIAS)
        second = NULL;
    if (!first && !second)
        return 0;
    if (!second)
        return 1;
    if (!first)
        return -1;
    if (first->kind == SUBPATTERN_LIST && second->kind == SUBPATTERN_LIST)
        return compare_lists(first, second);
    if (first->kind == SUBPATTERN_OBJECT && second->kind == SUBPATTERN_OBJECT)
        return compare_objects(first, second);
    return INCOMPARABLE;
}

// The same text, where NULL and "" are the same
static bool same_text(char const* const first, char const* const second)
{
    if (!first || !second)
        return (!first || !*first) && (!second || !*second);
    return strcmp(first, second) == 0;
}

// The same type, written the same way
static bool same_type(Node const* const first, Node const* const second)
{
    if (!first || !second)
        return first == second;
    if (first->kind != second->kind || !same_text(first->text, second->text) || first->count != second->count)
        return false;
    if (!same_type(first->first, second->first) || !same_type(first->second, second->second))
        return false;
    for (int i = 0; i < first->count; i++)
        if (!same_type(first->children[i], second->children[i]))
            return false;
    return true;
}

// Is the type one of the members of the union?
static bool union_has(Node const* const union_type, Node const* const type)
{
    if (union_type->kind != NODE_TYPE_UNION)
        return false;
    for (int i = 0; i < union_type->count; i++)
        if (same_type(union_type->children[i], type))
            return true;
    return false;
}

// A type is more specific than none, and a member of a union more specific than the union
static int compare_types(Node const* const first, Node const* const second)
{
    if (!first && !second)
        return 0;
    if (!second)
        return 1;
    if (!first)
        return -1;
    if (same_type(first, second))
        return 0;
    if (union_has(second, first))
        return 1;
    if (union_has(first, second))
        return -1;
    return INCOMPARABLE;
}

// Input by input, then repeated names: x x is more specific than x y
static int compare_clauses_uncached(Clause const* const first, Clause const* const second)
{
    if (first->arity != second->arity)
        return INCOMPARABLE;
    SpecificityAccumulator accumulator = {0};
    for (size_t i = 0; i < first->arity; i++)
        accumulate(&accumulator, compare_patterns(&first->patterns.items[i], &second->patterns.items[i]));
    accumulate(&accumulator, compare_numbers((size_t)first->equality_count, (size_t)second->equality_count));
    return accumulated_result(accumulator);
}

// Two clauses always compare the same way, so each comparison is worked out once
static int compare_clauses(Clause const* const first, Clause const* const second)
{
    enum
    {
        UNKNOWN = 3
    };
    Clause* cached_first = (Clause*)first;
    if (cached_first->order_length <= second->index)
    {
        size_t length = second->index + 1;
        cached_first->order = reallocate(cached_first->order, length);
        for (size_t i = cached_first->order_length; i < length; i++)
            cached_first->order[i] = UNKNOWN;
        cached_first->order_length = length;
    }
    if (cached_first->order[second->index] == UNKNOWN)
        cached_first->order[second->index] = (signed char)compare_clauses_uncached(first, second);
    return cached_first->order[second->index];
}

// ---------------------------------------------------------------------------
// Types at runtime: a matcher checks everything bounded by the type, without iterating over repetitions
// ---------------------------------------------------------------------------

// k:t in an object type
struct TypeField
{
    Name const* key;
    Node const* type;
};
typedef struct TypeField TypeField;

// An object type, (#tag k:t ...) taken apart for matching
struct ObjectType
{
    Tag const* tag;
    VECTOR(TypeField) fields;
    bool has_rest;
};
typedef struct ObjectType ObjectType;

// Object types, worked out once per type node: a table keyed by the node
static struct
{
    Node const** keys;
    ObjectType** values;
    size_t capacity;
    size_t count;
} object_types = {0};

// The first half of MurmurHash3's finalizer: mixes the high bits of the address into the low ones the table uses
static size_t hash_pointer(void const* const pointer)
{
    uintptr_t bits = (uintptr_t)pointer;
    bits ^= bits >> 33;
    bits *= 0xff51afd7ed558ccdULL;
    bits ^= bits >> 33;
    return (size_t)bits;
}

// Records an object type; the table is open-addressed and kept at most half full
static void object_types_put(Node const* const key, ObjectType* const value)
{
    if (object_types.count * 2 >= object_types.capacity)
    {
        size_t capacity = object_types.capacity ? object_types.capacity * 2 : 64;
        Node const** keys = allocate_zeroed(sizeof(Node*) * capacity);
        ObjectType** values = allocate_zeroed(sizeof(ObjectType*) * capacity);
        for (size_t i = 0; i < object_types.capacity; i++)
        {
            if (!object_types.keys[i])
                continue;
            size_t j = hash_pointer(object_types.keys[i]) & (capacity - 1);
            while (keys[j])
                j = (j + 1) & (capacity - 1);
            keys[j] = object_types.keys[i];
            values[j] = object_types.values[i];
        }
        free(object_types.keys);
        free(object_types.values);
        object_types.keys = keys;
        object_types.values = values;
        object_types.capacity = capacity;
    }
    size_t j = hash_pointer(key) & (object_types.capacity - 1);
    while (object_types.keys[j])
        j = (j + 1) & (object_types.capacity - 1);
    object_types.keys[j] = key;
    object_types.values[j] = value;
    object_types.count++;
}

// The object type of a node, taken apart the first time it's matched
static ObjectType const* object_type(Node const* const type)
{
    if (object_types.capacity)
    {
        for (size_t j = hash_pointer(type) & (object_types.capacity - 1); object_types.keys[j]; j = (j + 1) & (object_types.capacity - 1))
            if (object_types.keys[j] == type)
                return object_types.values[j];
    }
    ObjectType* result = allocate_zeroed(sizeof(ObjectType));
    for (int i = 0; i < type->count; i++)
    {
        Node const* child = type->children[i];
        if (child->kind == NODE_REPEAT)
        {
            result->has_rest = true;
        }
        else if (!child->text && child->second && child->second->kind == NODE_TAG)
        {
            result->tag = intern(child->second->text);
        }
        else if (child->text)
        {
            TypeField type_field = {.key = intern(child->text), .type = child->first};
            VECTOR_PUSH(result->fields, type_field);
        }
    }
    object_types_put(type, result);
    return result;
}

// Does the value fit the type? A type in an input pattern is a matcher, checked on every call. depth counts
// how many aliases deep the check is, so a recursive alias stops after one level.
static bool match_type(Node const* const type, Value const value, int const depth)
{
    switch (type->kind)
    {
        case NODE_TYPE_NAME:
        {
            char const* name = type->text;
            if (strcmp(name, "number") == 0)
                return value.kind == VALUE_NUMBER;
            if (strcmp(name, "string") == 0)
                return value.kind == VALUE_STRING;
            if (strcmp(name, "boolean") == 0)
                return value.kind == VALUE_BOOLEAN;
            if (strcmp(name, "_") == 0 || strcmp(name, "type") == 0)
                return true;
            Node const* alias = intern(name)->alias;   // a recursive alias is checked one level deep
            if (alias)
                return depth > 0 || match_type(alias, value, depth + 1);
            return true;                                // a type variable: it only exists before running
        }
        case NODE_TYPE_LITERAL:
        {
            Value literal = {0};
            return literal_value(type->first, false, &literal) && equal(literal, value);
        }
        case NODE_TYPE_UNION:
            for (int i = 0; i < type->count; i++)
                if (match_type(type->children[i], value, depth))
                    return true;
            return false;
        case NODE_TYPE_LIST:
        {
            if (value.kind != VALUE_LIST)
                return false;
            List const* list = value.list;
            size_t length = list_length(list);
            size_t count = (size_t)type->count;
            size_t rest_position = count;
            for (size_t i = 0; i < count; i++)
                if (type->children[i]->kind == NODE_REPEAT)
                {
                    rest_position = i;
                    break;
                }
            if (rest_position == count)
            {
                if (length != count)
                    return false;
                for (size_t i = 0; i < count; i++)
                    if (!match_type(type->children[i], *list_at(list, i), depth))
                        return false;
                return true;
            }
            size_t after = count - rest_position - 1;
            if (length < count - 1)
                return false;
            for (size_t i = 0; i < rest_position; i++)
                if (!match_type(type->children[i], *list_at(list, i), depth))
                    return false;
            for (size_t i = 0; i < after; i++)
                if (!match_type(type->children[rest_position + 1 + i], *list_at(list, length - after + i), depth))
                    return false;
            return true;
        }
        case NODE_TYPE_OBJECT:
        {
            if (value.kind != VALUE_OBJECT)
                return false;
            Object const* object = value.object;
            ObjectType const* shape = object_type(type);
            if (shape->tag ? object->tag != shape->tag : object->tag && !shape->has_rest)
                return false;
            for (size_t i = 0; i < shape->fields.length; i++)
            {
                Value const* found = object_find(object, shape->fields.items[i].key);
                if (!found)
                    return false;
                if (shape->fields.items[i].type && !match_type(shape->fields.items[i].type, *found, depth))
                    return false;
            }
            return shape->has_rest || object->count == shape->fields.length;
        }
        case NODE_TYPE_FUNCTION:
            return value.kind == VALUE_FUNCTION;
        default:
            return false;
    }
}

// ---------------------------------------------------------------------------
// The VM's state
// ---------------------------------------------------------------------------

// A running body: its code, where it is in it, and the Environment of the clause it's the body of
struct Frame
{
    Instruction* code;
    size_t length;
    size_t instruction_index;  // the next instruction to run
    Environment* environment;
};
typedef struct Frame Frame;

// An object builder being run: ( ... ) collects its parts here, and makes the object at the )
struct Builder
{
    Tag const* tag;         // the written tag, which wins
    Tag const* spread_tag;  // the tag of the last object spread
    Object* base;           // what the spreads add up to: the first one itself when no one else sees it, or a copy
    Fields fields;          // the written keys, which win over spreads wherever they are
};
typedef struct Builder Builder;

// A clause that matched, with the Environment its patterns bound
struct Match
{
    Clause const* clause;
    Environment* environment;
};
typedef struct Match Match;

static VECTOR(Value) stack = {0};
static size_t stack_floor = 0;                // the innermost builder's mark: values below it can't be taken
static VECTOR(size_t) marks = {0};            // the floors of the builders around it, to go back to
static VECTOR(Builder) builders = {0};        // kept when popped, to reuse their memory
static VECTOR(Frame) frames = {0};
static VECTOR(Match) others = {0};            // invoke's: the matching clauses, when more than one matches
static Function* apply_function = NULL;       // '. as a value: calling it calls the function on top
static Clauses no_clauses = {0};              // for functions made only of a native clause
static Position current = {.line = 1, .column = 1};   // the instruction running, for errors raised inside natives
static Environment* pending = NULL;                 // the Environment the next clause tried binds into

// Takes the top value; an error if there's none above the floor
static Value pop(Position const at)
{
    if (stack.length <= stack_floor)
        runtime_error(at, stack.length == 0 ? "the stack is empty" : "this takes a value from below the builder's mark");
    return stack.items[--stack.length];
}

// Out of line, so push stays small enough to inline
static void grow_stack(void)
{
    VECTOR_GROW(stack);
}

// Inline, so a value goes from registers to the stack: through a copy in memory, the copy is read back right after
// it's written, field by field, and the CPU stalls until the writes land
static inline void push(Value const value)
{
    if (stack.length == stack.capacity)
        grow_stack();
    stack.items[stack.length++] = value;
}

// The field key of an object: an error if it isn't an object or hasn't got the key
static Value const* field(Value const object, Name const* const key, Position const at)
{
    if (object.kind != VALUE_OBJECT)
        runtime_error(at, ".%s needs an object, found %s", key->text, show(object, false));
    Value const* found = object_find(object.object, key);
    if (!found)
        runtime_error(at, "%s has no %s", show(object, false), key->text);
    return found;
}

// Sets a key in a builder's written fields, replacing it if it's there
static void set_field(Fields* const fields, Name const* const key, Value const value)
{
    for (size_t i = 0; i < fields->length; i++)
    {
        if (fields->items[i].key == key)
        {
            fields->items[i].value = value;
            return;
        }
    }
    Field entry = {.key = key, .value = value};
    VECTOR_PUSH(*fields, entry);
}

// ---------------------------------------------------------------------------
// Natives: the C side of the prelude's (#native lib= name=) clauses
// ---------------------------------------------------------------------------

// Arithmetic on two numbers, x and y: expr computes the result from them
#define NATIVE_ARITHMETIC(name, expr)                                                       \
    static int name(Value const* const arguments, Value* const out, void const* const data) \
    {                                                                                       \
        (void)data;                                                                         \
        if (arguments[0].kind != VALUE_NUMBER || arguments[1].kind != VALUE_NUMBER)         \
            return NATIVE_NO_MATCH;                                                         \
        double x = arguments[0].number;                                                     \
        double y = arguments[1].number;                                                     \
        *out = number_value(expr);                                                          \
        return NATIVE_VALUE;                                                                \
    }

// clang-format off: it would read x * y as a declaration and write x* y
NATIVE_ARITHMETIC(native_subtract, x - y)
NATIVE_ARITHMETIC(native_multiply, x * y)
NATIVE_ARITHMETIC(native_divide, x / y)
NATIVE_ARITHMETIC(native_modulo, fmod(x, y))
// clang-format on

// Strings by their bytes; a prefix comes first
static int compare_strings(String const* const first, String const* const second)
{
    size_t length = first->length < second->length ? first->length : second->length;
    int comparison = memcmp(first->chars, second->chars, length);
    if (comparison)
        return comparison;
    return compare_numbers(first->length, second->length);
}

// Numbers or strings, in order
#define NATIVE_COMPARISON(name, op)                                                               \
    static int name(Value const* const arguments, Value* const out, void const* const data)       \
    {                                                                                             \
        (void)data;                                                                               \
        if (arguments[0].kind == VALUE_NUMBER && arguments[1].kind == VALUE_NUMBER)               \
            *out = boolean_value(arguments[0].number op arguments[1].number);                     \
        else if (arguments[0].kind == VALUE_STRING && arguments[1].kind == VALUE_STRING)          \
            *out = boolean_value(compare_strings(arguments[0].string, arguments[1].string) op 0); \
        else                                                                                      \
            return NATIVE_NO_MATCH;                                                               \
        return NATIVE_VALUE;                                                                      \
    }

NATIVE_COMPARISON(native_less, <)
NATIVE_COMPARISON(native_greater, >)
NATIVE_COMPARISON(native_less_or_equal, <=)
NATIVE_COMPARISON(native_greater_or_equal, >=)

// + adds numbers and joins strings
static int native_add(Value const* const arguments, Value* const out, void const* const data)
{
    (void)data;
    if (arguments[0].kind == VALUE_NUMBER && arguments[1].kind == VALUE_NUMBER)
    {
        *out = number_value(arguments[0].number + arguments[1].number);
    }
    else if (arguments[0].kind == VALUE_STRING && arguments[1].kind == VALUE_STRING)
    {
        String const* left = arguments[0].string;
        String const* right = arguments[1].string;
        String* string = new_blank_string(left->length + right->length, false);
        memcpy(string->chars, left->chars, left->length);
        memcpy(string->chars + left->length, right->chars, right->length);
        *out = string_value(string);
    }
    else
    {
        return NATIVE_NO_MATCH;
    }
    return NATIVE_VALUE;
}

static int native_equal(Value const* const arguments, Value* const out, void const* const data)
{
    (void)data;
    *out = boolean_value(equal(arguments[0], arguments[1]));
    return NATIVE_VALUE;
}

static int native_not_equal(Value const* const arguments, Value* const out, void const* const data)
{
    (void)data;
    *out = boolean_value(!equal(arguments[0], arguments[1]));
    return NATIVE_VALUE;
}

// The text show would print
static int native_to_string(Value const* const arguments, Value* const out, void const* const data)
{
    (void)data;
    char* text = show(arguments[0], true);
    *out = string_value(new_string(text, strlen(text), false));
    free(text);
    return NATIVE_VALUE;
}

// get, set, has, keys, remove: a list is a table from indices to values and an object one from strings to values,
// so one verb works on both. Every value inside a list or an object is already shared, so reading one out needs no
// marking, and one put in is marked. An update is in place when no one else sees the list or object.

// The list's index i, or NULL
static Value const* list_slot(List const* const list, Value const index)
{
    if (index.kind != VALUE_NUMBER)
        return NULL;
    double position = index.number;
    if (position < 0 || position >= (double)list_length(list) || position != floor(position))
        return NULL;
    return list_at(list, (size_t)position);
}

// The object's value at the key, or NULL
static Value const* object_slot(Object const* const object, Value const key)
{
    if (key.kind != VALUE_STRING)
        return NULL;
    Name const* name = find_name(key.string->chars, key.string->length);
    return name ? object_find(object, name) : NULL;
}

// a b range: [a a+1 ... ] while below b, made in one step
static int native_range(Value const* const arguments, Value* const out, void const* const data)
{
    (void)data;
    if (arguments[0].kind != VALUE_NUMBER || arguments[1].kind != VALUE_NUMBER)
        return NATIVE_NO_MATCH;
    double from = arguments[0].number;
    double to = arguments[1].number;
    double count = to > from ? ceil(to - from) : 0;
    if (count > 4e9)
        return NATIVE_NO_MATCH;
    size_t length = (size_t)count;
    Value* items = allocate(sizeof(Value) * (length ? length : 1));
    for (size_t k = 0; k < length; k++)
        items[k] = number_value(from + (double)k);
    *out = list_value(new_list(items, length));
    return NATIVE_VALUE;
}

// l i get, o k get: the value there, or #none
static int native_get(Value const* const arguments, Value* const out, void const* const data)
{
    (void)data;
    Value const* found = NULL;
    if (arguments[0].kind == VALUE_LIST && arguments[1].kind == VALUE_NUMBER)
        found = list_slot(arguments[0].list, arguments[1]);
    else if (arguments[0].kind == VALUE_OBJECT && arguments[1].kind == VALUE_STRING)
        found = object_slot(arguments[0].object, arguments[1]);
    else
        return NATIVE_NO_MATCH;
    *out = found ? *found : tag_value(intern("#none"));
    return NATIVE_VALUE;
}

// l i v set: the list with its index i replaced, which must be in it. o k v set: the object with the key k added or
// replaced, as (o... k= v) does.
static int native_set(Value const* const arguments, Value* const out, void const* const data)
{
    (void)data;
    if (arguments[0].kind == VALUE_LIST)
    {
        List* list = arguments[0].list;
        Value const* slot = list_slot(list, arguments[1]);
        if (!slot)
            return NATIVE_NO_MATCH;
        size_t i = (size_t)(slot - list_at(list, 0));
        size_t length = list_length(list);
        share(arguments[2]);
        if (list->base == list && !list->header.shared)
        {       // no one else sees it: in place, and the result is the list itself
            list->items[i] = arguments[2];
            list->references = list->references || is_reference(arguments[2]);
            return NATIVE_VALUE;
        }
        Value* items = allocate(sizeof(Value) * length);
        memcpy(items, list_at(list, 0), sizeof(Value) * length);
        items[i] = arguments[2];
        *out = list_value(new_list(items, length));
        return NATIVE_VALUE;
    }
    if (arguments[0].kind != VALUE_OBJECT || arguments[1].kind != VALUE_STRING)
        return NATIVE_NO_MATCH;
    Object* object = arguments[0].object;
    share(arguments[2]);
    if (object->header.shared)
        object = object_copy(object);
    object_set(object, intern_length(arguments[1].string->chars, arguments[1].string->length), arguments[2]);
    *out = object_value(object);
    return NATIVE_VALUE;
}

// l i has, o k has: whether there's a value there
static int native_has(Value const* const arguments, Value* const out, void const* const data)
{
    (void)data;
    if (arguments[0].kind == VALUE_LIST && arguments[1].kind == VALUE_NUMBER)
        *out = boolean_value(list_slot(arguments[0].list, arguments[1]) != NULL);
    else if (arguments[0].kind == VALUE_OBJECT && arguments[1].kind == VALUE_STRING)
        *out = boolean_value(object_slot(arguments[0].object, arguments[1]) != NULL);
    else
        return NATIVE_NO_MATCH;
    return NATIVE_VALUE;
}

// For qsort: keys by their bytes, a prefix first
static int compare_keys(void const* const first_element, void const* const second_element)
{
    Name const* first = *(Name const* const*)first_element;
    Name const* second = *(Name const* const*)second_element;
    int comparison = memcmp(first->text, second->text, first->length < second->length ? first->length : second->length);
    return comparison ? comparison : (first->length > second->length) - (first->length < second->length);
}

// o keys: the object's keys, as strings, sorted by their bytes. An object is a set of keys, so equal objects give
// equal lists; the order they were written in is only how show prints them.
static int native_keys(Value const* const arguments, Value* const out, void const* const data)
{
    (void)data;
    if (arguments[0].kind != VALUE_OBJECT)
        return NATIVE_NO_MATCH;
    Object const* object = arguments[0].object;
    Name const** sorted = allocate(sizeof(Name*) * (object->count ? object->count : 1));
    for (uint32_t i = 0; i < object->count; i++)
        sorted[i] = object->fields[i].key;
    qsort(sorted, object->count, sizeof(Name*), compare_keys);
    Value* items = allocate(sizeof(Value) * (object->count ? object->count : 1));
    for (uint32_t i = 0; i < object->count; i++)
        items[i] = string_value(new_string(sorted[i]->text, sorted[i]->length, false));
    free(sorted);
    *out = list_value(new_list(items, object->count));
    return NATIVE_VALUE;
}

// For qsort: fields by their keys
static int compare_fields(void const* const first_element, void const* const second_element)
{
    return compare_keys(&((Field const*)first_element)->key, &((Field const*)second_element)->key);
}

// o sort: the same object with its keys in sorted order, the order keys gives. It's == to o: the order is only how
// show prints it, so this makes equal objects print the same.
static int native_sort(Value const* const arguments, Value* const out, void const* const data)
{
    (void)data;
    if (arguments[0].kind != VALUE_OBJECT)
        return NATIVE_NO_MATCH;
    Object* object = arguments[0].object;
    if (object->header.shared)
        object = object_copy(object);
    qsort(object->fields, object->count, sizeof(Field), compare_fields);
    if (object->index)
        object_reindex(object);                   // the fields moved
    *out = object_value(object);
    return NATIVE_VALUE;
}

// o k remove: the object without the key k, the same object if it hasn't got it
static int native_remove(Value const* const arguments, Value* const out, void const* const data)
{
    (void)data;
    if (arguments[0].kind != VALUE_OBJECT || arguments[1].kind != VALUE_STRING)
        return NATIVE_NO_MATCH;
    Object* object = arguments[0].object;
    Name const* name = find_name(arguments[1].string->chars, arguments[1].string->length);
    uint32_t i = name ? object_position(object, name) : object->count;
    if (i == object->count)
        return NATIVE_VALUE;         // nothing to remove: out already holds the object
    if (object->header.shared)
        object = object_copy(object);
    memmove(object->fields + i, object->fields + i + 1, sizeof(Field) * (object->count - i - 1));   // the others keep their order
    object->count--;
    if (object->index)
        object_reindex(object);                   // the fields after it moved
    *out = object_value(object);
    return NATIVE_VALUE;
}

// "12", " -3.5 ": a number; anything else isn't
static bool parse_number(char const* const source_text, size_t const length, double* const out)
{
    size_t i = 0;
    while (i < length && (source_text[i] == ' ' || (source_text[i] >= '\t' && source_text[i] <= '\r')))
        i++;
    size_t start = i;
    if (i < length && source_text[i] == '-')
        i++;
    size_t digits = i;
    while (i < length && source_text[i] >= '0' && source_text[i] <= '9')
        i++;
    if (i == digits)
        return false;
    if (i < length && source_text[i] == '.')
    {
        i++;
        size_t frac = i;
        while (i < length && source_text[i] >= '0' && source_text[i] <= '9')
            i++;
        if (i == frac)
            return false;
    }
    size_t end = i;
    while (i < length && (source_text[i] == ' ' || (source_text[i] >= '\t' && source_text[i] <= '\r')))
        i++;
    if (i != length)
        return false;
    char* text = copy_text(source_text + start, end - start);
    *out = strtod(text, NULL);
    free(text);
    return true;
}

// The number a string spells, or #none
static int native_to_number(Value const* const arguments, Value* const out, void const* const data)
{
    (void)data;
    if (arguments[0].kind != VALUE_STRING)
        return NATIVE_NO_MATCH;
    double number = 0;
    *out = parse_number(arguments[0].string->chars, arguments[0].string->length, &number) ? number_value(number) : tag_value(intern("#none"));
    return NATIVE_VALUE;
}

// Prints a value and a newline; leaves nothing
static int native_show(Value const* const arguments, Value* const out, void const* const data)
{
    (void)out;
    (void)data;
    char* text = show(arguments[0], true);
    fputs(text, stdout);
    fputc('\n', stdout);
    free(text);
    return NATIVE_NOTHING;
}

// A line from standard input, without its \n (or \r\n); #eof at the end of the input
static int native_read_line(Value const* const arguments, Value* const out, void const* const data)
{
    (void)arguments;
    (void)data;
    fflush(stdout);                  // a prompt shows before the answer is read
    CharBuffer buffer = {0};
    int character = 0;
    bool read_any = false;
    while ((character = getchar()) != EOF)
    {
        read_any = true;
        if (character == '\n')
            break;
        buffer_add_char(&buffer, (char)character);
    }
    if (!read_any)
    {
        *out = tag_value(intern("#eof"));
        return NATIVE_VALUE;
    }
    if (buffer.length && buffer.text[buffer.length - 1] == '\r')
        buffer.text[--buffer.length] = 0;
    *out = string_value(new_string(buffer.text ? buffer.text : "", buffer.length, false));
    free(buffer.text);
    return NATIVE_VALUE;
}

// .x as a function: reads the field x
static int native_access(Value const* const arguments, Value* const out, void const* const data)
{
    *out = *field(arguments[0], (Name const*)data, current);
    return NATIVE_VALUE;
}

// The natives the prelude can name, by "lib.name"
static const struct
{
    char const* key;
    NativeFunction implementation;
} NATIVES[] = {
    {"core.add", native_add},
    {"core.sub", native_subtract},
    {"core.mul", native_multiply},
    {"core.div", native_divide},
    {"core.mod", native_modulo},
    {"core.lt", native_less},
    {"core.gt", native_greater},
    {"core.le", native_less_or_equal},
    {"core.ge", native_greater_or_equal},
    {"core.eq", native_equal},
    {"core.ne", native_not_equal},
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

// The top-level verb with this name, made empty the first time: every clause of it, wherever it's written,
// joins the same one
static Function* verb(char const* const text)
{
    Name* name = intern(text);
    if (!name->global)
    {
        Function* fn = new_function(true);
        fn->name = name->text;
        fn->clauses = allocate_zeroed(sizeof(Clauses));
        name->global = fn;
    }
    return name->global;
}

// inputs... name => body ;
static void load_clause(Node const* const definition)
{
    Node const* items = definition->first;
    Node const* name_item = items->children[items->count - 1];
    if (!name_item->text || strcmp(name_item->text, "_") == 0 || name_item->second)
        load_error(name_item, "a definition ends with the name it defines");
    Clause clause = compile_clause(items->children, items->count - 1, definition->second->children, definition->second->count, definition, NULL, NULL, false);
    push_clause(verb(name_item->text)->clauses, clause);
}

// 'f : {ins => outs} = (#native lib="..." name="...") ;
// Finds the C function a native clause names; its arity is the number of inputs its signature declares
static Native native_clause(Node const* const item)
{
    Node const* object = item->second;
    char const* library = "undefined";
    char const* name = "undefined";
    bool is_native = false;
    for (int i = 0; i < object->count; i++)
    {
        Node const* child = object->children[i];
        if (!child->text && child->second && child->second->kind == NODE_TAG && strcmp(child->second->text, "#native") == 0)
            is_native = true;
        Value value = {0};
        if (child->text && child->second && literal_value(child->second, true, &value) && value.kind == VALUE_STRING)
        {
            if (strcmp(child->text, "lib") == 0)
                library = value.string->chars;
            if (strcmp(child->text, "name") == 0)
                name = value.string->chars;
        }
    }
    if (!is_native)
        load_error(object, "a clause given as an object must be (#native lib= name=)");
    if (!item->first || item->first->kind != NODE_TYPE_FUNCTION)
        load_error(item, "a native clause needs a signature, {inputs => results}");
    CharBuffer key = {0};
    buffer_format(&key, "%s.%s", library, name);
    for (size_t i = 0; i < sizeof NATIVES / sizeof NATIVES[0]; i++)
        if (strcmp(NATIVES[i].key, key.text) == 0)
            return (Native){.arity = (size_t)item->first->first->count, .implementation = NATIVES[i].implementation};
    load_error(object, "there's no native %s", key.text);
    return (Native){0};
}

// A definition without a body: a literal ('f = {...}), a native clause, an alias (name:type = T) or a promise
static void load_declaration(Node const* const definition)
{
    Node const* items = definition->first;
    if (items->count != 1)
        return;             // a head without a body: a promise
    Node const* item = items->children[0];
    if (item->text && item->text[0] == '\'')
    {
        Function* fn = verb(item->text + 1);
        if (!item->second)
            return;                  // 'f : type ; a promise
        switch (item->second->kind)
        {
            case NODE_FUNCTION:
            case NODE_BLOCK:
            {
                Clauses* literal_clauses = compile_function(item->second, NULL, false);
                for (size_t i = 0; i < literal_clauses->length; i++)
                    push_clause(fn->clauses, literal_clauses->items[i]);
                return;
            }
            case NODE_OBJECT:
                fn->native = native_clause(item);
                fn->has_native = true;
                return;
            default:
                load_error(item->second, "'%s = needs a function literal or a native clause", fn->name);
        }
    }
    if (item->text && item->first && item->first->kind == NODE_TYPE_NAME && text_equals(item->first->text, "type") && item->second)
        intern(item->text)->alias = item->second;   // name:type = T ;
    // anything else, like pi:number ; is a promise
}

// Parses a program and loads its definitions; a syntax error ends the program
static void load(char const* const source)
{
    Node* program = parse_program(source);   // a syntax error is printed already
    if (!program)
    {
        fflush(stdout);
        exit(1);
    }
    for (int i = 0; i < program->count; i++)
    {
        Node const* definition = program->children[i];
        if (definition->kind == NODE_CLAUSE)
            load_clause(definition);
        else
            load_declaration(definition);
    }
}

// ---------------------------------------------------------------------------
// Calling: the most specific clause that matches runs; the native clause, if no other matches
// ---------------------------------------------------------------------------

// The top values (those above the floor, up to count), for error messages
static char* describe_top(size_t const count)
{
    size_t from = stack.length >= count ? stack.length - count : 0;
    if (from < stack_floor)
        from = stack_floor;
    if (from >= stack.length)
        return copy_text("an empty stack", 14);
    CharBuffer buffer = {0};
    for (size_t i = from; i < stack.length; i++)
    {
        if (i > from)
            buffer_add_char(&buffer, ' ');
        format_value(&buffer, stack.items[i], false);
    }
    return buffer_take(&buffer);
}

// A function's name for error messages; a literal has none
static char const* function_name(Function const* const fn)
{
    return fn->name ? fn->name : "the function";
}

static bool match(Pattern const* const pattern, Value const value, Environment* const environment);

// A name seen before in the same clause means the same value
static bool bind(int const slot, Value const value, Environment* const environment)
{
    if (slot < 0)
        return true;
    Value* slot_value = environment_slot(environment, (uint32_t)slot);
    if (slot_value->kind == VALUE_UNBOUND)
    {
        *slot_value = value;
        return true;
    }
    return equal(*slot_value, value);
}

// Matches the value part of a pattern, binding what it names. A list's rest is a view (no copy); an object's
// rest is a new object with the other keys.
static bool match_subpattern(Subpattern const* const subpattern, Value const value, Environment* const environment)
{
    switch (subpattern->kind)
    {
        case SUBPATTERN_LITERAL:
            return equal(subpattern->literal, value);
        case SUBPATTERN_ALIAS:                    // the same value under two names
            share(value);
            return bind(subpattern->alias_slot, value, environment);
        case SUBPATTERN_LIST:
        {
            if (value.kind != VALUE_LIST)
                return false;
            List const* list = value.list;
            size_t length = list_length(list);
            size_t fixed = subpattern->before.length + subpattern->after.length;
            if (subpattern->has_rest ? length < fixed : length != fixed)
                return false;
            for (size_t i = 0; i < subpattern->before.length; i++)
                if (!match(&subpattern->before.items[i], *list_at(list, i), environment))
                    return false;
            size_t tail = length - subpattern->after.length;
            for (size_t i = 0; i < subpattern->after.length; i++)
                if (!match(&subpattern->after.items[i], *list_at(list, tail + i), environment))
                    return false;
            if (!subpattern->has_rest)
                return true;
            // The type of a repeated item is a promise: at runtime, matchers don't iterate over repetitions
            if (subpattern->rest.slot < 0)
                return true;
            return bind(subpattern->rest.slot, list_value(list_slice(list, subpattern->before.length, tail)), environment);
        }
        case SUBPATTERN_OBJECT:
        {
            if (value.kind != VALUE_OBJECT)
                return false;
            Object const* object = value.object;
            if (subpattern->tag ? object->tag != subpattern->tag : object->tag && !subpattern->has_rest)
                return false;
            for (size_t i = 0; i < subpattern->fields.length; i++)
            {
                Value const* found = object_find(object, subpattern->fields.items[i].key);
                if (!found || !match(&subpattern->fields.items[i].pattern, *found, environment))
                    return false;
            }
            if (!subpattern->has_rest)
                return object->count == subpattern->fields.length;
            if (subpattern->rest.slot < 0)
                return true;
            Object* rest = new_object();
            rest->tag = subpattern->tag ? NULL : object->tag;
            rest->fields = allocate(sizeof(Field) * (object->count ? object->count : 1));
            rest->capacity = object->count;
            for (uint32_t i = 0; i < object->count; i++)
                if (!subpattern_field(subpattern, object->fields[i].key))
                    rest->fields[rest->count++] = object->fields[i];
            object_reindex(rest);
            return bind(subpattern->rest.slot, object_value(rest), environment);
        }
    }
    return false;
}

// Matches one input: it must be a function if it's a verb, fit the type, match the subpattern; then it's bound
static bool match(Pattern const* const pattern, Value const value, Environment* const environment)
{
    if (pattern->verb && value.kind != VALUE_FUNCTION)
        return false;
    if (pattern->type && !match_type(pattern->type, value, 0))
        return false;
    if (pattern->subpattern && !match_subpattern(pattern->subpattern, value, environment))
        return false;
    return bind(pattern->slot, value, environment);
}

// Matches a clause's patterns against the stack from base up
static bool match_clause(Clause const* const clause, size_t const base, Environment* const environment)
{
    for (size_t i = 0; i < clause->arity; i++)
        if (!match(&clause->patterns.items[i], stack.items[base + i], environment))
            return false;
    return true;
}

// The index for a function's clauses, or NULL when it wouldn't help: fewer than two clauses, clauses taking
// different numbers of inputs, or no literals to index by
static ClauseIndex* build_index(Clauses const* const clauses)
{
    if (clauses->length < 2)
        return NULL;
    size_t arity = clauses->items[0].arity;
    if (arity == 0)
        return NULL;
    for (size_t k = 0; k < clauses->length; k++)
        if (clauses->items[k].arity != arity)
            return NULL;
    size_t position = 0;
    size_t most = 0;
    for (size_t pattern_position = 0; pattern_position < arity; pattern_position++)
    {
        size_t count = 0;
        for (size_t k = 0; k < clauses->length; k++)
            count += is_literal(&clauses->items[k].patterns.items[pattern_position]);
        if (count > most)
        {
            most = count;
            position = pattern_position;
        }
    }
    if (most == 0)
        return NULL;
    ClauseIndex* index = allocate_zeroed(sizeof(ClauseIndex));
    index->arity = arity;
    index->position = position;
    for (size_t k = 0; k < clauses->length; k++)
        if (!is_literal(&clauses->items[k].patterns.items[position]))
            VECTOR_PUSH(index->generic, &clauses->items[k]);
    for (size_t k = 0; k < clauses->length; k++)
    {
        Pattern const* pattern_position = &clauses->items[k].patterns.items[position];
        if (!is_literal(pattern_position))
            continue;
        Value key = pattern_position->subpattern->literal;
        bool seen = false;
        for (size_t j = 0; j < index->buckets.length && !seen; j++)
            seen = equal(index->buckets.items[j].key, key);
        if (seen)
            continue;
        Bucket bucket = {.key = key};
        for (size_t clause_number = 0; clause_number < clauses->length; clause_number++)
        {
            Pattern const* pattern = &clauses->items[clause_number].patterns.items[position];
            if (!is_literal(pattern) || equal(pattern->subpattern->literal, key))
                VECTOR_PUSH(bucket.group, &clauses->items[clause_number]);
        }
        VECTOR_PUSH(index->buckets, bucket);
    }
    return index;
}

// The clauses worth trying, or null for all of them. With an index: those whose literal at the indexed input
// is the value there, and those with no literal there. The others can't match, so the result is the same.
static ClauseReferences const* candidates(Clauses* const clauses, size_t const available)
{
    if (!clauses->indexed)
    {
        clauses->index = build_index(clauses);
        clauses->indexed = true;
    }
    ClauseIndex const* index = clauses->index;
    if (!index || index->arity > available)
        return NULL;
    Value value = stack.items[stack.length - index->arity + index->position];
    if (value.kind == VALUE_NUMBER || value.kind == VALUE_BOOLEAN || value.kind == VALUE_TAG || value.kind == VALUE_STRING)
    {
        for (size_t j = 0; j < index->buckets.length; j++)
            if (equal(index->buckets.items[j].key, value))
                return &index->buckets.items[j].group;
    }
    return &index->generic;
}

// The result is written in its place on the stack: copying it there after the native wrote it elsewhere would
// read it back right after it was written, and stall
// Runs a function's native clause on the top values
static void call_native(Function const* const fn, Position const at)
{
    Native const* native = &fn->native;
    if (stack.length == stack.capacity)
        grow_stack();          // a native with no inputs writes past the top
    Value* args = stack.items + (stack.length - native->arity);
    int result = native->implementation(args, args, native->data);
    if (result == NATIVE_NO_MATCH)
        runtime_error(at, "no clause of %s matches %s", fn->name, describe_top(native->arity));
    stack.length -= native->arity;
    if (result == NATIVE_VALUE)
        stack.length++;
}

// Ends the running body, and frees its Environment if no closure captured it
static void pop_frame(void)
{
    release_environment(VECTOR_LAST(frames).environment);
    frames.length--;
}

// Tries one clause: its bindings go straight into an Environment, which becomes the frame's if this clause runs
static void try_clause(Clause const* const clause, size_t const available, Clause const** const best, Environment** const best_environment)
{
    if (clause->arity > available)
        return;
    if (!pending)
        pending = new_environment();
    environment_reset(pending, (uint32_t)clause->slots);
    if (!match_clause(clause, stack.length - clause->arity, pending))
        return;
    if (!*best)
    {
        *best = clause;
        *best_environment = pending;
    }
    else
    {
        if (others.length == 0)
            VECTOR_PUSH(others, ((Match){.clause = *best, .environment = *best_environment}));
        VECTOR_PUSH(others, ((Match){.clause = clause, .environment = pending}));
    }
    pending = NULL;
}

// Calls a function: tries its clauses on the top values, picks the most specific one that matches (two that
// match and neither wins is an error), takes its inputs off the stack and starts its body. The body runs in
// execute; invoke only pushes the frame. With no clause matching, the native clause runs, if there is one.
static void invoke(Function* fn, Position const at)
{
    while (fn->apply)
    {
        Value target = pop(at);
        if (target.kind != VALUE_FUNCTION)
            runtime_error(at, ". needs a function on top, found %s", show(target, false));
        fn = target.function;
    }
    size_t available = stack.length - stack_floor;
    Clause const* best = NULL;
    Environment* best_environment = NULL;
    others.length = 0;
    ClauseReferences const* some = candidates(fn->clauses, available);
    if (some)
    {
        for (size_t k = 0; k < some->length; k++)
            try_clause(some->items[k], available, &best, &best_environment);
    }
    else
    {
        for (size_t k = 0; k < fn->clauses->length; k++)
            try_clause(&fn->clauses->items[k], available, &best, &best_environment);
    }
    // Only needed for errors: the most inputs a clause takes, and whether one would reach below the mark
    bool below_mark = false;
    size_t max_arity = 0;
    if (!best || others.length)
    {
        for (size_t k = 0; k < fn->clauses->length; k++)
        {
            size_t arity = fn->clauses->items[k].arity;
            if (arity > max_arity)
                max_arity = arity;
            if (arity > available && arity <= stack.length)
                below_mark = true;
        }
    }
    // Several matched: the winner is the one more specific than every other
    if (others.length)
    {
        size_t winners = 0;
        size_t winner = 0;
        for (size_t candidate = 0; candidate < others.length; candidate++)
        {
            bool wins = true;
            for (size_t other = 0; other < others.length && wins; other++)
                if (other != candidate && compare_clauses(others.items[candidate].clause, others.items[other].clause) != 1)
                    wins = false;
            if (wins)
            {
                winners++;
                winner = candidate;
            }
        }
        if (winners != 1)
        {
            CharBuffer where = {0};
            for (size_t candidate = 0; candidate < others.length; candidate++)
                buffer_format(&where, "%sline %d", candidate ? ", " : "", others.items[candidate].clause->at.line);
            runtime_error(at, "%s is ambiguous for %s: the clauses at %s all match", function_name(fn), describe_top(max_arity), where.text);
        }
        best = others.items[winner].clause;
        best_environment = others.items[winner].environment;
        for (size_t candidate = 0; candidate < others.length; candidate++)
            if (candidate != winner)
                release_environment(others.items[candidate].environment);
    }
    if (!best)
    {
        if (fn->has_native && fn->native.arity <= available)
        {
            call_native(fn, at);
            return;
        }
        if (fn->has_native && fn->native.arity > max_arity)
            max_arity = fn->native.arity;
        if (below_mark || (fn->has_native && fn->native.arity <= stack.length))
            runtime_error(at, "%s takes values from below the builder's mark", function_name(fn));
        if (fn->clauses->length == 0 && !fn->has_native)
            runtime_error(at, "%s has no clauses", fn->name);
        runtime_error(at, "no clause of %s matches %s", function_name(fn), describe_top(max_arity));
    }
    stack.length -= best->arity;
    Environment* environment = best_environment;
    environment->parent = fn->environment;
    if (best->rec_slot >= 0)
        *environment_slot(environment, (uint32_t)best->rec_slot) = function_value(fn);   // a literal's clause
    // A tail call: the caller has nothing left to do, so its frame goes
    if (frames.length && VECTOR_LAST(frames).instruction_index >= VECTOR_LAST(frames).length)
        pop_frame();
    Frame frame = {.code = best->code.items, .length = best->code.length, .instruction_index = 0, .environment = environment};
    VECTOR_PUSH(frames, frame);
}

// '.x as a function: made once per key, a function with only a native clause that reads the field
static Function* accessor(Name const* const key)
{
    Name* name = (Name*)key;
    if (!name->accessor)
    {
        Function* fn = new_function(true);
        CharBuffer buffer = {0};
        buffer_format(&buffer, ".%s", key->text);
        fn->name = buffer_take(&buffer);
        fn->clauses = &no_clauses;
        fn->has_native = true;
        fn->native = (Native){.arity = 1, .implementation = native_access, .data = key};
        name->accessor = fn;
    }
    return name->accessor;
}

// The roots: the stack, the frames' environments, the builders and the Environment being bound into.
// Top-level verbs, accessors and literals are permanent, so they aren't roots.
static void collect(void)
{
    static Work work = {0};       // kept between collections, to reuse its memory
    work.length = 0;
    for (size_t i = 0; i < stack.length; i++)
        work_value(&work, stack.items[i]);
    for (size_t i = 0; i < frames.length; i++)
        if (frames.items[i].environment)
            VECTOR_PUSH(work, &frames.items[i].environment->header);
    for (size_t i = 0; i < builders.length; i++)
    {
        Builder const* builder = &builders.items[i];
        if (builder->base)
            VECTOR_PUSH(work, &builder->base->header);
        for (size_t k = 0; k < builder->fields.length; k++)
            work_value(&work, builder->fields.items[k].value);
    }
    if (pending)
        VECTOR_PUSH(work, &pending->header);
    heap_collect(&work);
}

// ---------------------------------------------------------------------------
// Running
// ---------------------------------------------------------------------------

// Runs instructions until there are no frames left: the main loop. Calls don't recurse in C; invoke pushes a
// frame and the loop goes on with it.
static void execute(void)
{
    while (frames.length)
    {
        if (heap.since >= heap.threshold)
            collect();     // between instructions: every live value is in a root
        Frame* frame = &VECTOR_LAST(frames);
        if (frame->instruction_index >= frame->length)
        {
            pop_frame();
            continue;
        }
        Instruction* instruction = &frame->code[frame->instruction_index++];
        current = instruction->at;
        switch (instruction->operation)
        {
            case OPERATION_PUSH:
            {
                push(instruction->value);
                break;
            }
            case OPERATION_LOCAL:
            {                    // a name bound by a pattern: pushed, or called if it's a verb
                Environment* environment = frame->environment;
                for (uint32_t depth = instruction->depth; depth; depth--)
                    environment = environment->parent;
                Value value = *environment_slot(environment, instruction->slot);
                if (instruction->verb)
                {
                    invoke(value.function, instruction->at);
                }
                else
                {
                    if (!instruction->move)
                        share(value);
                    push(value);
                }
                break;
            }
            case OPERATION_WORD:
            {                     // a global verb
                if (!instruction->name->global)
                    runtime_error(instruction->at, "unknown word %s", instruction->name->text);
                invoke(instruction->name->global, instruction->at);
                break;
            }
            case OPERATION_QUOTED_LOCAL:
            {                   // 'f for a verb bound by a pattern
                if (!instruction->verb)
                    runtime_error(instruction->at, "'%s: %s is a value, not a verb", instruction->name->text, instruction->name->text);
                Environment* environment = frame->environment;
                for (uint32_t depth = instruction->depth; depth; depth--)
                    environment = environment->parent;
                push(*environment_slot(environment, instruction->slot));
                break;
            }
            case OPERATION_QUOTED_NAME:
            {                    // '. , '.x or a global verb
                char const* text = instruction->name->text;
                if (strcmp(text, ".") == 0)
                {
                    push(function_value(apply_function));
                }
                else if (text[0] == '.')
                {
                    push(function_value(accessor(intern(text + 1))));
                }
                else
                {
                    if (!instruction->name->global)
                        runtime_error(instruction->at, "unknown word %s", text);
                    push(function_value(instruction->name->global));
                }
                break;
            }
            case OPERATION_APPLY:
            {
                Value value = pop(instruction->at);
                if (value.kind != VALUE_FUNCTION)
                    runtime_error(instruction->at, ". needs a function on top, found %s", show(value, false));
                invoke(value.function, instruction->at);
                break;
            }
            case OPERATION_ACCESS:
            {
                Value object = pop(instruction->at);
                push(*field(object, instruction->name, instruction->at));
                break;
            }
            case OPERATION_SPREAD:
            {
                Value value = pop(instruction->at);
                if (value.kind == VALUE_LIST)
                {
                    for (size_t k = 0; k < list_length(value.list); k++)
                        push(*list_at(value.list, k));
                }
                else if (value.kind == VALUE_OBJECT)
                {
                    runtime_error(instruction->at, "an object can only be spread in an object builder");
                }
                else
                {
                    runtime_error(instruction->at, "... needs a list, found %s", show(value, false));
                }
                break;
            }
            case OPERATION_MARK:
            {
                VECTOR_PUSH(marks, stack_floor);
                stack_floor = stack.length;
                break;
            }
            case OPERATION_LIST:
            {
                size_t count = stack.length - stack_floor;
                Value* items = allocate(sizeof(Value) * (count ? count : 1));
                memcpy(items, stack.items + stack_floor, sizeof(Value) * count);
                for (size_t k = 0; k < count; k++)
                    share(items[k]);
                stack.length = stack_floor;
                stack_floor = VECTOR_LAST(marks);
                marks.length--;
                push(list_value(new_list(items, count)));
                break;
            }
            case OPERATION_OBJECT_BEGIN:
            {
                VECTOR_PUSH(marks, stack_floor);
                stack_floor = stack.length;
                if (builders.length == builders.capacity)
                {
                    size_t capacity = builders.capacity ? builders.capacity * 2 : 8;
                    builders.items = reallocate(builders.items, sizeof(Builder) * capacity);
                    memset(builders.items + builders.capacity, 0, sizeof(Builder) * (capacity - builders.capacity));
                    builders.capacity = capacity;
                }
                Builder* builder = &builders.items[builders.length++];
                builder->tag = builder->spread_tag = NULL;
                builder->base = NULL;
                builder->fields.length = 0;
                break;
            }
            case OPERATION_OBJECT_SPREAD:
            {
                Value value = pop(instruction->at);
                if (value.kind != VALUE_OBJECT)
                    runtime_error(instruction->at, "only objects can be spread here, found %s", show(value, false));
                Builder* builder = &VECTOR_LAST(builders);
                if (!builder->base)                               // the first spread: built on, or on a copy
                    builder->base = value.object->header.shared ? object_copy(value.object) : value.object;
                else                                        // a later one wins over the earlier ones
                    for (uint32_t k = 0; k < value.object->count; k++)
                        object_set(builder->base, value.object->fields[k].key, value.object->fields[k].value);
                if (value.object->tag)
                    builder->spread_tag = value.object->tag;
                break;
            }
            case OPERATION_OBJECT_TAG:
            {                  // what's left before the first key: the tag
                Builder* builder = &VECTOR_LAST(builders);
                for (size_t k = stack_floor; k < stack.length; k++)
                {
                    if (stack.items[k].kind != VALUE_TAG)
                        runtime_error(instruction->at, "before the first key, an object builder takes a tag or spreads, found %s",
                                      show(stack.items[k], false));
                    if (builder->tag)
                        runtime_error(instruction->at, "an object has at most one tag");
                    builder->tag = stack.items[k].tag;
                }
                stack.length = stack_floor;
                break;
            }
            case OPERATION_FIELD:
            {
                size_t left = stack.length - stack_floor;
                if (left != 1)
                    runtime_error(instruction->at, "%s= must leave one value, it left %zu", instruction->name->text, left);
                share(VECTOR_LAST(stack));                    // it goes inside the object
                set_field(&VECTOR_LAST(builders).fields, instruction->name, VECTOR_LAST(stack));
                stack.length--;
                break;
            }
            case OPERATION_OBJECT_END:
            {
                Builder* builder = &VECTOR_LAST(builders);
                builders.length--;
                Object* object = builder->base ? builder->base : new_object();
                builder->base = NULL;
                for (size_t k = 0; k < builder->fields.length; k++)
                    object_set(object, builder->fields.items[k].key, builder->fields.items[k].value);
                object->tag = builder->tag ? builder->tag : builder->spread_tag;
                stack_floor = VECTOR_LAST(marks);
                marks.length--;
                push(object_value(object));
                break;
            }
            case OPERATION_BIND:
            {                     // -> p: the top values, bound by patterns into this clause's Environment
                size_t count = instruction->bind->length;
                if (stack.length - stack_floor < count)
                {
                    if (stack.length >= count)
                        runtime_error(instruction->at, "-> takes values from below the builder's mark");
                    runtime_error(instruction->at, "-> needs %zu value%s, found %s", count, count == 1 ? "" : "s", describe_top(count));
                }
                size_t base = stack.length - count;
                for (size_t k = 0; k < count; k++)
                    if (!match(&instruction->bind->items[k], stack.items[base + k], frame->environment))
                        runtime_error(instruction->at, "%s doesn't match the pattern after ->", describe_top(count));
                stack.length = base;
                break;
            }
            case OPERATION_CLOSURE:
            {
                Function* fn = new_function(false);
                fn->clauses = instruction->clauses;
                // A literal that uses none of the names bound around it needs no Environment, and leaves it uncaptured
                if (instruction->clauses->captures)
                {
                    fn->environment = frame->environment;
                    if (frame->environment && !frame->environment->header.listed)
                        heap_link(&frame->environment->header);   // captured: the heap owns it now
                }
                fn->literal = true;
                push(function_value(fn));
                break;
            }
        }
    }
}

// Sets up the built-in names, loads the prelude and the program, and runs main
void run_program(char const* const source)
{
    REC_NAME = intern("rec");
    apply_function = new_function(true);
    apply_function->name = ".";
    apply_function->clauses = &no_clauses;
    apply_function->apply = true;
    load(PRELUDE);
    load(source);
    Name* main_name = intern("main");
    if (!main_name->global)
    {
        fputs("there's no main to run\n", stdout);
        fflush(stdout);
        exit(1);
    }
    invoke(main_name->global, (Position){.line = 1, .column = 1});
    execute();
    fflush(stdout);
}
