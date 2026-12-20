// Legacy TEW1_PROFILE one-frame F12 history. Observe the first bound half-float colour
// target after each draw. No shader, render state or draw is replaced.
// Rows follow CPU recording order, which can differ from execution order
// across deferred contexts. Compare changes within one list and one RT.
struct DrawState {
    uint64_t rt=0, ps=0, vs=0, blend=0, srv=0;
    unsigned list=0;
};
Proxy *shaderProxy(uint64_t key) {
    return lookup(key);
}
struct PixelRow {
    DrawState state;
    uint64_t ctx;
    unsigned slot, count, x, y, number;
};
struct History {
    ID3D11Texture2D *stage=nullptr;
    ID3D11DeviceContext *reader=nullptr;
    std::unordered_map<uint64_t,DrawState> contexts;
    std::vector<PixelRow> rows;
    unsigned pending=0;
    int dir=-1;
    void reset() {
        if (stage) stage->Release();
        if (reader) reader->Release();
        reader=nullptr;
        stage=nullptr;
        contexts.clear();
        rows.clear();
        pending=0;
    }
    ~History() { reset(); }
} history;
void historyDraw(unsigned slot,const GfxCall& f) {
    auto a=f.args;
    DrawState& state=history.contexts[a[0]];
    switch (slot) {
        case 8:
            if (uint32_t(a[1])==0 && a[2] && a[3])
                memcpy(&state.srv,reinterpret_cast<void*>(a[3]),8);
            return;
        case 9: state.ps=a[1]; return;
        case 11: state.vs=a[1]; return;
        case 33:
            state.rt=0;
            if (uint32_t(a[1]) && a[2]) memcpy(&state.rt,reinterpret_cast<void*>(a[2]),8);
            return;
        case 35: state.blend=a[1]; return;
        case 110: case 114: {
            unsigned next=state.list+1;
            state={};
            state.list=next;
            return;
        }
        case 12: case 13: break;
        default: return;
    }
    if (!state.rt || history.rows.size()>=4096) return;
    auto *target=lookup(state.rt);
    if (!target || target->kind!=K_ID3D11RenderTargetView) return;
    auto *view=static_cast<ID3D11RenderTargetView*>(target->object);
    D3D11_RENDER_TARGET_VIEW_DESC vd{};
    view->GetDesc(&vd);
    if (vd.Format!=DXGI_FORMAT_R16G16B16A16_FLOAT ||
        vd.ViewDimension!=D3D11_RTV_DIMENSION_TEXTURE2D || vd.Texture2D.MipSlice) return;
    ID3D11Resource *rs=nullptr;
    view->GetResource(&rs);
    if (!rs) return;
    auto *src=static_cast<ID3D11Texture2D*>(rs);
    D3D11_TEXTURE2D_DESC d{};
    src->GetDesc(&d);
    if (d.Width>=900 && d.Height>=300 && d.SampleDesc.Count==1) {
        if (!history.stage) {
            ID3D11Device *dev=nullptr;
            src->GetDevice(&dev);
            D3D11_TEXTURE2D_DESC sd{};
            sd.Width=4096; sd.Height=1; sd.MipLevels=sd.ArraySize=sd.SampleDesc.Count=1;
            sd.Format=vd.Format; sd.Usage=D3D11_USAGE_STAGING; sd.CPUAccessFlags=D3D11_CPU_ACCESS_READ;
            if (SUCCEEDED(dev->CreateTexture2D(&sd,nullptr,&history.stage)))
                dev->GetImmediateContext(&history.reader);
            dev->Release();
        }
        if (history.stage) {
            unsigned x=d.Width*(d.Width>=2000?414:396)/1000, y=d.Height*27/100;
            D3D11_BOX box{x,y,0,x+1,y+1,1};
            auto *ctx=unwrap<ID3D11DeviceContext>(a[0],K_ID3D11DeviceContext);
            ctx->CopySubresourceRegion(history.stage,0,UINT(history.rows.size()),0,0,src,0,&box);
            history.rows.push_back({state,a[0],slot,uint32_t(a[1]),x,y,cmd[1]});
        }
    }
    rs->Release();
}
void finishHistory(GfxCall& f) {
    if (history.pending) {
        char path[96];
        snprintf(path,sizeof path,"pixels-%d-%u.txt",getpid(),history.pending);
        int fd=openat(history.dir,path,O_CREAT|O_WRONLY|O_CLOEXEC|O_NOFOLLOW|O_TRUNC,0600);
        FILE *out=fd>=0?fdopen(fd,"w"):nullptr;
        if (out) {
            D3D11_MAPPED_SUBRESOURCE map{};
            HRESULT hr=history.reader?history.reader->Map(history.stage,0,D3D11_MAP_READ,0,&map):E_FAIL;
            fprintf(out,"capture=%u observed=%u samples=%zu hr=%x\n",history.pending,f.frame,history.rows.size(),unsigned(hr));
            if (SUCCEEDED(hr)) {
                unsigned i=0;
                for (const auto& row:history.rows) {
                    auto hash=[&](uint64_t key) {
                        auto *proxy=lookup(key);
                        return proxy?proxy->shader:uint64_t(0);
                    };
                    auto& s=row.state;
                    const auto *p=static_cast<const __fp16*>(map.pData)+4*i++;
                    fprintf(out,"draw=%u ctx=%lx list=%u rt=%lx vs=%lx ps=%lx srv0=%lx blend=%lx slot=%u count=%u xy=%u,%u rgba=%g,%g,%g,%g\n",
                            row.number,row.ctx,s.list,s.rt,hash(s.vs),hash(s.ps),s.srv,s.blend,row.slot,row.count,
                            row.x,row.y,double(p[0]),double(p[1]),double(p[2]),double(p[3]));
                }
                history.reader->Unmap(history.stage,0);
            }
            fclose(out);
        } else if (fd>=0) close(fd);
        history.reset();
    }
    if (f.inspect && f.profile) {
        history.pending=f.captureNumber;
        history.dir=f.captureDir;
    }
}

