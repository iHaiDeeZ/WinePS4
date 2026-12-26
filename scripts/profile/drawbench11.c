/* drawbench11 <frames> <draws> <talk>: the same for Direct3D 11, the way an engine's renderer draws: a constant buffer or two written
 * for each draw (MAP_WRITE_DISCARD), views, samplers, input assembler, shaders; four targets; a few dispatches. */
#define COBJMACROS
#define INITGUID
#include <windows.h>
#include <d3d11.h>
#include <stdio.h>
#include <stdlib.h>
typedef HRESULT (WINAPI *compile_t)(const void *, SIZE_T, const char *, const void *, void *, const char *, const char *, UINT, UINT, ID3D10Blob **, ID3D10Blob **);
static const char vs_src[] =
"cbuffer V : register(b0) { float4x4 vp; float4 l[8]; }; cbuffer O : register(b1) { float4x4 world; float4 par[4]; };\n"
"struct I { float3 p : POSITION; float3 n : NORMAL; float2 t : TEXCOORD0; }; struct P { float4 p : SV_Position; float2 t : TEXCOORD0; float4 c : COLOR0; float3 n : TEXCOORD1; };\n"
"P main(I i) { P o; float4 w = mul(float4(i.p,1), world); o.p = mul(w, vp); o.n = mul(i.n, (float3x3)world); float4 c = 0; for (int k = 0; k < 3 + VAR; k++) c += saturate(dot(o.n, l[k].xyz)) * l[k].w; o.c = c + par[0]; o.t = i.t * (1 + VAR * 0.5); return o; }\n";
static const char ps_src[] =
"Texture2D a : register(t0); Texture2D b : register(t1); Texture2D c3 : register(t2); SamplerState s : register(s0); SamplerState r : register(s1); cbuffer M : register(b0) { float4 tint; float4 par[7]; };\n"
"struct P { float4 p : SV_Position; float2 t : TEXCOORD0; float4 c : COLOR0; float3 n : TEXCOORD1; };\n"
"float4 main(P i) : SV_Target { float4 x = a.Sample(s, i.t), y = b.Sample(r, i.t * par[0].xy + par[VAR].zw), z = c3.Sample(s, i.t); if (x.a < par[1].x) discard; return lerp(x, y, par[2].x) * i.c * tint * z + saturate(normalize(i.n).z) * par[3]; }\n";
static const char cs_src[] = "RWTexture2D<float4> o : register(u0); Texture2D<float4> t : register(t0); cbuffer C : register(b0) { float4 k; }; [numthreads(8,8,1)] void main(uint3 i : SV_DispatchThreadID) { o[i.xy] = t[i.xy] * k + t[i.xy + 1]; }";
static compile_t comp;
static ID3D10Blob *build( const char *src, const char *target, int var )
{
    char v[8]; const char *m[4] = { "VAR", v, 0, 0 }; ID3D10Blob *b = 0, *e = 0; sprintf( v, "%d", var );
    HRESULT h = comp( src, strlen( src ), "s", m, 0, "main", target, 0, 0, &b, &e );
    if (FAILED(h)) { printf( "compile %s: %lx %s\n", target, h, e ? (char *)ID3D10Blob_GetBufferPointer( e ) : "" ); exit( 1 ); }
    return b;
}
int main( int argc, char **argv )
{
    int frames = argc > 1 ? atoi( argv[1] ) : 100, draws = argc > 2 ? atoi( argv[2] ) : 2000, talk = argc > 3 ? atoi( argv[3] ) : 0, f, i;
    HWND w = CreateWindowA( "static", "x", WS_POPUP | WS_VISIBLE, 0, 0, 640, 360, 0, 0, 0, 0 );
    ID3D11Device *d; ID3D11DeviceContext *c; IDXGISwapChain *sc; ID3D11Texture2D *bb; ID3D11RenderTargetView *rtv[4]; ID3D11DepthStencilView *dsv; D3D_FEATURE_LEVEL fl; DXGI_SWAP_CHAIN_DESC sd = {{0}};
    ID3D11VertexShader *vs[8]; ID3D11PixelShader *ps[8]; ID3D11ComputeShader *cs; ID3D11ShaderResourceView *srv[64], *rsrv[4]; ID3D11UnorderedAccessView *uav; ID3D11Buffer *vb[16], *ib[8], *cbv, *cbo, *cbm, *cbc; ID3D11SamplerState *smp[4];
    ID3D11BlendState *bs[2]; ID3D11DepthStencilState *ds[2]; ID3D11RasterizerState *rs[2]; ID3D11InputLayout *il; ID3D10Blob *b0 = 0; HRESULT h;
    static const D3D11_INPUT_ELEMENT_DESC el[] = { {"POSITION",0,DXGI_FORMAT_R32G32B32_FLOAT,0,0,0,0},{"NORMAL",0,DXGI_FORMAT_R32G32B32_FLOAT,0,12,0,0},{"TEXCOORD",0,DXGI_FORMAT_R32G32_FLOAT,0,24,0,0} };
    comp = (compile_t)(void *)GetProcAddress( LoadLibraryA( "d3dcompiler_47.dll" ), "D3DCompile" );
    sd.BufferDesc.Width = 640; sd.BufferDesc.Height = 360; sd.BufferDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM; sd.SampleDesc.Count = 1; sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT; sd.BufferCount = 2; sd.OutputWindow = w; sd.Windowed = TRUE;
    h = D3D11CreateDeviceAndSwapChain( 0, D3D_DRIVER_TYPE_HARDWARE, 0, 0, 0, 0, D3D11_SDK_VERSION, &sd, &sc, &d, &fl, &c ); if (FAILED(h)) { printf( "device %lx\n", h ); return 1; }
    for (i = 0; i < 8; i++)
    {
        ID3D10Blob *b = build( vs_src, "vs_5_0", i % 5 ); if (!b0) b0 = b; ID3D11Device_CreateVertexShader( d, ID3D10Blob_GetBufferPointer( b ), ID3D10Blob_GetBufferSize( b ), 0, &vs[i] );
        b = build( ps_src, "ps_5_0", i % 6 ); ID3D11Device_CreatePixelShader( d, ID3D10Blob_GetBufferPointer( b ), ID3D10Blob_GetBufferSize( b ), 0, &ps[i] );
    }
    { ID3D10Blob *b = build( cs_src, "cs_5_0", 0 ); ID3D11Device_CreateComputeShader( d, ID3D10Blob_GetBufferPointer( b ), ID3D10Blob_GetBufferSize( b ), 0, &cs ); }
    ID3D11Device_CreateInputLayout( d, el, 3, ID3D10Blob_GetBufferPointer( b0 ), ID3D10Blob_GetBufferSize( b0 ), &il );
    { D3D11_TEXTURE2D_DESC t = { 64, 64, 1, 1, DXGI_FORMAT_R8G8B8A8_UNORM, {1,0}, D3D11_USAGE_DEFAULT, D3D11_BIND_SHADER_RESOURCE, 0, 0 }; ID3D11Texture2D *x;
      for (i = 0; i < 64; i++) { ID3D11Device_CreateTexture2D( d, &t, 0, &x ); ID3D11Device_CreateShaderResourceView( d, (ID3D11Resource *)x, 0, &srv[i] ); }
      t.Width = 640; t.Height = 360; t.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET | D3D11_BIND_UNORDERED_ACCESS;
      for (i = 1; i < 4; i++) { ID3D11Device_CreateTexture2D( d, &t, 0, &x ); ID3D11Device_CreateShaderResourceView( d, (ID3D11Resource *)x, 0, &rsrv[i] ); ID3D11Device_CreateRenderTargetView( d, (ID3D11Resource *)x, 0, &rtv[i] ); if (i == 3) ID3D11Device_CreateUnorderedAccessView( d, (ID3D11Resource *)x, 0, &uav ); }
      t.BindFlags = D3D11_BIND_DEPTH_STENCIL; t.Format = DXGI_FORMAT_D24_UNORM_S8_UINT; ID3D11Device_CreateTexture2D( d, &t, 0, &x ); ID3D11Device_CreateDepthStencilView( d, (ID3D11Resource *)x, 0, &dsv ); }
    IDXGISwapChain_GetBuffer( sc, 0, &IID_ID3D11Texture2D, (void **)&bb ); ID3D11Device_CreateRenderTargetView( d, (ID3D11Resource *)bb, 0, &rtv[0] );
    { D3D11_BUFFER_DESC b = { 65536, D3D11_USAGE_DEFAULT, D3D11_BIND_VERTEX_BUFFER, 0, 0, 0 }; for (i = 0; i < 16; i++) ID3D11Device_CreateBuffer( d, &b, 0, &vb[i] ); b.BindFlags = D3D11_BIND_INDEX_BUFFER; for (i = 0; i < 8; i++) ID3D11Device_CreateBuffer( d, &b, 0, &ib[i] );
      b.BindFlags = D3D11_BIND_CONSTANT_BUFFER; b.Usage = D3D11_USAGE_DYNAMIC; b.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE; b.ByteWidth = 256; ID3D11Device_CreateBuffer( d, &b, 0, &cbv ); ID3D11Device_CreateBuffer( d, &b, 0, &cbo ); ID3D11Device_CreateBuffer( d, &b, 0, &cbm ); ID3D11Device_CreateBuffer( d, &b, 0, &cbc ); }
    for (i = 0; i < 4; i++) { D3D11_SAMPLER_DESC s = { i & 1 ? D3D11_FILTER_MIN_MAG_MIP_LINEAR : D3D11_FILTER_MIN_MAG_MIP_POINT, D3D11_TEXTURE_ADDRESS_WRAP, D3D11_TEXTURE_ADDRESS_WRAP, D3D11_TEXTURE_ADDRESS_WRAP, i, 1, D3D11_COMPARISON_NEVER, {0}, 0, 100 }; ID3D11Device_CreateSamplerState( d, &s, &smp[i] ); }
    for (i = 0; i < 2; i++)
    {
        D3D11_BLEND_DESC b = { 0, 0, {{ i, D3D11_BLEND_SRC_ALPHA, D3D11_BLEND_INV_SRC_ALPHA, D3D11_BLEND_OP_ADD, D3D11_BLEND_ONE, D3D11_BLEND_ZERO, D3D11_BLEND_OP_ADD, 15 }} }; ID3D11Device_CreateBlendState( d, &b, &bs[i] );
        D3D11_DEPTH_STENCIL_DESC s = { TRUE, i ? D3D11_DEPTH_WRITE_MASK_ZERO : D3D11_DEPTH_WRITE_MASK_ALL, D3D11_COMPARISON_LESS_EQUAL }; ID3D11Device_CreateDepthStencilState( d, &s, &ds[i] );
        D3D11_RASTERIZER_DESC r = { D3D11_FILL_SOLID, i ? D3D11_CULL_NONE : D3D11_CULL_BACK, FALSE, 0, 0, 0, TRUE }; ID3D11Device_CreateRasterizerState( d, &r, &rs[i] );
    }
    static float data[64];
#define PUT( buf, n ) { D3D11_MAPPED_SUBRESOURCE m; ID3D11DeviceContext_Map( c, (ID3D11Resource *)buf, 0, D3D11_MAP_WRITE_DISCARD, 0, &m ); memcpy( m.pData, data, n ); ID3D11DeviceContext_Unmap( c, (ID3D11Resource *)buf, 0 ); }
    for (f = -40; f < frames; f++)
    {
        MSG m; float col[4] = { (f & 63) / 63.f, 0, 0, 1 }; int pass; while (PeekMessageA( &m, 0, 0, 0, PM_REMOVE )) DispatchMessageA( &m );
        if (f == 0 && talk) { Sleep( 1500 ); printf( "BEGIN\n" ); fflush( stdout ); Sleep( 500 ); }
        ID3D11DeviceContext_ClearDepthStencilView( c, dsv, D3D11_CLEAR_DEPTH, 1, 0 );
        for (pass = 3; pass >= 0; pass--)
        {
            D3D11_VIEWPORT vp = { 0, 0, 640, 360, 0, 1 }; ID3D11ShaderResourceView *none[3] = {0};
            ID3D11DeviceContext_PSSetShaderResources( c, 0, 3, none ); ID3D11DeviceContext_OMSetRenderTargets( c, 1, &rtv[pass], dsv ); ID3D11DeviceContext_ClearRenderTargetView( c, rtv[pass], col );
            ID3D11DeviceContext_RSSetViewports( c, 1, &vp ); ID3D11DeviceContext_IASetInputLayout( c, il ); ID3D11DeviceContext_IASetPrimitiveTopology( c, D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST );
            data[1] = pass; PUT( cbv, 192 )
            for (i = pass * draws / 4; i < (pass + 1) * draws / 4; i++)
            {
                int mat = i / 5; UINT st = 32, of = 0;
                if (i % 5 == 0 || i == pass * draws / 4)
                {
                    ID3D11ShaderResourceView *v[3] = { srv[mat & 63], srv[(mat * 7 + 3) & 63], pass < 3 ? rsrv[pass + 1] : srv[5] }; ID3D11SamplerState *s[2] = { smp[mat & 1], smp[2 + (mat & 1)] };
                    if (mat % 3 == 0 || i == pass * draws / 4) { ID3D11DeviceContext_VSSetShader( c, vs[(mat / 3) & 7], 0, 0 ); ID3D11DeviceContext_PSSetShader( c, ps[(mat / 6) & 7], 0, 0 ); }
                    ID3D11DeviceContext_PSSetShaderResources( c, 0, 3, v ); ID3D11DeviceContext_PSSetSamplers( c, 0, 2, s );
                    ID3D11DeviceContext_OMSetBlendState( c, bs[(mat & 15) == 0], 0, ~0u ); ID3D11DeviceContext_OMSetDepthStencilState( c, ds[(mat & 15) == 0], 0 ); ID3D11DeviceContext_RSSetState( c, rs[(mat & 3) == 0] );
                    data[2] = mat; PUT( cbm, 128 ) ID3D11DeviceContext_PSSetConstantBuffers( c, 0, 1, &cbm ); ID3D11DeviceContext_VSSetConstantBuffers( c, 0, 1, &cbv ); ID3D11DeviceContext_VSSetConstantBuffers( c, 1, 1, &cbo );
                }
                data[0] = i; PUT( cbo, 128 )
                ID3D11DeviceContext_IASetVertexBuffers( c, 0, 1, &vb[(i / 2) & 15], &st, &of ); ID3D11DeviceContext_IASetIndexBuffer( c, ib[(i / 2) & 7], DXGI_FORMAT_R16_UINT, 0 );
                ID3D11DeviceContext_DrawIndexed( c, 30, (i & 15) * 3, i & 7 );
            }
        }
        ID3D11DeviceContext_OMSetRenderTargets( c, 0, 0, 0 );
        for (i = 0; i < 6; i++) { ID3D11ShaderResourceView *z = 0; ID3D11UnorderedAccessView *zu = 0; PUT( cbc, 16 ) ID3D11DeviceContext_CSSetShader( c, cs, 0, 0 ); ID3D11DeviceContext_CSSetConstantBuffers( c, 0, 1, &cbc ); ID3D11DeviceContext_CSSetShaderResources( c, 0, 1, &rsrv[1 + (i & 1)] ); ID3D11DeviceContext_CSSetUnorderedAccessViews( c, 0, 1, &uav, 0 );
            ID3D11DeviceContext_Dispatch( c, 80, 45, 1 ); ID3D11DeviceContext_CSSetShaderResources( c, 0, 1, &z ); ID3D11DeviceContext_CSSetUnorderedAccessViews( c, 0, 1, &zu, 0 ); }
        IDXGISwapChain_Present( sc, 0, 0 );
    }
    if (talk) { Sleep( 500 ); printf( "END\n" ); fflush( stdout ); Sleep( 2500 ); }
    ExitProcess( 0 );  /* (the instrumented driver writes its counts as the process ends) */
}
