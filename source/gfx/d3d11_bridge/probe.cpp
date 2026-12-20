// The G1-GFX draw expressed solely as Win64 IAT/vtable calls. Hard-coded
// SDK slot numbers make the probe independent of the generator's numbering.
#include "bridge.h"
#include "test_dxbc.h"
#include <d3d11.h>
#include <array>
#include <cstdio>
#include <cstring>
#include <initializer_list>
#include <stdexcept>
#ifdef TEW1_POST_PROBE
#include "post_probe.inc"
#include <android/log.h>
#endif

namespace {
uint64_t ptr(const void *p) { return reinterpret_cast<uint64_t>(p); }
struct Client {
    void *opaque; ProbeFn call;
    uint64_t operator()(int slot,std::initializer_list<uint64_t> args) const {
        return call(opaque,slot,args.begin(),args.size());
    }
    void hr(int slot,std::initializer_list<uint64_t> args) const {
        uint32_t result=(*this)(slot,args);
        if (FAILED(HRESULT(result))) {
            char reason[96];
            snprintf(reason,sizeof reason,"slot=%d HRESULT=%#x",slot,result);
            throw std::runtime_error(reason);
        }
    }
};
void require(bool v,const char *what) {
    if (!v) throw std::runtime_error(what);
}
#ifdef TEW1_POST_PROBE
#include "post_test.inc"
#endif
}

