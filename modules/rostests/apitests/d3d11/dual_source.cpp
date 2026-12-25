/*
 * PROJECT:     LiberNT API tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Tests blending with the second colour output of a Direct3D 11 pixel shader
 * COPYRIGHT:   Copyright 2026 LiberNT
 */

#include <apitest.h>
#include <d3d11.h>
#include <d3dcompiler.h>

static const char BlendShader[] =
    "cbuffer C : register(b0) { float4 First, Second; };\n"
    "struct O { float4 a : SV_Target0; float4 b : SV_Target1; };\n"
    "float4 vs(uint id : SV_VertexID) : SV_Position { return float4(id == 1 ? 3 : -1, id == 2 ? -3 : 1, 0.5, 1); }\n"
    "O ps(float4 p : SV_Position) { O o; o.a = First; o.b = Second; return o; }\n"
    "float4 single(float4 p : SV_Position) : SV_Target { return First; }\n";

static const FLOAT Colors[2][4] = { { 0.2f, 0.4f, 0.6f, 0.8f }, { 1.0f, 0.6f, 0.2f, 0.4f } };
static const FLOAT Background[4] = { 0.4f, 0.8f, 1.0f, 0.6f };

struct FACTOR_CASE
{
    const char *Name;
    D3D11_BLEND Source, Dest, SourceAlpha, DestAlpha;
    FLOAT Expected[4];
};

static const FACTOR_CASE Cases[] =
{
    { "one, inverse second colour", D3D11_BLEND_ONE, D3D11_BLEND_INV_SRC1_COLOR, D3D11_BLEND_ONE, D3D11_BLEND_INV_SRC1_ALPHA, { 0.2f, 0.72f, 1.0f, 1.0f } },
    { "second colour, inverse second colour", D3D11_BLEND_SRC1_COLOR, D3D11_BLEND_INV_SRC1_COLOR, D3D11_BLEND_SRC1_ALPHA, D3D11_BLEND_INV_SRC1_ALPHA, { 0.2f, 0.56f, 0.92f, 0.68f } },
    { "zero, second colour", D3D11_BLEND_ZERO, D3D11_BLEND_SRC1_COLOR, D3D11_BLEND_ZERO, D3D11_BLEND_SRC1_ALPHA, { 0.4f, 0.48f, 0.2f, 0.24f } },
    { "second alpha, inverse second alpha", D3D11_BLEND_SRC1_ALPHA, D3D11_BLEND_INV_SRC1_ALPHA, D3D11_BLEND_ONE, D3D11_BLEND_ZERO, { 0.32f, 0.64f, 0.84f, 0.8f } },
    { "second factors in alpha only", D3D11_BLEND_ONE, D3D11_BLEND_ZERO, D3D11_BLEND_ZERO, D3D11_BLEND_SRC1_ALPHA, { 0.2f, 0.4f, 0.6f, 0.24f } },
};

static const DXGI_FORMAT Formats[] = { DXGI_FORMAT_R8G8B8A8_UNORM, DXGI_FORMAT_B8G8R8A8_UNORM };

struct BLEND_TEST
{
    ID3D11Device *Device;
    ID3D11DeviceContext *Context;
    ID3D11VertexShader *Vertex;
    ID3D11PixelShader *Pixel, *Single;
    ID3D11Buffer *Constants;
    ID3D11Texture2D *Target[2], *Readback;
    ID3D11RenderTargetView *View[2];
};

template <typename T> static void Drop(T *&Object)
{
    if (Object)
        Object->Release();
    Object = NULL;
}

static ID3D11BlendState *CreateBlend(BLEND_TEST *Test, const FACTOR_CASE *Case)
{
    D3D11_BLEND_DESC Desc = {};
    ID3D11BlendState *State = NULL;
    HRESULT hr;

    Desc.RenderTarget[0].BlendEnable = TRUE;
    Desc.RenderTarget[0].SrcBlend = Case->Source;
    Desc.RenderTarget[0].DestBlend = Case->Dest;
    Desc.RenderTarget[0].BlendOp = D3D11_BLEND_OP_ADD;
    Desc.RenderTarget[0].SrcBlendAlpha = Case->SourceAlpha;
    Desc.RenderTarget[0].DestBlendAlpha = Case->DestAlpha;
    Desc.RenderTarget[0].BlendOpAlpha = D3D11_BLEND_OP_ADD;
    Desc.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
    hr = Test->Device->CreateBlendState(&Desc, &State);
    ok(hr == S_OK, "%s: blend state %#lx\n", Case->Name, hr);
    return State;
}

