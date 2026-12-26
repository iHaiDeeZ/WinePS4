/* mixbench11 <frames> <rounds>: what games do besides many small draws, for the driver's profile only (nobody looks at the picture):
 * uploads, copies, mipmaps, multisampled targets and resolves, indirect draws and dispatches, structured buffers, geometry and
 * tessellation shaders, stream output, queries, deferred contexts, dynamic vertices, scissors, readbacks. */
#define COBJMACROS
#define INITGUID
#include <windows.h>
#include <d3d11.h>
#include <stdio.h>
#include <stdlib.h>
typedef HRESULT (WINAPI *compile_t)(const void *, SIZE_T, const char *, const void *, void *, const char *, const char *, UINT, UINT, ID3D10Blob **, ID3D10Blob **);
static const char src[] =
"cbuffer C : register(b0) { float4 k[4]; }; Texture2D t : register(t0); Texture2D u : register(t1); SamplerState s : register(s0); StructuredBuffer<float4> sb : register(t2);\n"
"struct P { float4 p : SV_Position; float2 t : TEXCOORD0; };\n"
"P vs(float3 p : POSITION, float2 t : TEXCOORD0, uint i : SV_InstanceID, uint v : SV_VertexID) { P o; o.p = float4(p * k[0].x + i * 0.01 + v * 0.001, 1); o.t = t + k[1].xy; return o; }\n"
"float4 ps(P i) : SV_Target { return t.Sample(s, i.t) * k[2] + u.SampleLevel(s, i.t, k[3].x) + sb[(uint)i.p.x & 15]; }\n"
"[maxvertexcount(4)] void gs(triangle P i[3], inout TriangleStream<P> o) { P a; for (int n = 0; n < 4; n++) { a = i[n % 3]; a.p.xy += n * k[0].y; o.Append(a); } }\n"
"struct H { float e[3] : SV_TessFactor; float i : SV_InsideTessFactor; }; H hc(InputPatch<P,3> p) { H h; h.e[0] = h.e[1] = h.e[2] = k[0].z + 2; h.i = 2; return h; }\n"
"[domain(\"tri\")] [partitioning(\"integer\")] [outputtopology(\"triangle_cw\")] [outputcontrolpoints(3)] [patchconstantfunc(\"hc\")] P hs(InputPatch<P,3> p, uint i : SV_OutputControlPointID) { return p[i]; }\n"
"[domain(\"tri\")] P ds(H h, float3 b : SV_DomainLocation, const OutputPatch<P,3> p) { P o; o.p = p[0].p * b.x + p[1].p * b.y + p[2].p * b.z; o.t = p[0].t * b.x + p[1].t * b.y; return o; }\n"
"#ifdef CS\n"
"RWStructuredBuffer<float4> rw : register(u0); RWByteAddressBuffer ab : register(u1);\n"
"[numthreads(16,1,1)] void cs(uint3 i : SV_DispatchThreadID, uint j : SV_GroupIndex) { float4 x = rw[(i.x + 1) & 255] * k[0] + t.Load(int3(i.xy & 63, 0)); ab.Store((i.x & 63) * 4, asuint(x.x + x.y) + j); }\n"
"#endif\n";
static compile_t comp;
static ID3D10Blob *build( const char *entry, const char *target )
{
    ID3D10Blob *b = 0, *e = 0; const char *mac[4] = { *entry == 'c' ? "CS" : "GFX", "1", 0, 0 }; HRESULT h = comp( src, strlen( src ), "m", mac, 0, entry, target, 0, 0, &b, &e );
    if (FAILED(h)) { printf( "compile %s: %lx %s\n", entry, h, e ? (char *)ID3D10Blob_GetBufferPointer( e ) : "" ); fflush( stdout ); ExitProcess( 1 ); }
    return b;
}
#define RES(x) ((ID3D11Resource *)(x))
#define CODE(b) ID3D10Blob_GetBufferPointer( b ), ID3D10Blob_GetBufferSize( b )
int main( int argc, char **argv )
{
    int frames = argc > 1 ? atoi( argv[1] ) : 100, rounds = argc > 2 ? atoi( argv[2] ) : 20, f, i, q;
    HWND w = CreateWindowA( "static", "x", WS_POPUP | WS_VISIBLE, 0, 0, 640, 360, 0, 0, 0, 0 );
    ID3D11Device *d; ID3D11DeviceContext *c, *im, *def; IDXGISwapChain *sc; ID3D11Texture2D *bb, *ms, *rt, *tex, *bc, *stage, *depth; D3D_FEATURE_LEVEL fl; DXGI_SWAP_CHAIN_DESC sd = {{0}};
    ID3D11RenderTargetView *rbb, *rms, *rrt; ID3D11DepthStencilView *dsv; ID3D11ShaderResourceView *srt, *stex, *sbc, *ssb; ID3D11UnorderedAccessView *urw, *uab; ID3D11Buffer *cb, *vb, *ib, *dyn, *args, *sb, *ab, *so, *rb; ID3D11SamplerState *smp;
    ID3D11VertexShader *vs; ID3D11PixelShader *ps; ID3D11GeometryShader *gs, *gso; ID3D11HullShader *hs; ID3D11DomainShader *ds; ID3D11ComputeShader *cs; ID3D11InputLayout *il; ID3D11RasterizerState *rs; ID3D11Query *oc, *ts, *ev; ID3D10Blob *b; HRESULT h;
    static const D3D11_INPUT_ELEMENT_DESC el[] = { {"POSITION",0,DXGI_FORMAT_R32G32B32_FLOAT,0,0,0,0},{"TEXCOORD",0,DXGI_FORMAT_R32G32_FLOAT,0,12,0,0} };
    static const D3D11_SO_DECLARATION_ENTRY sod[] = { {0,"SV_Position",0,0,4,0},{0,"TEXCOORD",0,0,2,0} }; static unsigned char pix[256 * 256 * 4]; UINT st = 20, of = 0, sost = 24;
    comp = (compile_t)(void *)GetProcAddress( LoadLibraryA( "d3dcompiler_47.dll" ), "D3DCompile" );
    sd.BufferDesc.Width = 640; sd.BufferDesc.Height = 360; sd.BufferDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM; sd.SampleDesc.Count = 1; sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT; sd.BufferCount = 2; sd.OutputWindow = w; sd.Windowed = TRUE;
    h = D3D11CreateDeviceAndSwapChain( 0, D3D_DRIVER_TYPE_HARDWARE, 0, 0, 0, 0, D3D11_SDK_VERSION, &sd, &sc, &d, &fl, &im ); if (FAILED(h)) { printf( "device %lx\n", h ); return 1; }
    ID3D11Device_CreateDeferredContext( d, 0, &def );
    b = build( "vs", "vs_5_0" ); d->lpVtbl->CreateVertexShader( d, CODE(b), 0, &vs ); d->lpVtbl->CreateInputLayout( d, el, 2, CODE(b), &il );
    b = build( "ps", "ps_5_0" ); d->lpVtbl->CreatePixelShader( d, CODE(b), 0, &ps ); b = build( "hs", "hs_5_0" ); d->lpVtbl->CreateHullShader( d, CODE(b), 0, &hs ); b = build( "ds", "ds_5_0" ); d->lpVtbl->CreateDomainShader( d, CODE(b), 0, &ds );
    b = build( "gs", "gs_5_0" ); d->lpVtbl->CreateGeometryShader( d, CODE(b), 0, &gs ); d->lpVtbl->CreateGeometryShaderWithStreamOutput( d, CODE(b), sod, 2, &sost, 1, D3D11_SO_NO_RASTERIZED_STREAM, 0, &gso );
    b = build( "cs", "cs_5_0" ); d->lpVtbl->CreateComputeShader( d, CODE(b), 0, &cs );
#define TEX( o, W, H, mips, fmt, smpl, use, bind, cpu, misc ) { D3D11_TEXTURE2D_DESC t = { W, H, mips, 1, fmt, {smpl,0}, use, bind, cpu, misc }; h = ID3D11Device_CreateTexture2D( d, &t, 0, &o ); if (FAILED(h)) { printf( "tex " #o " %lx\n", h ); fflush( stdout ); ExitProcess( 1 ); } }
    TEX( ms, 640, 360, 1, DXGI_FORMAT_R8G8B8A8_UNORM, 4, 0, D3D11_BIND_RENDER_TARGET, 0, 0 ) TEX( rt, 640, 360, 0, DXGI_FORMAT_R8G8B8A8_UNORM, 1, 0, D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE, 0, D3D11_RESOURCE_MISC_GENERATE_MIPS )
    TEX( tex, 256, 256, 4, DXGI_FORMAT_R8G8B8A8_UNORM, 1, 0, D3D11_BIND_SHADER_RESOURCE, 0, 0 ) TEX( bc, 256, 256, 1, DXGI_FORMAT_BC1_UNORM, 1, 0, D3D11_BIND_SHADER_RESOURCE, 0, 0 )
    TEX( stage, 640, 360, 1, DXGI_FORMAT_R8G8B8A8_UNORM, 1, D3D11_USAGE_STAGING, 0, D3D11_CPU_ACCESS_READ, 0 ) TEX( depth, 640, 360, 1, DXGI_FORMAT_D24_UNORM_S8_UINT, 4, 0, D3D11_BIND_DEPTH_STENCIL, 0, 0 )
    IDXGISwapChain_GetBuffer( sc, 0, &IID_ID3D11Texture2D, (void **)&bb ); ID3D11Device_CreateRenderTargetView( d, RES(bb), 0, &rbb ); ID3D11Device_CreateRenderTargetView( d, RES(ms), 0, &rms ); ID3D11Device_CreateDepthStencilView( d, RES(depth), 0, &dsv );
    { D3D11_RENDER_TARGET_VIEW_DESC r = { DXGI_FORMAT_R8G8B8A8_UNORM, D3D11_RTV_DIMENSION_TEXTURE2D }; ID3D11Device_CreateRenderTargetView( d, RES(rt), &r, &rrt ); }
    ID3D11Device_CreateShaderResourceView( d, RES(rt), 0, &srt ); ID3D11Device_CreateShaderResourceView( d, RES(tex), 0, &stex ); ID3D11Device_CreateShaderResourceView( d, RES(bc), 0, &sbc );
#define BUF( o, size, use, bind, cpu, misc, stride ) { D3D11_BUFFER_DESC t = { size, use, bind, cpu, misc, stride }; h = ID3D11Device_CreateBuffer( d, &t, 0, &o ); if (FAILED(h)) { printf( "buf " #o " %lx\n", h ); fflush( stdout ); ExitProcess( 1 ); } }
    BUF( cb, 64, 0, D3D11_BIND_CONSTANT_BUFFER, 0, 0, 0 ) BUF( vb, 65536, 0, D3D11_BIND_VERTEX_BUFFER, 0, 0, 0 ) BUF( ib, 65536, 0, D3D11_BIND_INDEX_BUFFER, 0, 0, 0 ) BUF( dyn, 1 << 20, D3D11_USAGE_DYNAMIC, D3D11_BIND_VERTEX_BUFFER, D3D11_CPU_ACCESS_WRITE, 0, 0 )
    BUF( args, 256, 0, 0, 0, D3D11_RESOURCE_MISC_DRAWINDIRECT_ARGS, 0 ) BUF( sb, 4096, 0, D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS, 0, D3D11_RESOURCE_MISC_BUFFER_STRUCTURED, 16 )
    BUF( ab, 256, 0, D3D11_BIND_UNORDERED_ACCESS, 0, D3D11_RESOURCE_MISC_BUFFER_ALLOW_RAW_VIEWS, 0 ) BUF( so, 1 << 20, 0, D3D11_BIND_STREAM_OUTPUT | D3D11_BIND_VERTEX_BUFFER, 0, 0, 0 ) BUF( rb, 4096, D3D11_USAGE_STAGING, 0, D3D11_CPU_ACCESS_READ, 0, 0 )
    ID3D11Device_CreateShaderResourceView( d, RES(sb), 0, &ssb ); ID3D11Device_CreateUnorderedAccessView( d, RES(sb), 0, &urw );
    { D3D11_UNORDERED_ACCESS_VIEW_DESC u = { DXGI_FORMAT_R32_TYPELESS, D3D11_UAV_DIMENSION_BUFFER }; u.Buffer.NumElements = 64; u.Buffer.Flags = D3D11_BUFFER_UAV_FLAG_RAW; ID3D11Device_CreateUnorderedAccessView( d, RES(ab), &u, &uab ); }
    { D3D11_SAMPLER_DESC s = { D3D11_FILTER_ANISOTROPIC, 1, 1, 1, 0, 8, D3D11_COMPARISON_NEVER, {0}, 0, 100 }; ID3D11Device_CreateSamplerState( d, &s, &smp ); }
    { D3D11_RASTERIZER_DESC r = { D3D11_FILL_SOLID, D3D11_CULL_NONE, FALSE, 0, 0, 0, TRUE, TRUE, TRUE }; ID3D11Device_CreateRasterizerState( d, &r, &rs ); }
    { D3D11_QUERY_DESC k = { D3D11_QUERY_OCCLUSION }; ID3D11Device_CreateQuery( d, &k, &oc ); k.Query = D3D11_QUERY_TIMESTAMP; ID3D11Device_CreateQuery( d, &k, &ts ); k.Query = D3D11_QUERY_EVENT; ID3D11Device_CreateQuery( d, &k, &ev ); }
    { UINT a[13] = { 3, 2, 0, 0, 30, 1, 0, 0, 0, 4, 1, 1, 0 }; ID3D11DeviceContext_UpdateSubresource( im, RES(args), 0, 0, a, 0, 0 ); (void)a; }
    for (f = 0; f < frames; f++)
    {
        MSG m; float col[4] = { 0, 0, (f & 63) / 63.f, 1 }; ID3D11CommandList *cl = 0; while (PeekMessageA( &m, 0, 0, 0, PM_REMOVE )) DispatchMessageA( &m );
        for (q = 0; q < rounds; q++)
        {
            D3D11_VIEWPORT vp = { 0, 0, 640, 360, 0, 1 }; D3D11_BOX box = { 0, 0, 0, 64, 64, 1 }; D3D11_RECT sr = { q, q, 640 - q, 360 }; ID3D11ShaderResourceView *v[3] = { stex, q & 1 ? srt : sbc, ssb }, *none[3] = {0}; ID3D11UnorderedAccessView *u[2] = { urw, uab }, *nu[2] = {0}; UINT z4[4] = {0}, so0 = 0;
            const int deferred = q % 4 == 3; D3D11_MAPPED_SUBRESOURCE mp; ID3D11Buffer *nb = 0; c = deferred ? def : im;
            memset( pix + q * 64, f, 4096 ); ID3D11DeviceContext_UpdateSubresource( c, RES(tex), q & 3, 0, pix, 1024, 0 ); if (!(q & 3)) ID3D11DeviceContext_UpdateSubresource( c, RES(bc), 0, 0, pix, 512, 0 );
            ID3D11DeviceContext_CopySubresourceRegion( c, RES(tex), 0, 32, 32, 0, RES(rt), 0, &box );
            ID3D11DeviceContext_UpdateSubresource( c, RES(cb), 0, 0, pix, 0, 0 );
            /* compute */
            ID3D11DeviceContext_CSSetShader( c, cs, 0, 0 ); ID3D11DeviceContext_CSSetConstantBuffers( c, 0, 1, &cb ); ID3D11DeviceContext_CSSetShaderResources( c, 0, 1, v ); ID3D11DeviceContext_ClearUnorderedAccessViewUint( c, uab, z4 ); ID3D11DeviceContext_CSSetUnorderedAccessViews( c, 0, 2, u, 0 );
            ID3D11DeviceContext_Dispatch( c, 4, 1, 1 ); ID3D11DeviceContext_DispatchIndirect( c, args, 36 ); ID3D11DeviceContext_CSSetUnorderedAccessViews( c, 0, 2, nu, 0 ); ID3D11DeviceContext_CSSetShaderResources( c, 0, 3, none );
            /* a multisampled target, resolved, with mipmaps after */
            ID3D11DeviceContext_OMSetRenderTargets( c, 1, &rms, dsv ); ID3D11DeviceContext_ClearRenderTargetView( c, rms, col ); ID3D11DeviceContext_ClearDepthStencilView( c, dsv, 3, 1, 0 ); ID3D11DeviceContext_RSSetViewports( c, 1, &vp ); ID3D11DeviceContext_RSSetScissorRects( c, 1, &sr ); ID3D11DeviceContext_RSSetState( c, rs );
            ID3D11DeviceContext_IASetInputLayout( c, il ); ID3D11DeviceContext_IASetVertexBuffers( c, 0, 1, &vb, &st, &of ); ID3D11DeviceContext_IASetIndexBuffer( c, ib, q & 1 ? DXGI_FORMAT_R16_UINT : DXGI_FORMAT_R32_UINT, 0 ); ID3D11DeviceContext_IASetPrimitiveTopology( c, D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST );
            ID3D11DeviceContext_VSSetShader( c, vs, 0, 0 ); ID3D11DeviceContext_PSSetShader( c, ps, 0, 0 ); ID3D11DeviceContext_VSSetConstantBuffers( c, 0, 1, &cb ); ID3D11DeviceContext_PSSetConstantBuffers( c, 0, 1, &cb ); ID3D11DeviceContext_PSSetSamplers( c, 0, 1, &smp ); v[1] = sbc; ID3D11DeviceContext_PSSetShaderResources( c, 0, 3, v );
            if (!deferred) ID3D11DeviceContext_Begin( c, (ID3D11Asynchronous *)oc );
            ID3D11DeviceContext_DrawInstancedIndirect( c, args, 0 ); ID3D11DeviceContext_DrawIndexedInstancedIndirect( c, args, 16 ); ID3D11DeviceContext_DrawIndexedInstanced( c, 30, 3, 0, 0, 1 ); ID3D11DeviceContext_DrawInstanced( c, 12, 2, 3, 0 );
            for (i = 0; i < 8; i++)
            {
                sr.left = i * 9; ID3D11DeviceContext_RSSetScissorRects( c, 1, &sr );
                if (SUCCEEDED(ID3D11DeviceContext_Map( c, RES(dyn), 0, i || deferred == 0 ? (q | i ? D3D11_MAP_WRITE_NO_OVERWRITE : D3D11_MAP_WRITE_DISCARD) : D3D11_MAP_WRITE_DISCARD, 0, &mp ))) { memset( (char *)mp.pData + i * 2400, i, 2400 ); ID3D11DeviceContext_Unmap( c, RES(dyn), 0 ); }
                ID3D11DeviceContext_IASetVertexBuffers( c, 0, 1, &dyn, &st, &of ); ID3D11DeviceContext_Draw( c, 120, i * 120 );
            }
            if (!deferred) ID3D11DeviceContext_End( c, (ID3D11Asynchronous *)oc );
            ID3D11DeviceContext_GSSetConstantBuffers( c, 0, 1, &cb ); ID3D11DeviceContext_GSSetShader( c, gs, 0, 0 ); ID3D11DeviceContext_Draw( c, 30, 0 );
            ID3D11DeviceContext_GSSetShader( c, gso, 0, 0 ); ID3D11DeviceContext_SOSetTargets( c, 1, &so, &so0 ); ID3D11DeviceContext_Draw( c, 30, 0 ); ID3D11DeviceContext_SOSetTargets( c, 1, &nb, &so0 ); ID3D11DeviceContext_GSSetShader( c, 0, 0, 0 );
            ID3D11DeviceContext_HSSetShader( c, hs, 0, 0 ); ID3D11DeviceContext_DSSetShader( c, ds, 0, 0 ); ID3D11DeviceContext_HSSetConstantBuffers( c, 0, 1, &cb ); ID3D11DeviceContext_IASetPrimitiveTopology( c, D3D11_PRIMITIVE_TOPOLOGY_3_CONTROL_POINT_PATCHLIST ); ID3D11DeviceContext_Draw( c, 30, 0 );
            ID3D11DeviceContext_HSSetShader( c, 0, 0, 0 ); ID3D11DeviceContext_DSSetShader( c, 0, 0, 0 );
            ID3D11DeviceContext_ResolveSubresource( c, RES(rt), 0, RES(ms), 0, DXGI_FORMAT_R8G8B8A8_UNORM ); ID3D11DeviceContext_GenerateMips( c, srt );
            if (deferred) { ID3D11DeviceContext_FinishCommandList( def, FALSE, &cl ); if (cl) { ID3D11DeviceContext_ExecuteCommandList( im, cl, FALSE ); ID3D11CommandList_Release( cl ); cl = 0; } }
        }
        ID3D11DeviceContext_CopyResource( im, RES(bb), RES(bb) ); ID3D11DeviceContext_CopySubresourceRegion( im, RES(bb), 0, 0, 0, 0, RES(rt), 0, 0 ); ID3D11DeviceContext_End( im, (ID3D11Asynchronous *)ts ); ID3D11DeviceContext_End( im, (ID3D11Asynchronous *)ev );
        if (!(f & 7))
        {
            D3D11_MAPPED_SUBRESOURCE mp; ID3D11DeviceContext_CopySubresourceRegion( im, RES(stage), 0, 0, 0, 0, RES(rt), 0, 0 ); ID3D11DeviceContext_CopyResource( im, RES(rb), RES(sb) );
            if (SUCCEEDED(ID3D11DeviceContext_Map( im, RES(stage), 0, D3D11_MAP_READ, 0, &mp ))) ID3D11DeviceContext_Unmap( im, RES(stage), 0 );
            if (SUCCEEDED(ID3D11DeviceContext_Map( im, RES(rb), 0, D3D11_MAP_READ, 0, &mp ))) ID3D11DeviceContext_Unmap( im, RES(rb), 0 );
        }
        IDXGISwapChain_Present( sc, 0, 0 );
    }
    printf( "mix done\n" ); fflush( stdout );
    ExitProcess( 0 );  /* (the instrumented driver writes its counts as the process ends) */
}
