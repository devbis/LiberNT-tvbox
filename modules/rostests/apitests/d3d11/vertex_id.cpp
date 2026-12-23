/*
 * PROJECT:     LiberNT API tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Tests the SV_VertexID that Direct3D 11 draws hand to a vertex shader
 * COPYRIGHT:   Copyright 2026 LiberNT
 */

#include <apitest.h>
#include <d3d11.h>
#include <d3dcompiler.h>

#define ID_COLUMNS 32
#define ID_ROWS 2
#define ID_VERTICES 32
#define ID_FIRST_VALUE 100

static const char IdShader[] =
    "struct V { float4 p : SV_Position; nointerpolation uint v : VALUE; };\n"
    "V Place(uint id, uint row, uint value)\n"
    "{\n"
    "    V o;\n"
    "    o.p = float4((id + 0.5) / 16.0 - 1.0, 0.5 - float(row), 0.5, 1);\n"
    "    o.v = value;\n"
    "    return o;\n"
    "}\n"
    "V fetched(float value : A, uint id : SV_VertexID, uint row : SV_InstanceID) { return Place(id, row, uint(value)); }\n"
    "V bare(uint id : SV_VertexID, uint row : SV_InstanceID) { return Place(id, row, id + 1); }\n"
    "uint ps(V i) : SV_Target { return i.v; }\n";

struct ID_CASE
{
    const char *Name;
    BOOL Fetched, Indexed;
    UINT Count, Instances, First;
    INT Base;
};

static const ID_CASE Cases[] =
{
    { "draw without a vertex buffer", FALSE, FALSE, 4, 1, 0, 0 },
    { "draw without a vertex buffer from vertex 5", FALSE, FALSE, 4, 1, 5, 0 },
    { "draw", TRUE, FALSE, 4, 1, 0, 0 },
    { "draw from vertex 5", TRUE, FALSE, 4, 1, 5, 0 },
    { "instanced draw from vertex 5", TRUE, FALSE, 3, 2, 5, 0 },
    { "indexed draw", TRUE, TRUE, 4, 1, 0, 0 },
    { "indexed draw from index 4", TRUE, TRUE, 4, 1, 4, 0 },
    { "indexed draw with base vertex 9", TRUE, TRUE, 4, 1, 0, 9 },
    { "indexed draw with base vertex -3", TRUE, TRUE, 4, 1, 4, -3 },
    { "instanced indexed draw with base vertex 9", TRUE, TRUE, 3, 2, 4, 9 },
    { "indexed draw without a vertex buffer with base vertex 9", FALSE, TRUE, 4, 1, 4, 9 },
};

static const USHORT Indices[] = { 3, 0, 2, 1, 12, 6, 7, 10 };

struct ID_TEST
{
    ID3D11Device *Device;
    ID3D11DeviceContext *Context;
    ID3D11VertexShader *Vertex[2];
    ID3D11PixelShader *Pixel;
    ID3D11InputLayout *Layout;
    ID3D11Buffer *Vertices, *IndexBuffer;
    ID3D11Texture2D *Target, *Readback;
    ID3D11RenderTargetView *View;
};

template <typename T> static void Drop(T *&Object)
{
    if (Object)
        Object->Release();
    Object = NULL;
}

static void Check(ID_TEST *Test, const ID_CASE *Case)
{
    const D3D11_VIEWPORT Viewport = { 0, 0, ID_COLUMNS, ID_ROWS, 0, 1 };
    const FLOAT Black[4] = {};
    const UINT Stride = sizeof(FLOAT), Zero = 0;
    UINT Expected[ID_ROWS][ID_COLUMNS] = {};
    ID3D11DeviceContext *Context = Test->Context;
    D3D11_MAPPED_SUBRESOURCE Map;
    HRESULT hr;

    for (UINT Row = 0; Row < Case->Instances; Row++)
    {
        for (UINT Vertex = 0; Vertex < Case->Count; Vertex++)
        {
            const UINT Id = Case->Indexed ? Indices[Case->First + Vertex] : Vertex;
            const UINT Fetched = Case->Indexed ? Id + Case->Base : Case->First + Vertex;

            Expected[Row][Id] = Case->Fetched ? ID_FIRST_VALUE + Fetched : Id + 1;
        }
    }

    Context->ClearState();
    Context->ClearRenderTargetView(Test->View, Black);
    Context->OMSetRenderTargets(1, &Test->View, NULL);
    Context->RSSetViewports(1, &Viewport);
    Context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_POINTLIST);
    Context->VSSetShader(Test->Vertex[Case->Fetched], NULL, 0);
    Context->PSSetShader(Test->Pixel, NULL, 0);
    if (Case->Fetched)
    {
        Context->IASetInputLayout(Test->Layout);
        Context->IASetVertexBuffers(0, 1, &Test->Vertices, &Stride, &Zero);
    }
    if (Case->Indexed)
    {
        Context->IASetIndexBuffer(Test->IndexBuffer, DXGI_FORMAT_R16_UINT, 0);
        if (Case->Instances == 1)
            Context->DrawIndexed(Case->Count, Case->First, Case->Base);
        else
            Context->DrawIndexedInstanced(Case->Count, Case->Instances, Case->First, Case->Base, 0);
    }
    else if (Case->Instances == 1)
    {
        Context->Draw(Case->Count, Case->First);
    }
    else
    {
        Context->DrawInstanced(Case->Count, Case->Instances, Case->First, 0);
    }
    Context->CopyResource(Test->Readback, Test->Target);
    hr = Context->Map(Test->Readback, 0, D3D11_MAP_READ, 0, &Map);
    ok(hr == S_OK, "%s: map %#lx\n", Case->Name, hr);
    if (FAILED(hr))
        return;
    for (UINT Row = 0; Row < ID_ROWS; Row++)
    {
        const UINT *Actual = (const UINT *)((const BYTE *)Map.pData + Row * Map.RowPitch);

        for (UINT Column = 0; Column < ID_COLUMNS; Column++)
            ok(Actual[Column] == Expected[Row][Column], "%s: instance %u, id %u: %u, expected %u\n", Case->Name, Row, Column, Actual[Column], Expected[Row][Column]);
    }
    Context->Unmap(Test->Readback, 0);
}

