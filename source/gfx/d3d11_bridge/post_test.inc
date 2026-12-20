// Standalone bridge test. Verify coordinates, dynamic b0 and sampling separately
// with the same input on the immediate and deferred contexts. No guest draw.
bool post_test(Client run,uint64_t dev,uint64_t ctx,uint64_t vs,uint64_t layout,
               uint64_t raster,uint64_t sampler) {
    const unsigned w=160,h=120;
    D3D11_VIEWPORT vp{0,0,w,h,0,1};
    D3D11_TEXTURE2D_DESC tex{};
    tex.Width=w; tex.Height=h; tex.Format=DXGI_FORMAT_R8G8B8A8_UNORM;
    tex.MipLevels=tex.ArraySize=tex.SampleDesc.Count=1;
    tex.BindFlags=D3D11_BIND_RENDER_TARGET;
    uint64_t rt=0,rtv=0,stage=0,input=0,srv=0,vb=0,cb=0,dc=0;
    run.hr(5,{dev,ptr(&tex),0,ptr(&rt)});
    run.hr(9,{dev,rt,0,ptr(&rtv)});
    tex.Usage=D3D11_USAGE_STAGING; tex.BindFlags=0; tex.CPUAccessFlags=D3D11_CPU_ACCESS_READ;
    run.hr(5,{dev,ptr(&tex),0,ptr(&stage)});
    tex.Usage=D3D11_USAGE_IMMUTABLE; tex.BindFlags=D3D11_BIND_SHADER_RESOURCE; tex.CPUAccessFlags=0;
    std::array<uint32_t,w*h> ramp{};
    for (unsigned i=0;i<w*h;i++) ramp[i]=0xff000000u|(i%w)|((i/w)<<8);
    D3D11_SUBRESOURCE_DATA pixels{ramp.data(),w*4,w*h*4};
    run.hr(5,{dev,ptr(&tex),ptr(&pixels),ptr(&input)});
    run.hr(7,{dev,input,0,ptr(&srv)});
    constexpr float vertices[][4]={{-1,1,0,0},{3,1,2,0},{-1,-3,0,2}};
    D3D11_BUFFER_DESC b{sizeof vertices,D3D11_USAGE_IMMUTABLE,D3D11_BIND_VERTEX_BUFFER,0,0,0};
    D3D11_SUBRESOURCE_DATA data{vertices,0,0};
    run.hr(3,{dev,ptr(&b),ptr(&data),ptr(&vb)});
    b={16,D3D11_USAGE_DYNAMIC,D3D11_BIND_CONSTANT_BUFFER,D3D11_CPU_ACCESS_WRITE,0,0};
    run.hr(3,{dev,ptr(&b),0,ptr(&cb)});
    run.hr(27,{dev,0,ptr(&dc)});
    const unsigned char *code[]={post0,post1,post2,post3,post4};
    const unsigned size[]={sizeof post0,sizeof post1,sizeof post2,sizeof post3,sizeof post4};
    uint64_t ps[5]={};
    for (unsigned i=0;i<5;i++) run.hr(15,{dev,ptr(code[i]),size[i],0,ptr(&ps[i])});
    unsigned stride=16,offset=0,bad=0;
    for (uint64_t q:{ctx,dc}) for (unsigned i=0;i<5;i++) {
        const float constants[]={0,0,1.f/w,1.f/h};
        D3D11_MAPPED_SUBRESOURCE map{};
        run.hr(14,{q,cb,0,D3D11_MAP_WRITE_DISCARD,0,ptr(&map)});
        memcpy(map.pData,constants,sizeof constants);
        run(15,{q,cb,0});
        run(17,{q,layout}); run(18,{q,0,1,ptr(&vb),ptr(&stride),ptr(&offset)});
        run(24,{q,4}); run(11,{q,vs,0,0}); run(9,{q,ps[i],0,0});
        run(16,{q,0,1,ptr(&cb)}); run(10,{q,0,1,ptr(&sampler)}); run(8,{q,0,1,ptr(&srv)});
        run(43,{q,raster}); run(44,{q,1,ptr(&vp)}); run(33,{q,1,ptr(&rtv),0});
        const float clear[]={0,0,1,1};
        run(50,{q,rtv,ptr(clear)}); run(13,{q,3,0}); run(33,{q,0,0,0});
        if (q==dc) {
            uint64_t commands=0;
            run.hr(114,{dc,0,ptr(&commands)});
            run(58,{ctx,commands,0}); run(2,{commands});
        }
        run(47,{ctx,stage,rt});
        run.hr(14,{ctx,stage,0,D3D11_MAP_READ,0,ptr(&map)});
        unsigned mismatch=0,center=0;
        for (unsigned y=0;y<h;y++) for (unsigned x=0;x<w;x++) {
            auto p=static_cast<const uint8_t*>(map.pData)+y*map.RowPitch+4*x;
            if (x==w/2 && y==h/2) memcpy(&center,p,4);
            int r=i>=3?int(x):i==1?128:int((x+.5f)*255/w+.5f);
            int g=i>=3?int(y):i==1?128:int((y+.5f)*255/h+.5f);
            int precision=i>=3?0:1;
            mismatch+=std::abs(p[0]-r)>precision || std::abs(p[1]-g)>precision || p[2]!=0 || p[3]!=255;
        }
        run(15,{ctx,stage,0});
        __android_log_print(ANDROID_LOG_INFO,"TEW1_G3_R","POST_PROBE deferred=%u mode=%u center=%08x mismatch=%u",
                            unsigned(q==dc),i,center,mismatch);
        bad+=mismatch;
    }
    run(110,{ctx}); run(111,{ctx});
    for (auto shader:ps) run(2,{shader});
    for (uint64_t p:{dc,cb,vb,srv,input,stage,rtv,rt}) run(2,{p});
    return !bad;
}