static void Clear(BLEND_TEST *Test)
{
    for (UINT Index = 0; Index < ARRAYSIZE(Test->View); Index++)
        Test->Context->ClearRenderTargetView(Test->View[Index], Background);
}

static void CheckTarget(BLEND_TEST *Test, UINT Target, DXGI_FORMAT Format, const FLOAT *Expected, const char *Name)
{
    D3D11_MAPPED_SUBRESOURCE Map;
    HRESULT hr;

    Test->Context->CopyResource(Test->Readback, Test->Target[Target]);
    hr = Test->Context->Map(Test->Readback, 0, D3D11_MAP_READ, 0, &Map);
    ok(hr == S_OK, "%s: map %#lx\n", Name, hr);
    if (FAILED(hr))
        return;
    for (UINT Index = 0; Index < 4; Index++)
    {
        const UINT Offset = Format == DXGI_FORMAT_B8G8R8A8_UNORM && Index < 3 ? 2 - Index : Index;
        const INT Actual = static_cast<const BYTE *>(Map.pData)[Offset], Value = static_cast<INT>(Expected[Index] * 255 + 0.5f);

        ok(abs(Actual - Value) <= 2, "format %u, %s, target %u, component %u: %d, expected %d\n", Format, Name, Target, Index, Actual, Value);
    }
    Test->Context->Unmap(Test->Readback, 0);
}

static void DrawDual(BLEND_TEST *Test, ID3D11BlendState *State)
{
    Test->Context->OMSetRenderTargets(1, Test->View, NULL);
    Test->Context->OMSetBlendState(State, NULL, ~0u);
    Test->Context->Draw(3, 0);
}

static void CheckFormat(BLEND_TEST *Test, DXGI_FORMAT Format)
{
    D3D11_TEXTURE2D_DESC Desc = { 1, 1, 1, 1, Format, { 1, 0 }, D3D11_USAGE_DEFAULT, D3D11_BIND_RENDER_TARGET };
    const D3D11_VIEWPORT Viewport = { 0, 0, 1, 1, 0, 1 };
    ID3D11DeviceContext *Context = Test->Context;
    ID3D11BlendState *State;
    HRESULT hr;

    for (UINT Index = 0; Index < ARRAYSIZE(Test->Target); Index++)
    {
        hr = Test->Device->CreateTexture2D(&Desc, NULL, &Test->Target[Index]);
        ok(hr == S_OK, "format %u: target %#lx\n", Format, hr);
        if (FAILED(hr))
            return;
        hr = Test->Device->CreateRenderTargetView(Test->Target[Index], NULL, &Test->View[Index]);
        ok(hr == S_OK, "format %u: view %#lx\n", Format, hr);
        if (FAILED(hr))
            return;
    }
    Desc.BindFlags = 0;
    Desc.Usage = D3D11_USAGE_STAGING;
    Desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    hr = Test->Device->CreateTexture2D(&Desc, NULL, &Test->Readback);
    ok(hr == S_OK, "format %u: readback %#lx\n", Format, hr);
    if (FAILED(hr))
        return;

    Context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    Context->RSSetViewports(1, &Viewport);
    Context->VSSetShader(Test->Vertex, NULL, 0);
    Context->PSSetConstantBuffers(0, 1, &Test->Constants);

    for (UINT Index = 0; Index < ARRAYSIZE(Cases); Index++)
    {
        State = CreateBlend(Test, &Cases[Index]);
        if (!State)
            continue;

        Clear(Test);
        Context->OMSetBlendState(NULL, NULL, ~0u);
        Context->PSSetShader(Test->Pixel, NULL, 0);
        DrawDual(Test, State);
        CheckTarget(Test, 0, Format, Cases[Index].Expected, Cases[Index].Name);

        Clear(Test);
        Context->PSSetShader(Test->Single, NULL, 0);
        Context->OMSetBlendState(State, NULL, ~0u);
        Context->PSSetShader(Test->Pixel, NULL, 0);
        DrawDual(Test, State);
        CheckTarget(Test, 0, Format, Cases[Index].Expected, "shader set after the blend state");

        Clear(Test);
        Context->OMSetBlendState(NULL, NULL, ~0u);
        Context->OMSetRenderTargets(2, Test->View, NULL);
        Context->Draw(3, 0);
        CheckTarget(Test, 0, Format, Colors[0], "two targets");
        CheckTarget(Test, 1, Format, Colors[1], "two targets");

        Clear(Test);
        Context->OMSetRenderTargets(2, Test->View, NULL);
        Context->Draw(3, 0);
        Context->ClearRenderTargetView(Test->View[0], Background);
        DrawDual(Test, State);
        CheckTarget(Test, 0, Format, Cases[Index].Expected, "after two targets");
        CheckTarget(Test, 1, Format, Colors[1], "after two targets");
        State->Release();
    }
}

