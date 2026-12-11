//-----------------------------------------------------------------------------
// Replaces libslvs/platform/unixutil.cpp, whose temporary heap mallocs and frees
// each expression node, which is slow on the Windows heap. libslvs
// frees temporaries only all at once, in FreeAllTemporary() at the end of
// Slvs_Solve, so a bump allocator over large blocks holds no more memory.
//
// The rest is unixutil.cpp's, minus the backtrace that LIBRARY builds leave out.
// Copyright 2008-2013 Jonathan Westhues.
// Copyright 2013 Daniel Richard G. <skunk@iSKUNK.ORG>
//-----------------------------------------------------------------------------
#include "solvespace.h"

#include <algorithm>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

namespace SolveSpace {

void dbp(const char *str, ...)
{
    va_list f;
    static char buf[1024*50];
    va_start(f, str);
    vsnprintf(buf, sizeof(buf), str, f);
    va_end(f);

    fputs(buf, stderr);
    fputc('\n', stderr);
}

void assert_failure(const char *file, unsigned line, const char *function,
                    const char *condition, const char *message) {
    fprintf(stderr, "File %s, line %u, function %s:\n", file, line, function);
    fprintf(stderr, "Assertion '%s' failed: ((%s) == false).\n", message, condition);
    abort();
}

struct TempBlock {
    TempBlock *next;
    size_t     size;
    size_t     used;
};

static TempBlock *Blocks = NULL;
static const size_t TempAlign  = 16;
static const size_t TempHeader = (sizeof(TempBlock) + TempAlign - 1) & ~(TempAlign - 1);
static const size_t TempBlockSize = size_t(1) << 20;

void *AllocTemporary(size_t n)
{
    n = (n + TempAlign - 1) & ~(TempAlign - 1);
    if(!Blocks || Blocks->size - Blocks->used < n) {
        size_t size = std::max(TempBlockSize, TempHeader + n);
        TempBlock *b = (TempBlock *)malloc(size);
        ssassert(b != NULL, "Cannot allocate memory");
        b->next = Blocks;
        b->size = size;
        b->used = TempHeader;
        Blocks  = b;
    }
    void *p = (char *)Blocks + Blocks->used;
    Blocks->used += n;
    memset(p, 0, n);
    return p;
}

void FreeTemporary(void *p)
{
    // Freed with the rest in FreeAllTemporary().
}

void FreeAllTemporary(void)
{
    // Keep one block for the next solve.
    while(Blocks && Blocks->next) {
        TempBlock *f = Blocks;
        Blocks = Blocks->next;
        free(f);
    }
    if(Blocks) Blocks->used = TempHeader;
}

void *MemAlloc(size_t n) {
    void *p = malloc(n);
    ssassert(p != NULL, "Cannot allocate memory");
    return p;
}

void MemFree(void *p) {
    free(p);
}

std::vector<std::string> InitPlatform(int argc, char **argv) {
    std::vector<std::string> args;
    for(int i = 0; i < argc; i++) {
        args.push_back(argv[i]);
    }
    return args;
}

};
