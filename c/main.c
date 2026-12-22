// fun-parse: parses a program in the redesigned fun and prints its syntax tree.
//   fun-parse file.fun        prints one S-expression per definition
//   fun-parse -q file.fun     prints nothing, only syntax errors (exit code 1)

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "parser.h"

static char* read_file(char const* path)
{
    FILE* f = fopen(path, "rb");
    if (!f)
        return NULL;
    fseek(f, 0, SEEK_END);
    long size = ftell(f);
    fseek(f, 0, SEEK_SET);
    char* text = malloc((size_t)size + 1);
    size_t got = fread(text, 1, (size_t)size, f);
    text[got] = 0;
    fclose(f);
    return text;
}

int main(int argc, char** argv)
{
    int quiet = argc > 1 && strcmp(argv[1], "-q") == 0;
    char const* path = argv[quiet ? 2 : 1];
    if (argc < (quiet ? 3 : 2))
    {
        fprintf(stderr, "usage: fun-parse [-q] file.fun\n");
        return 2;
    }
    char* src = read_file(path);
    if (!src)
    {
        fprintf(stderr, "can't read %s\n", path);
        return 2;
    }
    Node* program = parse_program(src);
    if (!program)
        return 1;
    if (!quiet)
        node_print(stdout, program);
    return 0;
}