static ID3DBlob *Compile(const char *Entry, const char *Profile)
{
    ID3DBlob *Code = NULL;
    HRESULT hr = D3DCompile(BlendShader, sizeof(BlendShader) - 1, NULL, NULL, NULL, Entry, Profile, 0, 0, &Code, NULL);

    ok(hr == S_OK, "%s: compile %#lx\n", Entry, hr);
    return Code;
}

static BOOL Init(BLEND_TEST *Test)
{
    const D3D11_BUFFER_DESC Desc = { sizeof(Colors), D3D11_USAGE_IMMUTABLE, D3D11_BIND_CONSTANT_BUFFER };
    const D3D11_SUBRESOURCE_DATA Data = { Colors };
    ID3DBlob *Vertex = Compile("vs", "vs_4_0"), *Pixel = Compile("ps", "ps_4_0"), *Single = Compile("single", "ps_4_0");
    HRESULT hr;

    if (Vertex && Pixel && Single)
    {
        hr = Test->Device->CreateVertexShader(Vertex->GetBufferPointer(), Vertex->GetBufferSize(), NULL, &Test->Vertex);
        ok(hr == S_OK, "vertex shader: %#lx\n", hr);
        hr = Test->Device->CreatePixelShader(Pixel->GetBufferPointer(), Pixel->GetBufferSize(), NULL, &Test->Pixel);
        ok(hr == S_OK, "pixel shader: %#lx\n", hr);
        hr = Test->Device->CreatePixelShader(Single->GetBufferPointer(), Single->GetBufferSize(), NULL, &Test->Single);
        ok(hr == S_OK, "single pixel shader: %#lx\n", hr);
        hr = Test->Device->CreateBuffer(&Desc, &Data, &Test->Constants);
        ok(hr == S_OK, "constants: %#lx\n", hr);
    }
    Drop(Vertex);
    Drop(Pixel);
    Drop(Single);
    return Test->Vertex && Test->Pixel && Test->Single && Test->Constants;
}

static void DropTargets(BLEND_TEST *Test)
{
    Test->Context->ClearState();
    for (UINT Index = 0; Index < ARRAYSIZE(Test->Target); Index++)
    {
        Drop(Test->View[Index]);
        Drop(Test->Target[Index]);
    }
    Drop(Test->Readback);
}

static void TestAdapter(IDXGIAdapter *Adapter)
{
    static const D3D_FEATURE_LEVEL Levels[] = { D3D_FEATURE_LEVEL_11_0, D3D_FEATURE_LEVEL_10_1, D3D_FEATURE_LEVEL_10_0 };
    DXGI_ADAPTER_DESC Desc = {};
    D3D_FEATURE_LEVEL Level;
    BLEND_TEST Test = {};
    HRESULT hr;

    Adapter->GetDesc(&Desc);
    hr = D3D11CreateDevice(Adapter, D3D_DRIVER_TYPE_UNKNOWN, NULL, 0, Levels, ARRAYSIZE(Levels), D3D11_SDK_VERSION, &Test.Device, &Level, &Test.Context);
    if (FAILED(hr))
    {
        skip("%ls: no device of feature level 10_0, %#lx\n", Desc.Description, hr);
        return;
    }
    trace("%ls, feature level %#x\n", Desc.Description, Level);
    if (Init(&Test))
    {
        for (UINT Index = 0; Index < ARRAYSIZE(Formats); Index++)
        {
            CheckFormat(&Test, Formats[Index]);
            DropTargets(&Test);
        }
        hr = Test.Device->GetDeviceRemovedReason();
        ok(hr == S_OK, "removed: %#lx\n", hr);
    }
    Drop(Test.Constants);
    Drop(Test.Single);
    Drop(Test.Pixel);
    Drop(Test.Vertex);
    Drop(Test.Context);
    Drop(Test.Device);
}

START_TEST(dual_source)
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
