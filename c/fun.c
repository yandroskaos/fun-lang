// fun: runs a program in the redesigned fun.
//   fun file.fun        runs main; errors print as "line L, column C: ..." with exit code 1

#include <stdio.h>
#include <stdlib.h>
#include "vm.h"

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
    if (argc != 2)
    {
        fprintf(stderr, "usage: fun file.fun\n");
        return 2;
    }
    char* source = read_file(argv[1]);
    if (!source)
    {
        fprintf(stderr, "can't read %s\n", argv[1]);
        return 2;
    }
    run_program(source);
    return 0;
}