// TEW1_CENTER_HISTORY. All state below lives for one observed frame and is
// accessed exclusively under the bridge writer lock. Query the native state
// at the draw, including inherited bindings and transient blend state.
struct CenterHistory {
    static constexpr unsigned limit=8192, columns=64, width=12, rows=3;
    static constexpr unsigned formats[]={2,10,24,26,28};
    static constexpr unsigned xAt(unsigned i) { return i%columns*width; }
    static constexpr unsigned yAt(unsigned i) { return i/columns*rows; }
    struct Atlas {
        Owned<ID3D11Texture2D> draft, final;
        D3D11_MAPPED_SUBRESOURCE map{};
        bool used=false;
    } atlases[std::size(formats)];
    struct Sample {
        uint64_t ctx=0,list=0,vs=0,ps=0,rip=0;
        unsigned slot=0,count=0,instances=0,srv=0,rt=0,sub=0,mrt=0,fmt=0,w=0,h=0;
        D3D11_VIEWPORT vp{};
        D3D11_RENDER_TARGET_BLEND_DESC blend{};
        unsigned x=0,y[rows]{},particle=0;
        bool sampled=false,executed=false;
    };
    struct Particle {
        unsigned cb[2]{},bytes[2]{};
        struct Binding { unsigned stage,slot,id; };
        std::vector<Binding> bindings;
    };
    struct Metric {
        double luma[width]{},center=NAN,flank=NAN,delta=NAN;
    };
    struct Execution {
        unsigned index=0,exec_seq=0,previous=0,affected=0,nans=0;
        Metric row[rows];
        double peak=0;
        bool valid=false;
    };
    struct Grid {
        ID3D11Texture2D *src;
        unsigned id,sub,fmt;
    };
    const unsigned frame;
    const int dir;
    Owned<ID3D11Device> dev;
    Owned<ID3D11DeviceContext> reader;
    Owned<ID3D11Buffer> cbDraft,cbFinal;
    std::unordered_map<ID3D11Resource*,unsigned> ids;
    std::unordered_map<ID3D11Resource*,unsigned> viewFormats;
    std::unordered_map<uint64_t,std::vector<unsigned>> deferred,lists;
    std::vector<Sample> records;
    std::vector<Particle> particles;
    std::vector<Execution> order;
    std::vector<Grid> grids;
    unsigned overflow=0,missingLists=0,unsupported=0,failed=0,missingSite=0;

