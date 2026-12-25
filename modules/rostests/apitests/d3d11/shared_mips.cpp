/*
 * PROJECT:     LiberNT API tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     What a second device reads from the mip levels of a shared texture
 * COPYRIGHT:   Copyright 2026 LiberNT
 */

#include <apitest.h>
#include <d3d11.h>

#define LEVELS 4

static const UINT Sizes[][2] = { { 16, 16 }, { 64, 64 }, { 200, 120 }, { 512, 256 } };

template <typename T> static void Drop(T *&Object)
{
    if (Object)
        Object->Release();
    Object = NULL;
}

static UINT LevelColor(UINT Level)
{
    return 0xff000000 | (0x33 * (Level + 1)) | (0xff << (8 * (Level % 2 + 1)));
}

static void Paint(ID3D11Device *Device, ID3D11DeviceContext *Context, ID3D11Texture2D *Texture)
{
    for (UINT Level = 0; Level < LEVELS; Level++)
    {
        const UINT Color = LevelColor(Level);
        const FLOAT Value[4] = { (Color & 0xff) / 255.0f, (Color >> 8 & 0xff) / 255.0f, (Color >> 16 & 0xff) / 255.0f, 1.0f };
        D3D11_RENDER_TARGET_VIEW_DESC Desc = { DXGI_FORMAT_R8G8B8A8_UNORM, D3D11_RTV_DIMENSION_TEXTURE2D };
        ID3D11RenderTargetView *View = NULL;
        HRESULT hr;

        Desc.Texture2D.MipSlice = Level;
        hr = Device->CreateRenderTargetView(Texture, &Desc, &View);
        ok(hr == S_OK, "level %u: view %#lx\n", Level, hr);
        if (View)
            Context->ClearRenderTargetView(View, Value);
        Drop(View);
    }
}

static void Compare(ID3D11Device *Device, ID3D11DeviceContext *Context, ID3D11Texture2D *Texture, const char *Who)
{
    D3D11_TEXTURE2D_DESC Desc;
    ID3D11Texture2D *Readback = NULL;
    HRESULT hr;

    Texture->GetDesc(&Desc);
    ok(Desc.MipLevels == LEVELS, "%s: %u levels\n", Who, Desc.MipLevels);
    Desc.Usage = D3D11_USAGE_STAGING;
    Desc.BindFlags = Desc.MiscFlags = 0;
    Desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    hr = Device->CreateTexture2D(&Desc, NULL, &Readback);
    ok(hr == S_OK, "%s: readback %#lx\n", Who, hr);
    if (FAILED(hr))
        return;
    Context->CopyResource(Readback, Texture);
    for (UINT Level = 0; Level < Desc.MipLevels; Level++)
    {
        const UINT Width = max(Desc.Width >> Level, 1u), Height = max(Desc.Height >> Level, 1u);
        D3D11_MAPPED_SUBRESOURCE Map;
        UINT Wrong = 0, First = 0;

        hr = Context->Map(Readback, Level, D3D11_MAP_READ, 0, &Map);
        ok(hr == S_OK, "%s, level %u: map %#lx\n", Who, Level, hr);
        if (FAILED(hr))
            continue;
        for (UINT Y = 0; Y < Height; Y++)
        {
            const UINT *Row = (const UINT *)((const BYTE *)Map.pData + Y * Map.RowPitch);

            for (UINT X = 0; X < Width; X++)
            {
                if (Row[X] != LevelColor(Level) && !Wrong++)
                    First = Row[X];
            }
        }
        Context->Unmap(Readback, Level);
        ok(!Wrong, "%s, %ux%u, level %u: %u wrong pixels, the first is %#x, expected %#x\n", Who, Desc.Width, Desc.Height, Level, Wrong, First, LevelColor(Level));
    }
    Drop(Readback);
}

static void TestAdapter(IDXGIAdapter *Adapter)
{
    static const D3D_FEATURE_LEVEL Levels[] = { D3D_FEATURE_LEVEL_11_0, D3D_FEATURE_LEVEL_10_1, D3D_FEATURE_LEVEL_10_0 };
    ID3D11Device *Maker = NULL, *Opener = NULL;
    ID3D11DeviceContext *MakerContext = NULL, *OpenerContext = NULL;
    DXGI_ADAPTER_DESC AdapterDesc = {};
    HRESULT hr;

    Adapter->GetDesc(&AdapterDesc);
    hr = D3D11CreateDevice(Adapter, D3D_DRIVER_TYPE_UNKNOWN, NULL, 0, Levels, ARRAYSIZE(Levels), D3D11_SDK_VERSION, &Maker, NULL, &MakerContext);
    if (SUCCEEDED(hr))
        hr = D3D11CreateDevice(Adapter, D3D_DRIVER_TYPE_UNKNOWN, NULL, 0, Levels, ARRAYSIZE(Levels), D3D11_SDK_VERSION, &Opener, NULL, &OpenerContext);
    if (FAILED(hr))
        skip("%ls: no device of feature level 10_0, %#lx\n", AdapterDesc.Description, hr);
    else
        trace("%ls\n", AdapterDesc.Description);
    for (UINT Index = 0; SUCCEEDED(hr) && Index < ARRAYSIZE(Sizes); Index++)
    {
        const D3D11_TEXTURE2D_DESC Desc = { Sizes[Index][0], Sizes[Index][1], LEVELS, 1, DXGI_FORMAT_R8G8B8A8_UNORM, { 1, 0 }, D3D11_USAGE_DEFAULT,
                                            D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE, 0, D3D11_RESOURCE_MISC_SHARED };
        ID3D11Texture2D *Texture = NULL, *Opened = NULL;
        IDXGIResource *Resource = NULL;
        HANDLE Handle = NULL;
        HRESULT Result;

        Result = Maker->CreateTexture2D(&Desc, NULL, &Texture);
        ok(Result == S_OK, "%ux%u: texture %#lx\n", Desc.Width, Desc.Height, Result);
        if (FAILED(Result))
            continue;
        Paint(Maker, MakerContext, Texture);
        Compare(Maker, MakerContext, Texture, "maker");
        Texture->QueryInterface(__uuidof(IDXGIResource), (void **)&Resource);
        Result = Resource->GetSharedHandle(&Handle);
        ok(Result == S_OK, "%ux%u: handle %#lx\n", Desc.Width, Desc.Height, Result);
        Result = Opener->OpenSharedResource(Handle, __uuidof(ID3D11Texture2D), (void **)&Opened);
        ok(Result == S_OK, "%ux%u: open %#lx\n", Desc.Width, Desc.Height, Result);
        if (Opened)
            Compare(Opener, OpenerContext, Opened, "opener");
        Drop(Opened);
        Drop(Resource);
        Drop(Texture);
    }
    Drop(OpenerContext);
    Drop(Opener);
    Drop(MakerContext);
    Drop(Maker);
}

START_TEST(shared_mips)
{
    IDXGIFactory1 *Factory = NULL;
    IDXGIAdapter *Adapter;
    HRESULT hr;

    hr = CreateDXGIFactory1(__uuidof(IDXGIFactory1), reinterpret_cast<void **>(&Factory));
    ok(hr == S_OK, "factory: %#lx\n", hr);
    if (FAILED(hr))
        return;
    for (UINT Index = 0; Factory->EnumAdapters(Index, &Adapter) == S_OK; Index++)
    {
        winetest_push_context("adapter %u", Index);
        TestAdapter(Adapter);
        winetest_pop_context();
        Adapter->Release();
    }
    Factory->Release();
}
