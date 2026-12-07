/*
 * PROJECT:     LiberNT Mali-450 user-mode support
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     D3DCompile probe: which shader profiles d3dcompiler_47 accepts (ANGLE uses *_level_9_x for feature level 9_3)
 * COPYRIGHT:   Copyright 2026 LiberNT contributors
 */

#include <windows.h>
#include <stdio.h>
#include <string.h>

typedef struct { void **vtbl; } Blob;
typedef HRESULT(WINAPI *D3DCompileFn)(const void *, SIZE_T, const char *, const void *, void *, const char *, const char *,
                                      UINT, UINT, Blob **, Blob **);

static const char VsSrc[] =
    "float4x4 m; struct VS_IN { float2 position : POSITION; float4 color : COLOR; };"
    "struct VS_OUT { float4 gl_Position : SV_Position; float4 v : TEXCOORD0; };"
    "VS_OUT main(VS_IN i) { VS_OUT o; o.gl_Position = float4(i.position, 0.0, 1.0); o.v = i.color; return o; }";
static const char PsSrc[] =
    "struct PS_IN { float4 gl_Position : SV_Position; float4 v : TEXCOORD0; };"
    "float4 main(PS_IN i) : SV_Target0 { return i.v; }";

static void
Try(D3DCompileFn Compile, const char *Name, const char *Src, const char *Profile)
{
    Blob *Code = NULL, *Err = NULL;
    HRESULT Hr = Compile(Src, strlen(Src), Name, NULL, NULL, "main", Profile, 0, 0, &Code, &Err);

    printf("%-5s %-22s hr 0x%08lx", Name, Profile, (unsigned long)Hr);
    if (Code)
    {
        SIZE_T (WINAPI *Size)(Blob *) = (void *)Code->vtbl[4];

        printf(", %lu bytes", (unsigned long)Size(Code));
    }
    if (Err)
    {
        const char *(WINAPI *Ptr)(Blob *) = (void *)Err->vtbl[3];
        char Line[160];

        strncpy(Line, Ptr(Err), sizeof(Line) - 1);
        Line[sizeof(Line) - 1] = 0;
        for (char *P = Line; *P; P++)
            if (*P == '\n' || *P == '\r')
                *P = ' ';
        printf(", message: %s", Line);
    }
    printf("\n");
}

int
main(void)
{
    static const char *Vs[] = {"vs_4_0_level_9_1", "vs_4_0_level_9_3", "vs_4_0", "vs_4_1", "vs_5_0", "vs_3_0", "vs_2_0"};
    static const char *Ps[] = {"ps_4_0_level_9_1", "ps_4_0_level_9_3", "ps_4_0", "ps_4_1", "ps_5_0", "ps_3_0", "ps_2_0"};
    HMODULE Mod = LoadLibraryA("d3dcompiler_47.dll");
    D3DCompileFn Compile;
    unsigned I;

    setvbuf(stdout, NULL, _IONBF, 0);
    printf("d3dcompiler_47 %p\n", (void *)Mod);
    if (!Mod)
        return 1;
    Compile = (D3DCompileFn)GetProcAddress(Mod, "D3DCompile");
    if (!Compile)
        return 2;
    for (I = 0; I < 7; I++)
    {
        Try(Compile, "vs", VsSrc, Vs[I]);
        Try(Compile, "ps", PsSrc, Ps[I]);
    }
    return 0;
}
