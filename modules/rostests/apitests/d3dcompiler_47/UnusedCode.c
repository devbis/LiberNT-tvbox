/*
 * PROJECT:     LiberNT API tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Tests that the shader compiler still checks code whose result is not used
 * COPYRIGHT:   Copyright 2026 LiberNT
 */

#define COBJMACROS
#include <apitest.h>
#include <string.h>
#include <d3dcompiler.h>

#define MAIN "float4 k; int n; float4 main(float4 p : TEXCOORD0) : SV_Target { "

static const struct
{
    const char *Name;
    const char *Source;
    BOOL Valid;
} Shaders[] =
{
    { "unused load", MAIN "float a[2] = {1, 2}; float d = a[1]; return p; }", TRUE },
    { "unused load out of bounds", MAIN "float a[2] = {1, 2}; float d = a[3]; return p; }", FALSE },
    { "unused store out of bounds", MAIN "float a[2] = {1, 2}; a[3] = 2; return p; }", FALSE },
    { "unused loop", MAIN "float a[3]; [unroll] for (int i = 0; i < 3; i++) a[i] = i; return p; }", TRUE },
    { "unused loop out of bounds", MAIN "float a[3]; [unroll] for (int i = 0; i < 5; i++) a[i] = i; return p; }", FALSE },
    { "unused endless loop", MAIN "float s = 0; [unroll] for (int i = 0; i < n; i++) s += 1; return p; }", FALSE },
    { "loop with an unused store", MAIN "float a[4], b[4]; float s = 0; [unroll] for (int i = 0; i < 4; i++)"
      " { a[i] = p.x * i; b[i] = a[i] + k.y; s += a[i]; } return s; }", TRUE },
};

START_TEST(UnusedCode)
{
    UINT i;

    for (i = 0; i < ARRAYSIZE(Shaders); ++i)
    {
        ID3DBlob *Code = NULL, *Messages = NULL;
        HRESULT hr;

        winetest_push_context("%s", Shaders[i].Name);
        hr = D3DCompile(Shaders[i].Source, strlen(Shaders[i].Source), NULL, NULL, NULL, "main", "ps_4_0", 0, 0,
                        &Code, &Messages);
        ok(SUCCEEDED(hr) == Shaders[i].Valid, "D3DCompile returned 0x%08lx\n", hr);
        ok(!!Code == Shaders[i].Valid, "Code is %p\n", Code);
        if (!Shaders[i].Valid)
            ok(Messages != NULL, "No message for the error\n");
        if (Code)
            ID3D10Blob_Release(Code);
        if (Messages)
            ID3D10Blob_Release(Messages);
        winetest_pop_context();
    }
}
