/* drawbench9 <frames> <draws> <0: no pause, 1: BEGIN/END with a pause for the reader>: Direct3D 9 draws the way a game of
 * its time makes them (constants, textures, states, shaders, dynamic vertices), to measure the CPU side of the driver. */
#define COBJMACROS
#include <windows.h>
#include <d3d9.h>
#include <stdio.h>
#include <stdlib.h>
typedef struct { void *v; } any;
typedef HRESULT (WINAPI *compile_t)(const void *, SIZE_T, const char *, const void *, void *, const char *, const char *, UINT, UINT, void **, void **);
typedef struct { struct { HRESULT (WINAPI *qi)(void *, void *, void *); ULONG (WINAPI *ar)(void *); ULONG (WINAPI *rl)(void *); void *(WINAPI *ptr)(void *); SIZE_T (WINAPI *size)(void *); } *vt; } blob;
static const char vs_src[] =
"float4x4 wvp : register(c0); float4x4 world : register(c4); float4 lights[8] : register(c8); float4 fog : register(c16);\n"
"struct I { float3 p : POSITION; float3 n : NORMAL; float2 t : TEXCOORD0; }; struct O { float4 p : POSITION; float2 t : TEXCOORD0; float4 c : COLOR0; float3 n : TEXCOORD1; };\n"
"O main(I i) { O o; o.p = mul(float4(i.p,1), wvp); o.n = mul(i.n, (float3x3)world); float4 c = 0; for (int k = 0; k < 4 + VAR; k++) c += saturate(dot(o.n, lights[k].xyz)) * lights[k].w; o.c = c + fog * o.p.z; o.t = i.t * (1 + VAR * 0.5); return o; }\n";
static const char ps_src[] =
"sampler2D a : register(s0); sampler2D b : register(s1); float4 tint : register(c0); float4 par[4] : register(c1);\n"
"float4 main(float2 t : TEXCOORD0, float4 c : COLOR0, float3 n : TEXCOORD1) : COLOR0 { float4 x = tex2D(a, t); float4 y = tex2D(b, t * par[0].xy + par[VAR].zw); clip(x.a - par[1].x); return lerp(x, y, par[2].x) * c * tint + saturate(normalize(n).z) * par[3]; }\n";
static compile_t comp;
static void *build( const char *src, const char *target, int var )
{
    char v[8]; const char *m[4] = { "VAR", v, 0, 0 }; void *b = 0, *e = 0; sprintf( v, "%d", var );
    HRESULT h = comp( src, strlen( src ), "s", m, 0, "main", target, 0, 0, &b, &e );
    if (FAILED(h)) { printf( "compile %s: %lx %s\n", target, h, e ? (char *)((blob *)e)->vt->ptr( e ) : "" ); exit( 1 ); }
    return ((blob *)b)->vt->ptr( b );
}
int main( int argc, char **argv )
{
    int frames = argc > 1 ? atoi( argv[1] ) : 100, draws = argc > 2 ? atoi( argv[2] ) : 2000, talk = argc > 3 ? atoi( argv[3] ) : 0, f, i, k;
    HWND w = CreateWindowA( "static", "x", WS_POPUP | WS_VISIBLE, 0, 0, 640, 360, 0, 0, 0, 0 );
    IDirect3D9 *d3d = Direct3DCreate9( D3D_SDK_VERSION ); IDirect3DDevice9 *d; D3DPRESENT_PARAMETERS pp = {0};
    IDirect3DVertexShader9 *vs[8]; IDirect3DPixelShader9 *ps[8]; IDirect3DTexture9 *tex[64]; IDirect3DVertexBuffer9 *vb[16], *dyn; IDirect3DIndexBuffer9 *ib[8];
    IDirect3DVertexDeclaration9 *decl; HRESULT h;
    static const D3DVERTEXELEMENT9 el[] = { {0,0,D3DDECLTYPE_FLOAT3,0,D3DDECLUSAGE_POSITION,0},{0,12,D3DDECLTYPE_FLOAT3,0,D3DDECLUSAGE_NORMAL,0},{0,24,D3DDECLTYPE_FLOAT2,0,D3DDECLUSAGE_TEXCOORD,0},D3DDECL_END() };
    comp = (compile_t)(void *)GetProcAddress( LoadLibraryA( "d3dcompiler_47.dll" ), "D3DCompile" );
    pp.BackBufferWidth = 640; pp.BackBufferHeight = 360; pp.BackBufferFormat = D3DFMT_X8R8G8B8; pp.BackBufferCount = 2; pp.SwapEffect = D3DSWAPEFFECT_DISCARD; pp.hDeviceWindow = w; pp.Windowed = TRUE;
    pp.EnableAutoDepthStencil = TRUE; pp.AutoDepthStencilFormat = D3DFMT_D24S8; pp.PresentationInterval = D3DPRESENT_INTERVAL_IMMEDIATE;
    h = IDirect3D9_CreateDevice( d3d, 0, D3DDEVTYPE_HAL, w, D3DCREATE_HARDWARE_VERTEXPROCESSING, &pp, &d ); if (FAILED(h)) { printf( "device %lx\n", h ); return 1; }
    for (i = 0; i < 8; i++) { IDirect3DDevice9_CreateVertexShader( d, build( vs_src, "vs_3_0", i % 5 ), &vs[i] ); IDirect3DDevice9_CreatePixelShader( d, build( ps_src, "ps_3_0", i % 4 ), &ps[i] ); }
    for (i = 0; i < 64; i++) IDirect3DDevice9_CreateTexture( d, 64, 64, 0, 0, D3DFMT_A8R8G8B8, D3DPOOL_MANAGED, &tex[i], 0 );
    for (i = 0; i < 16; i++) IDirect3DDevice9_CreateVertexBuffer( d, 65536, D3DUSAGE_WRITEONLY, 0, D3DPOOL_DEFAULT, &vb[i], 0 );
    for (i = 0; i < 8; i++) IDirect3DDevice9_CreateIndexBuffer( d, 65536, D3DUSAGE_WRITEONLY, D3DFMT_INDEX16, D3DPOOL_DEFAULT, &ib[i], 0 );
    IDirect3DDevice9_CreateVertexBuffer( d, 1 << 20, D3DUSAGE_WRITEONLY | D3DUSAGE_DYNAMIC, 0, D3DPOOL_DEFAULT, &dyn, 0 );
    IDirect3DDevice9_CreateVertexDeclaration( d, el, &decl );
    static float con[64][4]; static char junk[4096]; for (i = 0; i < 64; i++) for (k = 0; k < 4; k++) con[i][k] = (i * 7 + k) * 0.01f;
    for (f = -40; f < frames; f++)
    {
        MSG m; unsigned pos = 0; while (PeekMessageA( &m, 0, 0, 0, PM_REMOVE )) DispatchMessageA( &m );
        if (f == 0 && talk) { Sleep( 1500 ); printf( "BEGIN\n" ); fflush( stdout ); Sleep( 500 ); }
        IDirect3DDevice9_BeginScene( d ); IDirect3DDevice9_Clear( d, 0, 0, D3DCLEAR_TARGET | D3DCLEAR_ZBUFFER, f, 1.0f, 0 );
        IDirect3DDevice9_SetVertexDeclaration( d, decl );
        for (i = 0; i < draws; i++)
        {
            int mat = i / 5;   /* a material for five objects */
            if (i % 5 == 0)
            {
                if (mat % 3 == 0) { IDirect3DDevice9_SetVertexShader( d, vs[(mat / 3) & 7] ); IDirect3DDevice9_SetPixelShader( d, ps[(mat / 6) & 7] ); }
                IDirect3DDevice9_SetTexture( d, 0, (IDirect3DBaseTexture9 *)tex[mat & 63] ); IDirect3DDevice9_SetTexture( d, 1, (IDirect3DBaseTexture9 *)tex[(mat * 7 + 3) & 63] );
                IDirect3DDevice9_SetPixelShaderConstantF( d, 0, con[mat & 31], 5 );
                IDirect3DDevice9_SetSamplerState( d, 0, D3DSAMP_MINFILTER, D3DTEXF_LINEAR ); IDirect3DDevice9_SetSamplerState( d, 1, D3DSAMP_ADDRESSU, (mat & 8) ? D3DTADDRESS_CLAMP : D3DTADDRESS_WRAP );
                IDirect3DDevice9_SetRenderState( d, D3DRS_ALPHABLENDENABLE, (mat & 15) == 0 ); IDirect3DDevice9_SetRenderState( d, D3DRS_SRCBLEND, D3DBLEND_SRCALPHA ); IDirect3DDevice9_SetRenderState( d, D3DRS_DESTBLEND, D3DBLEND_INVSRCALPHA );
                IDirect3DDevice9_SetRenderState( d, D3DRS_CULLMODE, (mat & 3) ? D3DCULL_CCW : D3DCULL_NONE ); IDirect3DDevice9_SetRenderState( d, D3DRS_ZWRITEENABLE, (mat & 15) != 0 );
                IDirect3DDevice9_SetVertexShaderConstantF( d, 8, con[mat & 31], 9 );
            }
            con[i & 31][0] = i * 0.5f;
            IDirect3DDevice9_SetVertexShaderConstantF( d, 0, con[i & 31], 8 );
            if (i % 24 == 23)
            {
                void *p; IDirect3DVertexBuffer9_Lock( dyn, pos, 1920, &p, pos ? D3DLOCK_NOOVERWRITE : D3DLOCK_DISCARD ); memcpy( p, junk, 1920 ); IDirect3DVertexBuffer9_Unlock( dyn );
                IDirect3DDevice9_SetStreamSource( d, 0, dyn, pos, 32 ); pos = (pos + 1920) % (1 << 19); IDirect3DDevice9_DrawPrimitive( d, D3DPT_TRIANGLELIST, 0, 20 ); continue;
            }
            IDirect3DDevice9_SetStreamSource( d, 0, vb[(i / 2) & 15], 0, 32 ); IDirect3DDevice9_SetIndices( d, ib[(i / 2) & 7] );
            IDirect3DDevice9_DrawIndexedPrimitive( d, D3DPT_TRIANGLELIST, i & 7, 0, 64, (i & 15) * 3, 30 );
        }
        IDirect3DDevice9_EndScene( d ); IDirect3DDevice9_Present( d, 0, 0, 0, 0 );
    }
    if (talk) { Sleep( 500 ); printf( "END\n" ); fflush( stdout ); Sleep( 2500 ); }
    ExitProcess( 0 );  /* (the instrumented driver writes its counts as the process ends) */
}