static ID3DBlob *Compile(const char *Entry, const char *Profile)
{
    ID3DBlob *Code = NULL;
    HRESULT hr = D3DCompile(IdShader, sizeof(IdShader) - 1, NULL, NULL, NULL, Entry, Profile, 0, 0, &Code, NULL);

    ok(hr == S_OK, "%s: compile %#lx\n", Entry, hr);
    return Code;
}

static BOOL Init(ID_TEST *Test)
{
    static const char *const Entries[] = { "bare", "fetched" };
    static const D3D11_INPUT_ELEMENT_DESC Element = { "A", 0, DXGI_FORMAT_R32_FLOAT, 0, 0, D3D11_INPUT_PER_VERTEX_DATA, 0 };
    D3D11_TEXTURE2D_DESC Desc = { ID_COLUMNS, ID_ROWS, 1, 1, DXGI_FORMAT_R32_UINT, { 1, 0 }, D3D11_USAGE_DEFAULT, D3D11_BIND_RENDER_TARGET };
    D3D11_BUFFER_DESC Buffer = { ID_VERTICES * sizeof(FLOAT), D3D11_USAGE_IMMUTABLE, D3D11_BIND_VERTEX_BUFFER };
    FLOAT Values[ID_VERTICES];
    D3D11_SUBRESOURCE_DATA Data = { Values };
    ID3DBlob *Code;
    HRESULT hr;

    for (UINT Index = 0; Index < ARRAYSIZE(Entries); Index++)
    {
        Code = Compile(Entries[Index], "vs_4_0");
        if (!Code)
            return FALSE;
        hr = Test->Device->CreateVertexShader(Code->GetBufferPointer(), Code->GetBufferSize(), NULL, &Test->Vertex[Index]);
        ok(hr == S_OK, "%s: vertex shader %#lx\n", Entries[Index], hr);
        if (Index == 1)
        {
            hr = Test->Device->CreateInputLayout(&Element, 1, Code->GetBufferPointer(), Code->GetBufferSize(), &Test->Layout);
            ok(hr == S_OK, "layout: %#lx\n", hr);
        }
        Code->Release();
    }
    Code = Compile("ps", "ps_4_0");
    if (!Code)
        return FALSE;
    hr = Test->Device->CreatePixelShader(Code->GetBufferPointer(), Code->GetBufferSize(), NULL, &Test->Pixel);
    ok(hr == S_OK, "pixel shader: %#lx\n", hr);
    Code->Release();
    for (UINT Index = 0; Index < ID_VERTICES; Index++)
        Values[Index] = (FLOAT)(ID_FIRST_VALUE + Index);
    hr = Test->Device->CreateBuffer(&Buffer, &Data, &Test->Vertices);
    ok(hr == S_OK, "vertices: %#lx\n", hr);
    Buffer.ByteWidth = sizeof(Indices);
    Buffer.BindFlags = D3D11_BIND_INDEX_BUFFER;
    Data.pSysMem = Indices;
    hr = Test->Device->CreateBuffer(&Buffer, &Data, &Test->IndexBuffer);
    ok(hr == S_OK, "indices: %#lx\n", hr);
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
    return Test->Vertex[0] && Test->Vertex[1] && Test->Pixel && Test->Layout && Test->Vertices && Test->IndexBuffer && Test->View && Test->Readback;
}

static void TestAdapter(IDXGIAdapter *Adapter)
{
    static const D3D_FEATURE_LEVEL Levels[] = { D3D_FEATURE_LEVEL_11_0, D3D_FEATURE_LEVEL_10_1, D3D_FEATURE_LEVEL_10_0 };
    DXGI_ADAPTER_DESC Desc = {};
    D3D_FEATURE_LEVEL Level;
    ID_TEST Test = {};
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
            Check(&Test, &Cases[Index]);
        hr = Test.Device->GetDeviceRemovedReason();
        ok(hr == S_OK, "removed: %#lx\n", hr);
    }
    Drop(Test.View);
    Drop(Test.Readback);
    Drop(Test.Target);
    Drop(Test.IndexBuffer);
    Drop(Test.Vertices);
    Drop(Test.Layout);
    Drop(Test.Pixel);
    Drop(Test.Vertex[1]);
    Drop(Test.Vertex[0]);
    Drop(Test.Context);
    Drop(Test.Device);
}

START_TEST(vertex_id)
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