    CenterHistory(IDXGISwapChain *chain,unsigned n,int directory):frame(n),dir(directory) {
        if (FAILED(chain->GetDevice(__uuidof(ID3D11Device),reinterpret_cast<void**>(&dev.p)))) return;
        dev.p->GetImmediateContext(&reader.p);
        records.reserve(limit);
        order.reserve(limit);
        for (unsigned i=0;i<std::size(formats);i++) {
            auto& a=atlases[i];
            staging(a.draft,formats[i],columns*width,limit/columns*rows);
            staging(a.final,formats[i],columns*width,limit/columns*rows);
        }
    }
    ~CenterHistory() {
        for (auto& entry:ids) entry.first->Release();
    }
    void staging(Owned<ID3D11Texture2D>& dest,unsigned fmt,unsigned w,unsigned h) {
        D3D11_TEXTURE2D_DESC d{};
        d.Width=w; d.Height=h; d.MipLevels=d.ArraySize=d.SampleDesc.Count=1;
        d.Format=DXGI_FORMAT(fmt); d.Usage=D3D11_USAGE_STAGING; d.CPUAccessFlags=D3D11_CPU_ACCESS_READ;
        if (FAILED(dev.p->CreateTexture2D(&d,nullptr,&dest.p))) ++failed;
    }
    Atlas *atlas(unsigned fmt) {
        for (unsigned i=0;i<std::size(formats);i++) if (formats[i]==fmt) return &atlases[i];
        return nullptr;
    }
    unsigned resource(ID3D11Resource *r) {
        if (!r) return 0;
        auto inserted=ids.emplace(r,unsigned(ids.size()+1));
        if (inserted.second) r->AddRef(); // One stable ID across RTV/SRV aliases and proxy retirement.
        return inserted.first->second;
    }
    unsigned srvId(ID3D11ShaderResourceView *view) {
        if (!view) return 0;
        Owned<ID3D11Resource> r;
        view->GetResource(&r.p);
        return resource(r.p);
    }
    static bool particleShader(uint64_t hash) {
        switch (hash) {
            case 0x4bcbb5e2176a87a3ull: case 0xca6aa555523ddf92ull:
            case 0xd0436d976f51b73bull: case 0x56c608fb5ebf01f7ull:
            case 0x5401311191961dc4ull: case 0x7db26712a0575f76ull: return true;
            default: return false;
        }
    }
    void particleBindings(ID3D11DeviceContext *ctx,bool def,Sample& s) {
        if (particles.size()>=limit) { ++overflow; return; }
        if (particles.empty()) {
            D3D11_BUFFER_DESC d{};
            d.ByteWidth=limit*512; d.Usage=D3D11_USAGE_STAGING; d.CPUAccessFlags=D3D11_CPU_ACCESS_READ;
            if (FAILED(dev.p->CreateBuffer(&d,nullptr,&cbDraft.p)) ||
                FAILED(dev.p->CreateBuffer(&d,nullptr,&cbFinal.p))) ++failed;
        }
        particles.emplace_back();
        Particle& p=particles.back();
        s.particle=unsigned(particles.size());
        auto *dest=def?cbDraft.p:cbFinal.p;
        for (unsigned stage=0;stage<2;stage++) {
            ID3D11ShaderResourceView *views[128]{};
            Owned<ID3D11Buffer> cb;
            if (stage) {
                ctx->PSGetShaderResources(0,128,views);
                ctx->PSGetConstantBuffers(0,1,&cb.p);
            } else {
                ctx->VSGetShaderResources(0,128,views);
                ctx->VSGetConstantBuffers(0,1,&cb.p);
            }
            for (unsigned i=0;i<128;i++) if (views[i]) {
                p.bindings.push_back({stage,i,srvId(views[i])});
                views[i]->Release();
            }
            if (!cb.p) continue;
            p.cb[stage]=resource(cb.p);
            D3D11_BUFFER_DESC desc{};
            cb.p->GetDesc(&desc);
            unsigned n=std::min<unsigned>(256,desc.ByteWidth);
            if (!n || !dest || !cbFinal.p) continue;
            p.bytes[stage]=n;
            D3D11_BOX box{0,0,0,n,1,1};
            unsigned base=def?unsigned(records.size()):unsigned(order.size());
            if (base<limit)
                ctx->CopySubresourceRegion(dest,0,base*512+stage*256,0,0,cb.p,0,&box);
        }
    }
    // The game can replay lists. Freeze the draft tiles immediately after
    // EACH Execute, before another execution can overwrite those locations.
    // Unsubmitted lists never contribute a sample or a baseline.
    void execute(ID3D11DeviceContext *ctx,unsigned index) {
        if (order.size()>=limit) { ++overflow; return; }
        auto& s=records[index];
        unsigned dst=unsigned(order.size());
        if (s.list && s.sampled) {
            auto& a=*atlas(s.fmt);
            unsigned x=xAt(index),y=yAt(index);
            D3D11_BOX box{x,y,0,x+width,y+rows,1};
            ctx->CopySubresourceRegion(a.final.p,0,xAt(dst),yAt(dst),0,a.draft.p,0,&box);
        }
        if (s.list && s.particle && cbDraft.p && cbFinal.p) {
            D3D11_BOX box{index*512,0,0,index*512+512,1,1};
            ctx->CopySubresourceRegion(cbFinal.p,0,dst*512,0,0,cbDraft.p,0,&box);
        }
        s.executed=true;
        order.emplace_back();
        order.back().index=index;
        order.back().exec_seq=dst+1;
    }
    void record(ID3D11DeviceContext *ctx,bool def,Sample s,ID3D11Texture2D *src) {
        if (records.size()>=limit || (!def && order.size()>=limit)) { ++overflow; return; }
        unsigned index=unsigned(records.size()),tile=def?index:unsigned(order.size());
        auto *a=atlas(s.fmt);
        if (src && a && a->draft.p && a->final.p && s.w>=320 && s.h>=128) {
            auto& v=s.vp;
            if (v.Width<=0 || v.Height<=0) v={0,0,float(s.w),float(s.h),0,1};
            float cx=std::floor(v.TopLeftX+v.Width*.5f);
            bool valid=cx>=6 && cx+6<=s.w;
            for (unsigned j=0;j<rows;j++) {
                float y=std::floor(v.TopLeftY+v.Height*((j+1)*.25f));
                if (y>=0 && y<s.h) s.y[j]=unsigned(y);
                else valid=false;
            }
            if (valid) {
                s.x=unsigned(cx)-6;
                a->used=s.sampled=true;
                for (unsigned j=0;j<rows;j++) {
                    D3D11_BOX box{s.x,s.y[j],0,s.x+width,s.y[j]+1,1};
                    ctx->CopySubresourceRegion(def?a->draft.p:a->final.p,0,xAt(tile),yAt(tile)+j,0,
                                               src,s.sub,&box);
                }
            } else ++unsupported;
        }
        if (!s.sampled && !s.particle) return;
        records.push_back(s);
        if (def) deferred[s.ctx].push_back(index);
        else execute(ctx,index);
    }
    static bool texture(ID3D11Resource *r) {
        D3D11_RESOURCE_DIMENSION dim{};
        if (r) r->GetType(&dim);
        return dim==D3D11_RESOURCE_DIMENSION_TEXTURE2D;
    }
    void target(ID3D11DeviceContext *ctx,bool def,Sample s,ID3D11Resource *r,
                unsigned fmt,unsigned sub,bool bindOnly=false) {
        if (!texture(r)) return;
        auto *src=static_cast<ID3D11Texture2D*>(r);
        D3D11_TEXTURE2D_DESC d{};
        src->GetDesc(&d);
        if (!d.MipLevels || sub>=d.MipLevels*d.ArraySize) return;
        unsigned mip=sub%d.MipLevels;
        s.w=std::max(1u,d.Width>>mip); s.h=std::max(1u,d.Height>>mip);
        s.fmt=fmt?fmt:unsigned(d.Format);
        // Resource copies have no view format. Use a witnessed typed view
        // for typeless storage instead of guessing how to decode its bits.
        if (fmt && fmt!=unsigned(d.Format) && atlas(fmt)) {
            resource(r);
            viewFormats[r]=fmt;
        } else if (!fmt) {
            auto known=viewFormats.find(r);
            if (known!=viewFormats.end()) s.fmt=known->second;
        }
        s.sub=sub;
        if (s.w==384 && s.h==256 && d.SampleDesc.Count==1 && (d.BindFlags&D3D11_BIND_RENDER_TARGET)) {
            unsigned id=resource(r);
            auto grid=std::find_if(grids.begin(),grids.end(),[&](const Grid& g){return g.id==id && g.sub==sub;});
            if (grid==grids.end()) grids.push_back({src,id,sub,s.fmt});
            else if (fmt) grid->fmt=fmt;
        }
        if (bindOnly) return;
        if (d.SampleDesc.Count!=1 || !atlas(s.fmt)) {
            ++unsupported;
            src=nullptr;
        }
        if (!s.particle && (!src || s.w<320 || s.h<128)) return;
        s.rt=resource(r);
        record(ctx,def,s,src);
    }
    void view(ID3D11DeviceContext *ctx,bool def,Sample s,ID3D11RenderTargetView *rtv,bool bindOnly) {
        Owned<ID3D11Resource> r;
        rtv->GetResource(&r.p);
        if (!texture(r.p)) return;
        D3D11_RENDER_TARGET_VIEW_DESC v{};
        rtv->GetDesc(&v);
        unsigned sub=0;
        if (v.ViewDimension==D3D11_RTV_DIMENSION_TEXTURE2D) sub=v.Texture2D.MipSlice;
        else if (v.ViewDimension==D3D11_RTV_DIMENSION_TEXTURE2DARRAY) {
            D3D11_TEXTURE2D_DESC d{};
            static_cast<ID3D11Texture2D*>(r.p)->GetDesc(&d);
            sub=v.Texture2DArray.MipSlice+v.Texture2DArray.FirstArraySlice*d.MipLevels;
        } else { ++unsupported; return; }
        target(ctx,def,s,r.p,v.Format,sub,bindOnly);
    }
    static bool isDraw(unsigned slot) {
        return slot==12 || slot==13 || slot==20 || slot==21 || (slot>=38 && slot<=40);
    }
    void observe(Bridge& h,unsigned slot,const GfxCall& f) {
        if (!reader.p) return;
        auto a=f.args;
        // A particle simulation target may be consumed from a previous
        // frame without ever being rebound as output during this frame.
        if (slot==8 || slot==25 || slot==31 || slot==59 || slot==63 || slot==67) {
            if (uint32_t(a[2])==UINT32_MAX) return;
            for (unsigned i=0;a[3] && i<uint32_t(a[2]) && i<128;i++) {
                uint64_t key;
                memcpy(&key,reinterpret_cast<void*>(a[3]+8*i),8);
                auto *srv=h.tryUnwrap<ID3D11ShaderResourceView>(key,K_ID3D11ShaderResourceView);
                if (!srv) continue;
                Owned<ID3D11Resource> r;
                srv->GetResource(&r.p);
                target(nullptr,false,{},r.p,0,0,true);
            }
            return;
        }
        const bool bind=slot==33 || slot==34;
        const bool draw=isDraw(slot);
        const bool copy=slot==46 || slot==47 || slot==48 || slot==57;
        if (!bind && !draw && !copy && slot!=50 && slot!=51 && slot!=52 && slot!=58 && slot!=114) return;
        auto *proxy=h.tryContext(a[0]);
        if (!proxy) return;
        auto *ctx=static_cast<ID3D11DeviceContext*>(proxy->object);
        bool def=proxy->recording->deferred;
        if (slot==114) {
            auto& pending=deferred[a[0]];
            uint64_t list=0;
            if (f.result==S_OK && a[2]) memcpy(&list,reinterpret_cast<void*>(a[2]),8);
            if (list) {
                for (auto index:pending) records[index].list=list;
                lists[list]=std::move(pending);
            }
            pending.clear();
            return;
        }
        if (slot==58) {
            auto found=lists.find(a[1]);
            if (found==lists.end() || def) { ++missingLists; return; }
            for (unsigned index:found->second) execute(ctx,index);
            return;
        }
        Sample s;
        s.slot=slot; s.ctx=a[0];
        if (!bind) {
            s.rip=w_draw_site?w_draw_site(&h):0;
            missingSite+=!s.rip;
            UINT n=1;
            ctx->RSGetViewports(&n,&s.vp);
        }
        if (copy) {
            auto *r=h.tryUnwrap<ID3D11Resource>(a[1],K_ID3D11Resource);
            if (slot!=48) {
                unsigned i=slot==46?6:slot==47?2:3;
                auto *src=h.tryUnwrap<ID3D11Resource>(a[i],K_ID3D11Resource);
                s.srv=resource(src);
                target(ctx,def,s,src,0,slot==47?0:unsigned(a[i+1]),true);
            }
            target(ctx,def,s,r,slot==57?unsigned(a[5]):0,slot==47?0:unsigned(a[2]));
            return;
        }
        if (slot==50) {
            auto *rtv=h.tryUnwrap<ID3D11RenderTargetView>(a[1],K_ID3D11RenderTargetView);
            if (rtv) view(ctx,def,s,rtv,false);
            return;
        }
        if (slot==51 || slot==52) {
            auto *u=h.tryUnwrap<ID3D11UnorderedAccessView>(a[1],K_ID3D11UnorderedAccessView);
            if (!u) return;
            D3D11_UNORDERED_ACCESS_VIEW_DESC v{};
            u->GetDesc(&v);
            if (v.ViewDimension==D3D11_UAV_DIMENSION_TEXTURE2D) {
                Owned<ID3D11Resource> r;
                u->GetResource(&r.p);
                target(ctx,def,s,r.p,v.Format,v.Texture2D.MipSlice);
            }
            return;
        }

        D3D11_BLEND_DESC desc{};
        if (draw) {
            s.count=slot<=21?uint32_t(a[1]):0;
            s.instances=(slot==20 || slot==21)?uint32_t(a[2]):1;
            Owned<ID3D11VertexShader> vs;
            Owned<ID3D11PixelShader> ps;
            Owned<ID3D11BlendState> blend;
            Owned<ID3D11ShaderResourceView> srv;
            ctx->VSGetShader(&vs.p,nullptr,nullptr);
            ctx->PSGetShader(&ps.p,nullptr,nullptr);
            ctx->OMGetBlendState(&blend.p,nullptr,nullptr);
            ctx->PSGetShaderResources(0,1,&srv.p);
            if (auto *p=h.aliasFor(vs.p,K_ID3D11VertexShader)) s.vs=p->shader;
            if (auto *p=h.aliasFor(ps.p,K_ID3D11PixelShader)) s.ps=p->shader;
            s.srv=srvId(srv.p);
            if (blend.p) blend.p->GetDesc(&desc);
            else {
                auto& b=desc.RenderTarget[0];
                b.SrcBlend=D3D11_BLEND_ONE; b.DestBlend=D3D11_BLEND_ZERO;
                b.BlendOp=D3D11_BLEND_OP_ADD; b.RenderTargetWriteMask=15;
            }
            if (particleShader(s.vs) || particleShader(s.ps)) particleBindings(ctx,def,s);
        }
        ID3D11RenderTargetView *views[8]{};
        ctx->OMGetRenderTargets(8,views,nullptr);
        for (unsigned i=0;i<8;i++) if (views[i]) {
            s.mrt=i;
            s.blend=desc.RenderTarget[desc.IndependentBlendEnable?i:0];
            auto before=records.size();
            view(ctx,def,s,views[i],bind);
            if (records.size()!=before) s.particle=0; // One CB snapshot per draw, even with MRT.
            views[i]->Release();
        }
        if (s.particle) record(ctx,def,s,nullptr);
    }
    static unsigned stride(unsigned fmt) {
        if (fmt>=1 && fmt<=4) return 16;
        if (fmt>=5 && fmt<=8) return 12;
        if (fmt>=9 && fmt<=22) return 8;
        if ((fmt>=23 && fmt<=47) || (fmt>=87 && fmt<=93)) return 4;
        if (fmt>=48 && fmt<=59) return 2;
        if (fmt>=60 && fmt<=65) return 1;
        return 0;
    }
    static double half(uint16_t bits) {
        __fp16 value;
        memcpy(&value,&bits,2);
        return double(value);
    }
    static double luminance(const uint8_t *p,unsigned fmt,unsigned& nans) {
        double c[4]{};
        if (fmt==2) {
            float rgba[4];
            memcpy(rgba,p,sizeof rgba);
            for (unsigned i=0;i<4;i++) c[i]=rgba[i];
        } else if (fmt==10) {
            uint16_t rgba[4];
            memcpy(rgba,p,sizeof rgba);
            for (unsigned i=0;i<4;i++) c[i]=half(rgba[i]);
        } else if (fmt==28) {
            for (unsigned i=0;i<3;i++) c[i]=p[i]/255.;
        } else {
            uint32_t v;
            memcpy(&v,p,4);
            if (fmt==24) {
                for (unsigned i=0;i<3;i++) c[i]=((v>>(10*i))&1023)/1023.;
            } else {
                // Unsigned 11/11/10 has FP16's exponent and bias.
                c[0]=half((v&2047)<<4);
                c[1]=half(((v>>11)&2047)<<4);
                c[2]=half((v>>22)<<5);
            }
        }
        for (double channel:c) nans+=std::isnan(channel);
        return .2126*c[0]+.7152*c[1]+.0722*c[2];
    }
    void analyze() {
        std::unordered_map<uint64_t,unsigned> last;
        // Entries are appended only by immediate submission, already sorted
        // by exec_seq. The atlas tile is the zero-based execution ordinal.
        for (auto& e:order) {
            auto& s=records[e.index];
            if (!s.sampled) continue;
            auto& map=atlas(s.fmt)->map;
            if (!map.pData) continue;
            e.valid=true;
            uint64_t key=(uint64_t(s.rt)<<32)|s.sub;
            e.previous=last[key];
            last[key]=e.exec_seq;
            for (unsigned j=0;j<rows;j++) {
                auto& m=e.row[j];
                auto *p=static_cast<const uint8_t*>(map.pData)+
                    (yAt(e.exec_seq-1)+j)*map.RowPitch+xAt(e.exec_seq-1)*stride(s.fmt);
                for (unsigned i=0;i<width;i++) m.luma[i]=luminance(p+i*stride(s.fmt),s.fmt,e.nans);
                auto *l=m.luma;
                m.center=(l[5]+l[6])*.5;
                m.flank=(l[0]+l[1]+l[10]+l[11])*.25;
                if (!e.previous) continue;
                auto& prev=order[e.previous-1].row[j];
                m.delta=(m.center-m.flank)-(prev.center-prev.flank);
                if (std::isfinite(m.delta) && m.delta>0) {
                    e.peak=std::max(e.peak,m.delta);
                    ++e.affected;
                }
            }
        }
    }
    void printRow(FILE *out,const Execution& e,bool full) {
        auto& s=records[e.index];
        auto& b=s.blend;
        auto& v=s.vp;
        fprintf(out,"exec=%u list=%lx ctx=%lx rt_id=%u sub=%u mrt=%u fmt=%u %ux%u "
            "vs=%016lx ps=%016lx blend=%d:%u/%u/%u mask=%u srv0=%u draw_kind=%u count=%u instances=%u "
            "guest_rip=%#lx vp=%g,%g,%g,%g sampled=%d x=%u..%u prev=%u peak_delta_excess=%.9g affected_rows=%u nan_count=%u",
            e.exec_seq,s.list,s.ctx,s.rt,s.sub,s.mrt,s.fmt,s.w,s.h,s.vs,s.ps,b.BlendEnable,
            b.SrcBlend,b.DestBlend,b.BlendOp,b.RenderTargetWriteMask,s.srv,s.slot,s.count,s.instances,
            s.rip,v.TopLeftX,v.TopLeftY,v.Width,v.Height,e.valid,s.x,s.x+width-1,e.previous,
            e.previous?e.peak:NAN,e.affected,e.nans);
        if (e.previous) {
            auto& prev=records[order[e.previous-1].index];
            fprintf(out," same_xy=%d",s.x==prev.x && !memcmp(s.y,prev.y,sizeof s.y));
        }
        if (e.valid) for (unsigned j=0;j<rows;j++) {
            auto& m=e.row[j];
            auto *prev=e.previous?&order[e.previous-1].row[j]:nullptr;
            fprintf(out," y=%u center=%.9g->%.9g flank=%.9g->%.9g excess=%.9g delta_excess=%.9g",
                s.y[j],prev?prev->center:NAN,m.center,prev?prev->flank:NAN,m.flank,
                m.center-m.flank,m.delta);
            if (full) {
                fprintf(out," L=");
                for (unsigned i=0;i<width;i++) fprintf(out,"%s%.9g",i?",":"",m.luma[i]);
            }
        }
        fputc('\n',out);
    }
    void printParticle(FILE *out,const Execution& e,const void *data) {
        auto& s=records[e.index];
        if (!s.particle) return;
        auto& p=particles[s.particle-1];
        fprintf(out,"particle exec=%u rt_id=%u vs=%016lx ps=%016lx",e.exec_seq,s.rt,s.vs,s.ps);
        for (auto& b:p.bindings) fprintf(out," %s_srv%u=%u",b.stage?"ps":"vs",b.slot,b.id);
        fputc('\n',out);
        for (unsigned i=0;i<2;i++) {
            fprintf(out,"%s_cb0=%u bytes=%u",i?"ps":"vs",p.cb[i],data?p.bytes[i]:0);
            if (data) {
                auto *buf=static_cast<const uint8_t*>(data)+(e.exec_seq-1)*512+i*256;
                for (unsigned k=0;k+16<=p.bytes[i];k+=16) {
                    float v[4];
                    memcpy(v,buf+k,16);
                    fprintf(out," c%u=%.9g,%.9g,%.9g,%.9g",k/16,v[0],v[1],v[2],v[3]);
                }
            }
            fputc('\n',out);
        }
    }
    int openCapture(const char *path) const {
        return openat(dir,path,O_CREAT|O_WRONLY|O_CLOEXEC|O_NOFOLLOW|O_TRUNC,0600);
    }
    void dumpGrid(FILE *out,const Grid& g) {
        Owned<ID3D11Texture2D> stage;
        unsigned bytes=stride(g.fmt);
        fprintf(out,"grid rt_id=%u sub=%u fmt=%u 384x256 bpp=%u ",g.id,g.sub,g.fmt,bytes);
        if (bytes) staging(stage,g.fmt,384,256);
        if (!stage.p) { fprintf(out,"unavailable\n"); return; }
        reader.p->CopySubresourceRegion(stage.p,0,0,0,0,g.src,g.sub,nullptr);
        D3D11_MAPPED_SUBRESOURCE map{};
        HRESULT hr=reader.p->Map(stage.p,0,D3D11_MAP_READ,0,&map);
        if (FAILED(hr)) { fprintf(out,"hr=%x\n",unsigned(hr)); return; }
        char path[112];
        snprintf(path,sizeof path,"particle-%d-%u-rt%u-sub%u-fmt%u.raw",getpid(),frame,g.id,g.sub,g.fmt);
        int fd=openCapture(path);
        bool stored=fd>=0;
        uint64_t hash=14695981039346656037ull;
        for (unsigned y=0;y<256;y++) {
            auto *line=static_cast<const uint8_t*>(map.pData)+y*map.RowPitch;
            // FNV-1a on every channel of every texel, excluding row padding.
            for (unsigned x=0;x<384*bytes;x++) hash=(hash^line[x])*1099511628211ull;
            if (stored && write(fd,line,384*bytes)!=ssize_t(384*bytes)) stored=false;
        }
        if (fd>=0 && close(fd)) stored=false;
        reader.p->Unmap(stage.p,0);
        fprintf(out,"hash=%016lx raw=%s\n",hash,stored?path:"unavailable");
    }
    void report() {
        char path[96];
        snprintf(path,sizeof path,"center_history-%d-%u.txt",getpid(),frame);
        int fd=openCapture(path);
        FILE *out=fd>=0?fdopen(fd,"w"):nullptr;
        if (!out) {
            if (fd>=0) close(fd);
            __android_log_print(ANDROID_LOG_ERROR,"TEW1_G3_R","CENTER_HISTORY open failed n=%u",frame);
            return;
        }
        size_t unexecuted=std::count_if(records.begin(),records.end(),[](auto& s){return !s.executed;});
        fprintf(out,"capture=%u recorded=%zu executed=%zu unexecuted=%zu overflow=%u unknown_lists=%u "
                    "unsupported=%u alloc_failures=%u missing_site=%u grids=%zu particles=%zu device=%d\n",
                frame,records.size(),order.size(),unexecuted,overflow,missingLists,unsupported,failed,
                missingSite,grids.size(),particles.size(),reader.p!=nullptr);
        for (unsigned i=0;i<std::size(formats);i++) {
            auto& a=atlases[i];
            if (!a.used) continue;
            HRESULT hr=reader.p->Map(a.final.p,0,D3D11_MAP_READ,0,&a.map);
            if (FAILED(hr)) a.map={};
            fprintf(out,"atlas fmt=%u hr=%x pitch=%u\n",formats[i],unsigned(hr),a.map.RowPitch);
        }
        analyze();
        for (auto& a:atlases) if (a.map.pData) reader.p->Unmap(a.final.p,0);
        std::vector<const Execution*> top;
        for (auto& e:order) if (e.peak>0 && isDraw(records[e.index].slot)) top.push_back(&e);
        std::stable_sort(top.begin(),top.end(),[](auto a,auto b){return a->peak>b->peak;});
        if (top.size()>30) top.resize(30);
        fprintf(out,"[top30 magnitude] score=max positive row delta_excess; blend=enable:src/dst/op\n");
        for (auto e:top) printRow(out,*e,false);
        std::sort(top.begin(),top.end(),[](auto a,auto b){return a->exec_seq<b->exec_seq;});
        fprintf(out,"[top30 execution]\n");
        for (auto e:top) printRow(out,*e,false);
        fprintf(out,"[384x256 final FNV1a64]\n");
        for (auto& g:grids) dumpGrid(out,g);
        D3D11_MAPPED_SUBRESOURCE cb{};
        if (cbFinal.p) {
            HRESULT hr=reader.p->Map(cbFinal.p,0,D3D11_MAP_READ,0,&cb);
            if (FAILED(hr)) cb={};
            fprintf(out,"particle_cb hr=%x\n",unsigned(hr));
        }
        fprintf(out,"[execution] L=Rec709 in stored space; missing baseline=nan\n");
        for (auto& e:order) {
            printRow(out,e,true);
            printParticle(out,e,cb.pData);
        }
        if (cb.pData) reader.p->Unmap(cbFinal.p,0);
        bool ok=!ferror(out);
        if (fclose(out)) ok=false;
        __android_log_print(ok?ANDROID_LOG_INFO:ANDROID_LOG_ERROR,"TEW1_G3_R",
            "CENTER_HISTORY n=%u records=%zu executed=%zu overflow=%u unknown_lists=%u stored=%d",
            frame,records.size(),order.size(),overflow,missingLists,ok);
    }
};
std::unique_ptr<CenterHistory> center;
void finishCenter(GfxCall& f) {
    if (center && f.frame) {
        if (center->frame==f.frame) {
            f.captureNumber=f.frame;
            f.captureDir=center->dir;
            center->report();
        } else {
            __android_log_print(ANDROID_LOG_ERROR,"TEW1_G3_R","CENTER_HISTORY expected=%u actual=%u",
                                center->frame,f.frame);
        }
        center.reset();
    }
    if (f.inspect && f.frame) {
        auto *chain=unwrap<IDXGISwapChain>(f.args[0],K_IDXGISwapChain);
        center=std::make_unique<CenterHistory>(chain,f.frame+1,f.captureDir);
    }
}
