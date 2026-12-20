// One draw, on the frame following F12 only. Read back the original
// bindings from DXVK and record copies on the *same* command list as the
// draw. Mapping on the immediate context is postponed until Present.
struct MaterialAudit {
    int dir=-1;
    unsigned pending=0;
    FILE *out=nullptr;
    ID3D11DeviceContext *reader=nullptr;
    ID3D11Buffer *cb=nullptr;
    ID3D11Texture2D *stage[11]{};
    void closeReport() {
        for (auto& t:stage) if (t) { t->Release(); t=nullptr; }
        if (reader) reader->Release();
        if (cb) cb->Release();
        if (out) fclose(out);
        out=nullptr; reader=nullptr; cb=nullptr; pending=0;
    }
    ~MaterialAudit() { closeReport(); }
    void copy(ID3D11DeviceContext *ctx,uint64_t vs,uint64_t ps,unsigned indices) {
        if (!pending || out || ps!=0x526e979ec5a9dd70ull || vs!=0xdb77e39d1e419614ull ||
            indices!=13836) return;
        char path[96];
        snprintf(path,sizeof path,"bindings-%d-%u.txt",getpid(),pending);
        int fd=openat(dir,path,O_CREAT|O_WRONLY|O_CLOEXEC|O_NOFOLLOW|O_TRUNC,0600);
        if (fd<0) return;
        out=fdopen(fd,"w");
        if (!out) { close(fd); return; }
        fprintf(out,"capture=%u vs=%lx ps=%lx count=%u deferred=%u\n",pending,vs,ps,indices,
                ctx->GetType()==D3D11_DEVICE_CONTEXT_DEFERRED);
        ID3D11Device *dev=nullptr;
        ctx->GetDevice(&dev);
        dev->GetImmediateContext(&reader);
        ID3D11Buffer *buf=nullptr;
        ctx->PSGetConstantBuffers(0,1,&buf);
        if (buf) {
            D3D11_BUFFER_DESC d{};
            buf->GetDesc(&d);
            fprintf(out,"cb0 size=%u usage=%u flags=%u\n",d.ByteWidth,d.Usage,d.BindFlags);
            d.Usage=D3D11_USAGE_STAGING;
            d.BindFlags=d.MiscFlags=d.StructureByteStride=0;
            d.CPUAccessFlags=D3D11_CPU_ACCESS_READ;
            if (d.ByteWidth>=1264 && d.ByteWidth<=65536 && SUCCEEDED(dev->CreateBuffer(&d,nullptr,&cb)))
                ctx->CopyResource(cb,buf);
            buf->Release();
        }
        ID3D11SamplerState *samplers[16]{};
        ctx->PSGetSamplers(0,16,samplers);
        for (unsigned i=0;i<16;i++) if (samplers[i]) {
            D3D11_SAMPLER_DESC d{};
            samplers[i]->GetDesc(&d);
            fprintf(out,"s%u filter=%u addr=%u,%u,%u bias=%g aniso=%u cmp=%u lod=%g,%g\n",i,
                    d.Filter,d.AddressU,d.AddressV,d.AddressW,d.MipLODBias,d.MaxAnisotropy,
                    d.ComparisonFunc,d.MinLOD,d.MaxLOD);
            samplers[i]->Release();
        }
        ID3D11ShaderResourceView *views[11]{};
        ctx->PSGetShaderResources(0,11,views);
        for (unsigned i=0;i<11;i++) {
            if (!views[i]) { fprintf(out,"t%u NULL\n",i); continue; }
            D3D11_SHADER_RESOURCE_VIEW_DESC vd{};
            views[i]->GetDesc(&vd);
            fprintf(out,"t%u view=%u dim=%u first=%u levels=%u",i,vd.Format,vd.ViewDimension,
                    vd.Texture2D.MostDetailedMip,vd.Texture2D.MipLevels);
            if (vd.ViewDimension==D3D11_SRV_DIMENSION_TEXTURE2D) {
                ID3D11Resource *r=nullptr;
                views[i]->GetResource(&r);
                auto src=static_cast<ID3D11Texture2D*>(r);
                D3D11_TEXTURE2D_DESC d{};
                src->GetDesc(&d);
                fprintf(out," size=%ux%u format=%u mips=%u flags=%u",d.Width,d.Height,d.Format,d.MipLevels,d.BindFlags);
                if ((i<=4 || i==10) && d.Width<=2048 && d.Height<=2048 && d.SampleDesc.Count==1) {
                    d.Usage=D3D11_USAGE_STAGING;
                    d.BindFlags=d.MiscFlags=0;
                    d.MipLevels=d.ArraySize=1;
                    d.CPUAccessFlags=D3D11_CPU_ACCESS_READ;
                    if (SUCCEEDED(dev->CreateTexture2D(&d,nullptr,&stage[i])))
                        ctx->CopySubresourceRegion(stage[i],0,0,0,0,src,0,nullptr);
                }
                src->Release();
            }
            fputc('\n',out);
            views[i]->Release();
        }
        dev->Release();
    }
    void finish(const GfxCall& f) {
        D3D11_MAPPED_SUBRESOURCE map{};
        if (out && cb && SUCCEEDED(reader->Map(cb,0,D3D11_MAP_READ,0,&map))) {
            auto data=static_cast<const float*>(map.pData);
            for (unsigned i=0;i<79;i++,data+=4)
                fprintf(out,"c%u %.9g %.9g %.9g %.9g\n",i,data[0],data[1],data[2],data[3]);
            reader->Unmap(cb,0);
        }
        for (unsigned i=0;i<11;i++) if (out && stage[i] &&
                SUCCEEDED(reader->Map(stage[i],0,D3D11_MAP_READ,0,&map))) {
            D3D11_TEXTURE2D_DESC d{};
            stage[i]->GetDesc(&d);
            unsigned fmt=d.Format;
            bool bc=(fmt>=70 && fmt<=84) || (fmt>=94 && fmt<=99);
            unsigned stride=bc?((fmt<=72 || (fmt>=79 && fmt<=81))?8:16):
                (fmt>=9 && fmt<=14)?8:(fmt>=48 && fmt<=59)?2:(fmt>=60 && fmt<=65)?1:4;
            unsigned w=bc?(d.Width+3)/4:d.Width,h=bc?(d.Height+3)/4:d.Height;
            if (w*stride<=map.RowPitch && fmt!=0) {
                uint64_t hash=14695981039346656037ull;
                for (unsigned y=0;y<h;y++) {
                    auto p=static_cast<const uint8_t*>(map.pData)+y*map.RowPitch;
                    for (unsigned x=0;x<w*stride;x++) hash=(hash^p[x])*1099511628211ull;
                }
                fprintf(out,"data t%u pitch=%u hash=%lx\n",i,map.RowPitch,hash);
                for (unsigned y=0;y<8;y++) {
                    auto p=static_cast<const uint8_t*>(map.pData)+(y*h/8)*map.RowPitch;
                    fprintf(out,"grid%u",i);
                    for (unsigned x=0;x<8;x++) {
                        fputc(' ',out);
                        for (unsigned j=0;j<stride;j++) fprintf(out,"%02x",p[(x*w/8)*stride+j]);
                    }
                    fputc('\n',out);
                }
                if (i==10 && fmt==10 && w>506 && h>138) {
                    auto p=reinterpret_cast<const __fp16*>(static_cast<const char*>(map.pData)+138*map.RowPitch)+506*4;
                    fprintf(out,"light xy=506,138 rgba=%g,%g,%g,%g\n",double(p[0]),double(p[1]),double(p[2]),double(p[3]));
                }
            }
            reader->Unmap(stage[i],0);
        }
        closeReport();
        if (f.inspect) { pending=f.captureNumber; dir=f.captureDir; }
    }
} material;
