// fun: runs a program in the redesigned fun.
//   fun file.fun        runs main; errors print as "line L, column C: ..." with exit code 1

#include <stdio.h>
#include <stdlib.h>
#include "vm.h"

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
    if (argc != 2)
    {
        fprintf(stderr, "usage: fun file.fun\n");
        return 2;
    }
    char* src = read_file(argv[1]);
    if (!src)
    {
        fprintf(stderr, "can't read %s\n", argv[1]);
        return 2;
    }
    run_program(src);
    return 0;
}
