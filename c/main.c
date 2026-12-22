// fun-parse: parses a program in the redesigned fun and prints its syntax tree.
//   fun-parse file.fun        prints one S-expression per definition
//   fun-parse -q file.fun     prints nothing, only syntax errors (exit code 1)

#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "parser.h"

static char* read_file(char const* const path)
{
    FILE* file = fopen(path, "rb");
    if (!file)
        return NULL;
    fseek(file, 0, SEEK_END);
    long size = ftell(file);
    fseek(file, 0, SEEK_SET);
    char* text = malloc((size_t)size + 1);
    size_t read = fread(text, 1, (size_t)size, file);
    text[read] = 0;
    fclose(file);
    return text;
}

int main(int const argc, char** const argv)
{
    bool const quiet = argc > 1 && strcmp(argv[1], "-q") == 0;
    char const* path = argv[quiet ? 2 : 1];
    if (argc < (quiet ? 3 : 2))
    {
        fprintf(stderr, "usage: fun-parse [-q] file.fun\n");
        return 2;
    }
    char* source = read_file(path);
    if (!source)
    {
        fprintf(stderr, "can't read %s\n", path);
        return 2;
    }
    Node* program = parse_program(source);
    if (!program)
        return 1;
    if (!quiet)
        node_print(stdout, program);
    return 0;
}