bool gfx_probe(void *opaque,ProbeFn call,bool surface,char *out,size_t n) {
    try {
        Client run{opaque,call};
        D3D_FEATURE_LEVEL req=D3D_FEATURE_LEVEL_11_0,level{};
        DXGI_SWAP_CHAIN_DESC d{};
        d.BufferDesc.Width=640; d.BufferDesc.Height=360;
        d.BufferDesc.Format=DXGI_FORMAT_R8G8B8A8_UNORM;
        d.SampleDesc.Count=1; d.BufferUsage=DXGI_USAGE_RENDER_TARGET_OUTPUT;
        d.BufferCount=2; d.OutputWindow=reinterpret_cast<HWND>(0x10010); d.Windowed=1;
        uint64_t device=0,ctx=0,chain=0,target=0;
        run.hr(-1,{0,1,0,0,ptr(&req),1,7,surface?ptr(&d):0,surface?ptr(&chain):0,
                   ptr(&device),ptr(&level),ptr(&ctx)});
        require(level==req && device && ctx && (!surface || chain),"D3D11CreateDeviceAndSwapChain");
        uint64_t add=run(1,{device}),rel=run(2,{device});
        require(add==rel+1,"AddRef / Release imbalance");
        uint64_t dx=0,adapter=0,factory=0,unknown=0,again=0;
        GUID iid=__uuidof(IDXGIDevice);
        run.hr(0,{device,ptr(&iid),ptr(&dx)});
        iid=__uuidof(IUnknown);
        run.hr(0,{device,ptr(&iid),ptr(&unknown)});
        run.hr(0,{dx,ptr(&iid),ptr(&again)});
        require(unknown && unknown==again,"IUnknown identity");
        run.hr(7,{dx,ptr(&adapter)});
        iid=__uuidof(IDXGIFactory);
        run.hr(6,{adapter,ptr(&iid),ptr(&factory)});
        std::array<uint32_t,80> desc{};
        desc.back()=0xdeadbeef;
        run.hr(8,{adapter,ptr(desc.data())});
        require(desc[0] && desc[64] && desc.back()==0xdeadbeef,"DXGI_ADAPTER_DESC");
        uint64_t enumerated=0;
        run.hr(7,{factory,0,ptr(&enumerated)});
        require(enumerated,"EnumAdapters");
        D3D11_TEXTURE2D_DESC tex{};
        tex.Width=640; tex.Height=360; tex.Format=d.BufferDesc.Format;
        tex.MipLevels=tex.ArraySize=tex.SampleDesc.Count=1;
        tex.BindFlags=D3D11_BIND_RENDER_TARGET;
        if (surface) {
            iid=__uuidof(ID3D11Texture2D);
            run.hr(9,{chain,0,ptr(&iid),ptr(&target)});
        } else run.hr(5,{device,ptr(&tex),0,ptr(&target)});
        uint64_t rtv=0,staging=0;
        run(10,{target,ptr(&tex)});
        require(tex.Width==640 && tex.Height==360,"texture dimensions");
        run.hr(9,{device,target,0,ptr(&rtv)});
        tex.Usage=D3D11_USAGE_STAGING; tex.BindFlags=tex.MiscFlags=0; tex.CPUAccessFlags=D3D11_CPU_ACCESS_READ;
        run.hr(5,{device,ptr(&tex),0,ptr(&staging)});
        const uint8_t blocks[2][16]={{0xe0,7},{0xc0,0x20,0,0,0,0,0,0,0x1f,0xf8}};
        uint64_t srv[2]={};
        tex.Usage=D3D11_USAGE_IMMUTABLE; tex.BindFlags=D3D11_BIND_SHADER_RESOURCE;
        tex.Width=tex.Height=4; tex.CPUAccessFlags=0;
        for (unsigned i=0;i<2;i++) {
            tex.Format=i?DXGI_FORMAT_BC3_UNORM:DXGI_FORMAT_BC1_UNORM;
            D3D11_SUBRESOURCE_DATA initial{blocks[i],8u<<i,8u<<i};
            uint64_t image=0;
            run.hr(5,{device,ptr(&tex),ptr(&initial),ptr(&image)});
            run.hr(7,{device,image,0,ptr(&srv[i])});
            run(2,{image});
        }
        uint64_t sampler=0,vs=0,ps=0,layout=0,buffer=0,raster=0;
        D3D11_SAMPLER_DESC sp{};
        sp.AddressU=sp.AddressV=sp.AddressW=D3D11_TEXTURE_ADDRESS_CLAMP;
        sp.MaxAnisotropy=1; sp.ComparisonFunc=D3D11_COMPARISON_NEVER; sp.MaxLOD=D3D11_FLOAT32_MAX;
        run.hr(23,{device,ptr(&sp),ptr(&sampler)});
        run.hr(12,{device,ptr(vsDXBC),sizeof vsDXBC,0,ptr(&vs)});
        run.hr(15,{device,ptr(psDXBC),sizeof psDXBC,0,ptr(&ps)});
        D3D11_INPUT_ELEMENT_DESC fields[]={
            {"POSITION",0,DXGI_FORMAT_R32G32_FLOAT,0,0,D3D11_INPUT_PER_VERTEX_DATA,0},
            {"TEXCOORD",0,DXGI_FORMAT_R32G32_FLOAT,0,8,D3D11_INPUT_PER_VERTEX_DATA,0}};
        run.hr(11,{device,ptr(fields),2,ptr(vsDXBC),sizeof vsDXBC,ptr(&layout)});
        constexpr float vertices[][4]={
            {-.875f,-.75f,0,1},{-.5f,.75f,.5f,0},{-.125f,-.75f,1,1},
            {.125f,-.75f,0,1},{.5f,.75f,.5f,0},{.875f,-.75f,1,1}};
        D3D11_BUFFER_DESC vb{sizeof vertices,D3D11_USAGE_IMMUTABLE,D3D11_BIND_VERTEX_BUFFER,0,0,0};
        D3D11_SUBRESOURCE_DATA data{vertices,0,0};
        run.hr(3,{device,ptr(&vb),ptr(&data),ptr(&buffer)});
        D3D11_RASTERIZER_DESC rs{};
        rs.FillMode=D3D11_FILL_SOLID; rs.CullMode=D3D11_CULL_NONE; rs.DepthClipEnable=1;
        run.hr(22,{device,ptr(&rs),ptr(&raster)});
        // Repeated creates return the same state, with independent guest
        // ownership. Neither a duplicate Release nor a caller's explicit
        // AddRef may invalidate the original state used by the draw below.
        for (unsigned i=0;i<128;i++) {
            uint64_t duplicate=0;
            run.hr(22,{device,ptr(&rs),ptr(&duplicate)});
            require(duplicate==raster && run(1,{duplicate})==3 &&
                    run(2,{duplicate})==2 && run(2,{duplicate})==1,"shared state lifetime");
        }
        D3D11_VIEWPORT vp{0,0,640,360,0,1};
        unsigned stride=16,offset=0;
        run(17,{ctx,layout}); run(18,{ctx,0,1,ptr(&buffer),ptr(&stride),ptr(&offset)});
        run(24,{ctx,4}); run(11,{ctx,vs,0,0}); run(9,{ctx,ps,0,0});
        run(10,{ctx,0,1,ptr(&sampler)}); run(43,{ctx,raster}); run(44,{ctx,1,ptr(&vp)});
        const float clear[]={12.f/255,24.f/255,64.f/255,1};
        run(33,{ctx,1,ptr(&rtv),0}); run(50,{ctx,rtv,ptr(clear)});
        for (unsigned i=0;i<2;i++) {
            run(8,{ctx,0,1,ptr(&srv[i])}); run(13,{ctx,3,3*i});
        }
        run(33,{ctx,0,0,0}); run(47,{ctx,staging,target});
        if (surface) run.hr(8,{chain,0,0});
        D3D11_MAPPED_SUBRESOURCE m{};
        run.hr(14,{ctx,staging,0,D3D11_MAP_READ,0,ptr(&m)});
        require(m.pData && m.RowPitch>=640*4,"Map");
        unsigned mismatch=0;
        for (int y=0;y<360;y++) for (int x=0;x<640;x++) {
            int center=x<320?160:480;
            bool inside=y>=45 && y<315 && 9*std::abs(2*x+1-2*center)<4*(2*y+1-90);
            uint32_t expected=inside?(x<320?0xff00ff00:0xc0ff00ff):0xff40180c;
            uint32_t actual;
            memcpy(&actual,static_cast<uint8_t*>(m.pData)+y*m.RowPitch+4*x,4);
            if (actual!=expected) mismatch++;
        }
        run(15,{ctx,staging,0}); run(110,{ctx}); run(111,{ctx});
        bool post=true;
#ifdef TEW1_POST_PROBE
        post=post_test(run,device,ctx,vs,layout,raster,sampler);
#endif
        for (uint64_t p:{raster,buffer,layout,ps,vs,sampler,srv[1],srv[0],staging,rtv,
                         target,enumerated,factory,adapter,again,unknown,dx,ctx,chain,device})
            if (p) run(2,{p});
        snprintf(out,n,"surface=%d pixels=230400 mismatches=%u ref=%lu/%lu identity=1 vendor=%#x post=%d",
                 surface,mismatch,add,rel,desc[64],post);
        return !mismatch && post;
    } catch (const std::exception& e) {
        snprintf(out,n,"%s",e.what());
        return false;
    }
}
