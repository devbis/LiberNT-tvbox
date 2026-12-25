#define STANDALONE
#include <apitest.h>

extern void func_Linker(void);
extern void func_UnusedCode(void);

const struct test winetest_testlist[] =
{
    { "Linker", func_Linker },
    { "UnusedCode", func_UnusedCode },

    { 0, 0 }
};
