/*
 * PROJECT:     LiberNT API tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Tests the integer and floating point attributes that Direct3D 11 hands to a vertex shader
 * COPYRIGHT:   Copyright 2026 LiberNT
 */

#include <apitest.h>
#include <d3d11.h>
#include <d3dcompiler.h>

static const char AttributeShader[] =
    "struct V { float4 p : SV_Position; nointerpolation uint4 v : VALUE; };\n"
    "V vs(TYPE value : A) { V o; o.p = float4(0, 0, 0.5, 1); o.v = asuint(value); return o; }\n"
    "uint4 ps(V i) : SV_Target { return i.v; }\n";

enum { SHADER_FLOAT, SHADER_INT, SHADER_UINT, SHADER_COUNT };

struct ATTRIBUTE_CASE
{
    const char *Name;
    DXGI_FORMAT Format;
    UINT Shader;
    UINT Data[4];
    UINT Expected[4];
};

static const ATTRIBUTE_CASE Cases[] =
{
    { "R32_SINT", DXGI_FORMAT_R32_SINT, SHADER_INT, { 0xfffffffb }, { 0xfffffffb, 0, 0, 1 } },
    { "R32_UINT", DXGI_FORMAT_R32_UINT, SHADER_UINT, { 0x80000001 }, { 0x80000001, 0, 0, 1 } },
    { "R32G32B32A32_SINT", DXGI_FORMAT_R32G32B32A32_SINT, SHADER_INT, { 1, 0xffff0002, 0x7fffffff, 0x01020304 }, { 1, 0xffff0002, 0x7fffffff, 0x01020304 } },
    { "R16G16_SINT", DXGI_FORMAT_R16G16_SINT, SHADER_INT, { 0x7fff8000 }, { 0xffff8000, 0x7fff, 0, 1 } },
    { "R16G16B16A16_UINT", DXGI_FORMAT_R16G16B16A16_UINT, SHADER_UINT, { 0xffff0001, 0x80000003 }, { 1, 0xffff, 3, 0x8000 } },
    { "R8G8B8A8_UINT", DXGI_FORMAT_R8G8B8A8_UINT, SHADER_UINT, { 0xff800201 }, { 1, 2, 0x80, 0xff } },
    { "R8G8B8A8_SINT", DXGI_FORMAT_R8G8B8A8_SINT, SHADER_INT, { 0xff800201 }, { 1, 2, 0xffffff80, 0xffffffff } },
    { "R32_FLOAT", DXGI_FORMAT_R32_FLOAT, SHADER_FLOAT, { 0xc0200000 }, { 0xc0200000, 0, 0, 0x3f800000 } },
    { "R32G32B32A32_FLOAT", DXGI_FORMAT_R32G32B32A32_FLOAT, SHADER_FLOAT, { 0x3f800000, 0x40000000, 0xbf000000, 0x42c80000 }, { 0x3f800000, 0x40000000, 0xbf000000, 0x42c80000 } },
    { "R16G16_FLOAT", DXGI_FORMAT_R16G16_FLOAT, SHADER_FLOAT, { 0xc0003c00 }, { 0x3f800000, 0xc0000000, 0, 0x3f800000 } },
    { "R8G8B8A8_UNORM", DXGI_FORMAT_R8G8B8A8_UNORM, SHADER_FLOAT, { 0xff0000ff }, { 0x3f800000, 0, 0, 0x3f800000 } },
    { "R16G16_SNORM", DXGI_FORMAT_R16G16_SNORM, SHADER_FLOAT, { 0x80017fff }, { 0x3f800000, 0xbf800000, 0, 0x3f800000 } },
};

struct ATTRIBUTE_TEST
{
    ID3D11Device *Device;
    ID3D11DeviceContext *Context;
    ID3DBlob *Code[SHADER_COUNT];
    ID3D11VertexShader *Vertex[SHADER_COUNT];
    ID3D11PixelShader *Pixel;
    ID3D11Texture2D *Target, *Readback;
    ID3D11RenderTargetView *View;
};

template <typename T> static void Drop(T *&Object)
{
    if (Object)
        Object->Release();
    Object = NULL;
}

