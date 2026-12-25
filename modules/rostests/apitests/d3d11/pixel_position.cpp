/*
 * PROJECT:     LiberNT API tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Tests the position that a Direct3D 11 pixel shader reads
 * COPYRIGHT:   Copyright 2026 LiberNT
 */

#include <apitest.h>
#include <d3d11.h>
#include <d3dcompiler.h>

#define SIZE 4

static const char PositionShader[] =
    "float4 vs(uint id : SV_VertexID) : SV_Position { return float4(id == 1 ? 3 : -1, id == 2 ? -3 : 1, 0.25, 1); }\n"
    "float4 ps(float4 p : SV_Position) : SV_Target { return p; }\n";

template <typename T> static void Drop(T *&Object)
{
    if (Object)
        Object->Release();
    Object = NULL;
}

static ID3DBlob *Compile(const char *Entry, const char *Profile)
{
    ID3DBlob *Code = NULL;
    HRESULT hr = D3DCompile(PositionShader, sizeof(PositionShader) - 1, NULL, NULL, NULL, Entry, Profile, 0, 0, &Code, NULL);

    ok(hr == S_OK, "%s: compile %#lx\n", Entry, hr);
    return Code;
}

static void CheckTarget(ID3D11DeviceContext *Context, ID3D11Texture2D *Target, ID3D11Texture2D *Readback, const char *Profile)
{
    D3D11_MAPPED_SUBRESOURCE Map;
    HRESULT hr;

    Context->CopyResource(Readback, Target);
    hr = Context->Map(Readback, 0, D3D11_MAP_READ, 0, &Map);
    ok(hr == S_OK, "%s: map %#lx\n", Profile, hr);
    if (FAILED(hr))
        return;
    for (UINT Y = 0; Y < SIZE; Y++)
    {
        for (UINT X = 0; X < SIZE; X++)
        {
            const FLOAT *Pixel = reinterpret_cast<const FLOAT *>(static_cast<const BYTE *>(Map.pData) + Y * Map.RowPitch) + X * 4;

            ok(Pixel[0] == X + 0.5f && Pixel[1] == Y + 0.5f && Pixel[2] == 0.25f && Pixel[3] == 1.0f,
               "%s: pixel %u, %u is at %f, %f, %f, %f\n", Profile, X, Y, Pixel[0], Pixel[1], Pixel[2], Pixel[3]);
        }
    }
    Context->Unmap(Readback, 0);
}

static void CheckProfile(ID3D11Device *Device, ID3D11DeviceContext *Context, const char *Profile)
{
    D3D11_TEXTURE2D_DESC Desc = { SIZE, SIZE, 1, 1, DXGI_FORMAT_R32G32B32A32_FLOAT, { 1, 0 }, D3D11_USAGE_DEFAULT, D3D11_BIND_RENDER_TARGET };
    const D3D11_VIEWPORT Viewport = { 0, 0, SIZE, SIZE, 0, 1 };
    ID3DBlob *VertexCode = Compile("vs", "vs_4_0"), *PixelCode = Compile("ps", Profile);
    ID3D11Texture2D *Target = NULL, *Readback = NULL;
    ID3D11RenderTargetView *View = NULL;
    ID3D11VertexShader *Vertex = NULL;
    ID3D11PixelShader *Pixel = NULL;
    HRESULT hr;

    if (VertexCode && PixelCode)
    {
        hr = Device->CreateVertexShader(VertexCode->GetBufferPointer(), VertexCode->GetBufferSize(), NULL, &Vertex);
        ok(hr == S_OK, "vertex shader: %#lx\n", hr);
        hr = Device->CreatePixelShader(PixelCode->GetBufferPointer(), PixelCode->GetBufferSize(), NULL, &Pixel);
        ok(hr == S_OK, "%s: pixel shader %#lx\n", Profile, hr);
    }
    hr = Device->CreateTexture2D(&Desc, NULL, &Target);
    ok(hr == S_OK, "target: %#lx\n", hr);
    Desc.BindFlags = 0;
    Desc.Usage = D3D11_USAGE_STAGING;
    Desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    hr = Device->CreateTexture2D(&Desc, NULL, &Readback);
    ok(hr == S_OK, "readback: %#lx\n", hr);
    if (Target)
    {
        hr = Device->CreateRenderTargetView(Target, NULL, &View);
        ok(hr == S_OK, "view: %#lx\n", hr);
    }

    if (Vertex && Pixel && Readback && View)
    {
        Context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        Context->RSSetViewports(1, &Viewport);
        Context->VSSetShader(Vertex, NULL, 0);
        Context->PSSetShader(Pixel, NULL, 0);
        Context->OMSetRenderTargets(1, &View, NULL);
        Context->Draw(3, 0);
        CheckTarget(Context, Target, Readback, Profile);
        Context->ClearState();
    }
    Drop(View);
    Drop(Readback);
    Drop(Target);
    Drop(Pixel);
    Drop(Vertex);
    Drop(PixelCode);
    Drop(VertexCode);
}

static void TestAdapter(IDXGIAdapter *Adapter)
{
    static const D3D_FEATURE_LEVEL Levels[] = { D3D_FEATURE_LEVEL_11_0, D3D_FEATURE_LEVEL_10_1, D3D_FEATURE_LEVEL_10_0 };
    ID3D11DeviceContext *Context = NULL;
    ID3D11Device *Device = NULL;
    DXGI_ADAPTER_DESC Desc = {};
    D3D_FEATURE_LEVEL Level;
    HRESULT hr;

    Adapter->GetDesc(&Desc);
    hr = D3D11CreateDevice(Adapter, D3D_DRIVER_TYPE_UNKNOWN, NULL, 0, Levels, ARRAYSIZE(Levels), D3D11_SDK_VERSION, &Device, &Level, &Context);
    if (FAILED(hr))
    {
        skip("%ls: no device of feature level 10_0, %#lx\n", Desc.Description, hr);
        return;
    }
    trace("%ls, feature level %#x\n", Desc.Description, Level);
    CheckProfile(Device, Context, "ps_4_0");
    if (Level >= D3D_FEATURE_LEVEL_11_0)
        CheckProfile(Device, Context, "ps_5_0");
    Drop(Context);
    Drop(Device);
}

START_TEST(pixel_position)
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
