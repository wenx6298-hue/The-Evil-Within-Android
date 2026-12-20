// Included inside Bridge. These counters cover CPU recording between two
// Presents (deferred contexts can record ahead of GPU execution). On F12
// sample the surviving bound targets at the end of the frame. No replays.
struct Target {
    uint64_t view;
    unsigned binds;
};
Target targets[96]{};
unsigned ntargets=0, cmd[12]{};
// Fast readers own their Recording stripe. Only the registry writer folds
// these counts (including retiring contexts) and samples I/O at Present.
void countCut(unsigned slot,const GfxCall& f,CutCounts& c) {
    switch (slot) {
        case 12: case 13: case 20: case 21: case 38: case 39: case 40: ++c.draws; break;
        case 14: c.busy+=uint32_t(f.result)==uint32_t(DXGI_ERROR_WAS_STILL_DRAWING); break;
        case 27: ++c.begin; break;
        case 28: ++c.end; break;
        case 29: {
            if (f.result==S_FALSE) { ++c.pending; break; }
            if (f.result!=S_OK) break;
            ++c.ok;
            // A successful status-only poll has no sample count. Timestamps,
            // event BOOLs and arbitrary counter payloads are not occlusion.
            if (!f.args[2]) break;
            auto *q=tryUnwrap<ID3D11Query>(f.args[1],K_ID3D11Query);
            if (!q) break;
            D3D11_QUERY_DESC d{};
            q->GetDesc(&d);
            unsigned bytes=d.Query==D3D11_QUERY_OCCLUSION?8:
                           d.Query==D3D11_QUERY_OCCLUSION_PREDICATE?4:0;
            if (bytes && uint32_t(f.args[3])>=bytes) {
                uint64_t samples=0;
                memcpy(&samples,reinterpret_cast<void*>(f.args[2]),bytes);
                c.zero+=samples==0;
            }
            break;
        }
        case 30: ++c.pred; break;
    }
}
void presentCut(const GfxCall& f) {
    if (!cut_audit_enabled) return;
    uint64_t now=mono(), dt=cutLast?(now-cutLast)/1000:0;
    cutLast=now;
    uint64_t reads=0,writes=0,rb=0,wb=0,us=0,peak=0,pending=0;
    if (w_cut_io_snapshot) w_cut_io_snapshot(&reads,&writes,&rb,&wb,&us,&peak,&pending);
    if (cutWasLoading && !cutLoading) cutRemaining=600;
    unsigned diff=std::max(cut.draws,cutPrevious)-std::min(cut.draws,cutPrevious);
    if (f.frame && ((!cutLoading && cutRemaining) || 100ull*diff>15ull*cutPrevious || dt>50000))
        __android_log_print(ANDROID_LOG_INFO,"TEW1_G3_R",
            "CUT_AUDIT n=%u dt_us=%lu draws=%u q_beg=%u q_end=%u q_ok=%u q_zero=%u q_false=%u "
            "pred=%u map_busy=%u reads=%lu writes=%lu rb=%lu wb=%lu io_us=%lu io_max_us=%lu io_pending=%lu capture=%u",
            f.frame,dt,cut.draws,cut.begin,cut.end,cut.ok,cut.zero,cut.pending,cut.pred,cut.busy,
            reads,writes,rb,wb,us,peak,pending,f.captureNumber);
    if (f.frame && !cutLoading && cutRemaining) --cutRemaining;
    cutWasLoading=cutLoading;
    cutLoading=false;
    cutPrevious=cut.draws;
    cut={};
}
static void count(unsigned slot,const GfxCall& f,unsigned *cmd) {
    switch (slot) {
        case 7: case 16: ++cmd[0]; break;
        case 12: case 13: ++cmd[1]; break;
        case 14: ++cmd[2]; cmd[3]+=f.result!=0; break;
        case 48: ++cmd[5]; break;
        case 50: ++cmd[6]; break;
        case 53: ++cmd[7]; break;
        case 58: ++cmd[8]; break;
        case 114: ++cmd[9]; cmd[10]+=f.result!=0; break;
    }
}
void observe(unsigned slot,const GfxCall& f) {
    auto a=f.args;
    auto remember=[&](uint64_t key) {
        if (!key) return;
        for (unsigned i=0;i<ntargets;i++)
            if (targets[i].view==key) { ++targets[i].binds; return; }
        if (ntargets<std::size(targets)) targets[ntargets++]={key,1};
    };
    count(slot,f,cmd);
    if (cut_audit_enabled) countCut(slot,f,cut);
    if (slot==33) {
            ++cmd[4];
            if (a[2]) for (unsigned i=0;i<uint32_t(a[1]) && i<8;i++) {
                uint64_t view;
                memcpy(&view,reinterpret_cast<void*>(a[2]+8*i),8);
                remember(view);
            }
            remember(a[3]);
    }
    if (material.pending && !material.out && slot==12 && uint32_t(a[1])==13836) {
        auto *ctx=unwrap<ID3D11DeviceContext>(a[0],K_ID3D11DeviceContext);
        ID3D11PixelShader *ps=nullptr;
        ID3D11VertexShader *vs=nullptr;
        ctx->PSGetShader(&ps,nullptr,nullptr);
        ctx->VSGetShader(&vs,nullptr,nullptr);
        auto hash=[&](void *shader,Kind kind) {
            auto *p=aliasFor(shader,kind);
            return p?p->shader:uint64_t(0);
        };
        material.copy(ctx,hash(vs,K_ID3D11VertexShader),hash(ps,K_ID3D11PixelShader),uint32_t(a[1]));
        if (ps) ps->Release();
        if (vs) vs->Release();
    }
    if (center) center->observe(*this,slot,f);
    if (history.pending) historyDraw(slot,f);
}
void sample(FILE *out,ID3D11Texture2D *source,unsigned i,bool depth) {
    D3D11_TEXTURE2D_DESC d{};
    source->GetDesc(&d);
    fprintf(out,"%u %s %u %ux%u fmt=%u ",i,depth?"DS":"RT",targets[i].binds,d.Width,d.Height,d.Format);
    unsigned bpp=0;
    if (d.Format>=1 && d.Format<=4) bpp=16;
    if (d.Format>=9 && d.Format<=22) bpp=8;
    if (d.Format>=23 && d.Format<=47) bpp=4;
    if (d.Format>=48 && d.Format<=59) bpp=2;
    if (d.Format>=60 && d.Format<=65) bpp=1;
    if (d.Format==87 || d.Format==91) bpp=4;
    if (!bpp || d.SampleDesc.Count!=1 || d.ArraySize!=1 || d.Width>4096 || d.Height>4096) {
        fprintf(out,"unsampled\n"); return;
    }
    ID3D11Device *dev=nullptr;
    ID3D11DeviceContext *ctx=nullptr;
    ID3D11Texture2D *stage=nullptr;
    source->GetDevice(&dev);
    dev->GetImmediateContext(&ctx);
    d.Usage=D3D11_USAGE_STAGING; d.CPUAccessFlags=D3D11_CPU_ACCESS_READ;
    d.BindFlags=0; d.MiscFlags=0; d.MipLevels=1;
    HRESULT hr=dev->CreateTexture2D(&d,nullptr,&stage);
    if (SUCCEEDED(hr)) {
        ctx->CopySubresourceRegion(stage,0,0,0,0,source,0,nullptr);
        D3D11_MAPPED_SUBRESOURCE map{};
        hr=ctx->Map(stage,0,D3D11_MAP_READ,0,&map);
        if (SUCCEEDED(hr)) {
            unsigned changed=0,nonzero=0;
            uint64_t first=0,center=0,hash=14695981039346656037ull;
            for (unsigned y=0;y<36;y++) for (unsigned x=0;x<64;x++) {
                auto ptr=static_cast<const unsigned char*>(map.pData)+
                    (y*d.Height/36)*map.RowPitch+(x*d.Width/64)*bpp;
                uint64_t word=0;
                memcpy(&word,ptr,bpp>8?8:bpp);
                if (!x && !y) first=word;
                if (x==32 && y==18) center=word;
                changed+=word!=first; nonzero+=word!=0;
                hash=(hash^word)*1099511628211ull;
            }
            fprintf(out,"first=%lx center=%lx varied=%u nonzero=%u hash=%lx ",first,center,changed,nonzero,hash);
            if (d.Format==DXGI_FORMAT_R16G16B16A16_FLOAT && d.Width>=900 && d.Height>=300) {
                unsigned nanCount=0,infCount=0,high=0;
                float peak=0;
                unsigned x0=d.Width*(d.Width>=2000?414:396)/1000, y0=d.Height*27/100;
                for (unsigned y=y0-d.Height/16;y<=y0+d.Height/16;++y) {
                    auto row=reinterpret_cast<const __fp16*>(static_cast<const char*>(map.pData)+map.RowPitch*y);
                    for (unsigned x=x0-d.Width/32;x<=x0+d.Width/32;++x) for (unsigned k=0;k<3;k++) {
                        float value=row[x*4+k];
                        if (__builtin_isnan(value)) ++nanCount;
                        else if (__builtin_isinf(value)) ++infCount;
                        else { high+=value>16; peak=std::max(peak,value); }
                    }
                    if (y==y0) fprintf(out,"xy=%u,%u rgb=%g,%g,%g ",x0,y0,
                        double(row[x0*4]),double(row[x0*4+1]),double(row[x0*4+2]));
                }
                fprintf(out,"nan=%u inf=%u gt16=%u peak=%g ",nanCount,infCount,high,double(peak));
            }
            ctx->Unmap(stage,0);
        }
        stage->Release();
    }
    fprintf(out,"hr=%x\n",unsigned(hr));
    ctx->Release(); dev->Release();
}
void finishAudit(GfxCall& f) {
    for (auto r:recorders) merge(*r,&f);
    material.finish(f);
    finishHistory(f);
    if (center_history_enabled) finishCenter(f);
    fastMode=(material.pending || history.pending || center)?FastMode::Exclusive:
             cut_audit_enabled?FastMode::Cut:FastMode::Normal;
    cmd[11]=ntargets;
    memcpy(f.commands,cmd,sizeof cmd);
    if (f.inspect) {
        char path[96];
        snprintf(path,sizeof path,"targets-%d-%u.txt",getpid(),f.captureNumber);
        int fd=openat(f.captureDir,path,O_CREAT|O_WRONLY|O_CLOEXEC|O_NOFOLLOW|O_TRUNC,0600);
        FILE *out=fd>=0?fdopen(fd,"w"):nullptr;
        if (out) {
            for (unsigned i=0;i<ntargets;i++) {
                auto *found=lookup(targets[i].view);
                if (!found) continue;
                auto& proxy=*found;
                bool depth=proxy.kind==K_ID3D11DepthStencilView;
                if (!depth && proxy.kind!=K_ID3D11RenderTargetView) continue;
                ID3D11Resource *rs=nullptr;
                static_cast<ID3D11View*>(proxy.object)->GetResource(&rs);
                if (!rs) continue;
                D3D11_RESOURCE_DIMENSION type;
                rs->GetType(&type);
                if (type==D3D11_RESOURCE_DIMENSION_TEXTURE2D)
                    sample(out,static_cast<ID3D11Texture2D*>(rs),i,depth);
                rs->Release();
            }
            fclose(out);
        } else if (fd>=0) close(fd);
    }
    ntargets=0;
    memset(cmd,0,sizeof cmd);
}