static void Check(ATTRIBUTE_TEST *Test, const ATTRIBUTE_CASE *Case, BOOL Instanced)
{
    const D3D11_INPUT_ELEMENT_DESC Element = { "A", 0, Case->Format, 0, 0, Instanced ? D3D11_INPUT_PER_INSTANCE_DATA : D3D11_INPUT_PER_VERTEX_DATA, Instanced ? 1u : 0u };
    const D3D11_BUFFER_DESC Desc = { sizeof(Case->Data), D3D11_USAGE_IMMUTABLE, D3D11_BIND_VERTEX_BUFFER };
    const D3D11_SUBRESOURCE_DATA Data = { Case->Data };
    const D3D11_VIEWPORT Viewport = { 0, 0, 1, 1, 0, 1 };
    const FLOAT Black[4] = {};
    const UINT Stride = sizeof(Case->Data), Zero = 0;
    ID3D11DeviceContext *Context = Test->Context;
    ID3D11InputLayout *Layout = NULL;
    ID3D11Buffer *Buffer = NULL;
    D3D11_MAPPED_SUBRESOURCE Map;
    HRESULT hr;

    hr = Test->Device->CreateInputLayout(&Element, 1, Test->Code[Case->Shader]->GetBufferPointer(), Test->Code[Case->Shader]->GetBufferSize(), &Layout);
    ok(hr == S_OK, "%s: layout %#lx\n", Case->Name, hr);
    hr = Test->Device->CreateBuffer(&Desc, &Data, &Buffer);
    ok(hr == S_OK, "%s: buffer %#lx\n", Case->Name, hr);
    if (Layout && Buffer)
    {
        Context->ClearRenderTargetView(Test->View, Black);
        Context->OMSetRenderTargets(1, &Test->View, NULL);
        Context->RSSetViewports(1, &Viewport);
        Context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_POINTLIST);
        Context->IASetInputLayout(Layout);
        Context->IASetVertexBuffers(0, 1, &Buffer, &Stride, &Zero);
        Context->VSSetShader(Test->Vertex[Case->Shader], NULL, 0);
        Context->PSSetShader(Test->Pixel, NULL, 0);
        Context->DrawInstanced(1, 1, 0, 0);
        Context->CopyResource(Test->Readback, Test->Target);
        hr = Context->Map(Test->Readback, 0, D3D11_MAP_READ, 0, &Map);
        ok(hr == S_OK, "%s: map %#lx\n", Case->Name, hr);
        if (SUCCEEDED(hr))
        {
            const UINT *Actual = (const UINT *)Map.pData;

            for (UINT Index = 0; Index < 4; Index++)
                ok(Actual[Index] == Case->Expected[Index], "%s, per %s, component %u: %#x, expected %#x\n", Case->Name, Instanced ? "instance" : "vertex", Index, Actual[Index], Case->Expected[Index]);
            Context->Unmap(Test->Readback, 0);
        }
    }
    Drop(Buffer);
    Drop(Layout);
}

static ID3DBlob *Compile(const char *Entry, const char *Profile, const char *Type)
{
    const D3D_SHADER_MACRO Macros[] = { { "TYPE", Type }, {} };
    ID3DBlob *Code = NULL;
    HRESULT hr = D3DCompile(AttributeShader, sizeof(AttributeShader) - 1, NULL, Macros, NULL, Entry, Profile, 0, 0, &Code, NULL);

    ok(hr == S_OK, "%s, %s: compile %#lx\n", Entry, Type, hr);
    return Code;
}

static BOOL Init(ATTRIBUTE_TEST *Test)
{
    static const char *const Types[SHADER_COUNT] = { "float4", "int4", "uint4" };
    D3D11_TEXTURE2D_DESC Desc = { 1, 1, 1, 1, DXGI_FORMAT_R32G32B32A32_UINT, { 1, 0 }, D3D11_USAGE_DEFAULT, D3D11_BIND_RENDER_TARGET };
    ID3DBlob *Code;
    HRESULT hr;

    for (UINT Index = 0; Index < SHADER_COUNT; Index++)
    {
        Test->Code[Index] = Compile("vs", "vs_4_0", Types[Index]);
        if (!Test->Code[Index])
            return FALSE;
        hr = Test->Device->CreateVertexShader(Test->Code[Index]->GetBufferPointer(), Test->Code[Index]->GetBufferSize(), NULL, &Test->Vertex[Index]);
        ok(hr == S_OK, "%s: vertex shader %#lx\n", Types[Index], hr);
        if (FAILED(hr))
            return FALSE;
    }
    Code = Compile("ps", "ps_4_0", "float4");
    if (!Code)
        return FALSE;
    hr = Test->Device->CreatePixelShader(Code->GetBufferPointer(), Code->GetBufferSize(), NULL, &Test->Pixel);
    ok(hr == S_OK, "pixel shader: %#lx\n", hr);
    Code->Release();
    hr = Test->Device->CreateTexture2D(&Desc, NULL, &Test->Target);
    ok(hr == S_OK, "target: %#lx\n", hr);
    if (FAILED(hr))
        return FALSE;
    hr = Test->Device->CreateRenderTargetView(Test->Target, NULL, &Test->View);
    ok(hr == S_OK, "view: %#lx\n", hr);
    Desc.BindFlags = 0;
    Desc.Usage = D3D11_USAGE_STAGING;
    Desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    hr = Test->Device->CreateTexture2D(&Desc, NULL, &Test->Readback);
    ok(hr == S_OK, "readback: %#lx\n", hr);
    return Test->Pixel && Test->View && Test->Readback;
}

static void TestAdapter(IDXGIAdapter *Adapter)
{
    static const D3D_FEATURE_LEVEL Levels[] = { D3D_FEATURE_LEVEL_11_0, D3D_FEATURE_LEVEL_10_1, D3D_FEATURE_LEVEL_10_0 };
    DXGI_ADAPTER_DESC Desc = {};
    D3D_FEATURE_LEVEL Level;
    ATTRIBUTE_TEST Test = {};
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
        for (UINT Index = 0; Index < ARRAYSIZE(Cases); Index++)
        {
            Check(&Test, &Cases[Index], FALSE);
            Check(&Test, &Cases[Index], TRUE);
        }
        hr = Test.Device->GetDeviceRemovedReason();
        ok(hr == S_OK, "removed: %#lx\n", hr);
    }
    Drop(Test.View);
    Drop(Test.Readback);
    Drop(Test.Target);
    Drop(Test.Pixel);
    for (UINT Index = 0; Index < SHADER_COUNT; Index++)
    {
        Drop(Test.Vertex[Index]);
        Drop(Test.Code[Index]);
    }
    Drop(Test.Context);
    Drop(Test.Device);
}

START_TEST(vertex_attributes)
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
