// The guest caches its loading UI before drawing the moving illustration.
// During pre-roll it recycles that cache at scene height, then blits it to
// the full window. Keep an independent copy of the last complete UI below
// the illustration. Only restore on the same target at the actual art draw.
template<class T> struct Owned {
    T *p=nullptr;
    Owned()=default;
    Owned(const Owned&)=delete;
    ~Owned() { reset(); }
    void reset() { if (p) p->Release(); p=nullptr; }
};
struct LoadingLayer {
    static constexpr uint64_t blitVS=0x037d14c61b8d4516, blitPS=0x9d3610bce441f5d0;
    static constexpr uint64_t artVS=0xa6e8080cf27fc261, artPS=0xe709afac14b3d03c;
    enum Pass { Other, Background, Scene, Artwork };
    Owned<ID3D11Texture2D> backing;
    uintptr_t destination=0;
    Pass preceding=Other;
    bool seen=false;
    unsigned restored=0;
    bool repaired=false;

    static Pass classify(unsigned indices,uint64_t vs,uint64_t ps,
                         const D3D11_TEXTURE2D_DESC& src,const D3D11_TEXTURE2D_DESC& dst,
                         const D3D11_VIEWPORT& vp,const D3D11_RECT& clip) noexcept {
        if (!dst.Width || !dst.Height || dst.Format!=DXGI_FORMAT_R8G8B8A8_UNORM ||
            dst.ArraySize!=1 || dst.MipLevels!=1 || dst.SampleDesc.Count!=1 ||
            vp.TopLeftX!=0 || vp.Width!=float(dst.Width) || clip.left || clip.right!=int(dst.Width))
            return Other;
        bool full=vp.TopLeftY==0 && vp.Height==float(dst.Height);
        if (vs==blitVS && ps==blitPS && src.Width==dst.Width && src.Format==dst.Format) {
            if (indices==6 && full && !clip.top && clip.bottom==int(dst.Height)) {
                if (src.Height==dst.Height) return Background;
                if (src.Height<dst.Height && std::abs(int(src.Height)*5 - int(src.Width)*2) <= 24) return Scene;
            }
            if (indices==3 && src.Height<dst.Height && vp.Height==float(src.Height) &&
                vp.TopLeftY*2+vp.Height==float(dst.Height)) return Scene;
        }
        if (indices==6 && full && vs==artVS && ps==artPS &&
            src.Format==DXGI_FORMAT_BC3_UNORM && src.Width==1280 && src.Height==492 &&
            clip.top>0 && clip.bottom+clip.top==int(dst.Height) &&
            clip.bottom>clip.top) return Artwork;
        return Other;
    }

    void apply(ID3D11DeviceContext *ctx,ID3D11Texture2D *target,
               const D3D11_TEXTURE2D_DESC& desc,Pass pass) {
        if (pass==Other) return;
        auto key=reinterpret_cast<uintptr_t>(target);
        if (destination!=key) { reset(); destination=key; }
        if (pass!=Artwork) { preceding=pass; return; }
        seen=true;
        auto source=preceding;
        preceding=Other;
        if (source==Scene && backing.p) {
            ctx->CopyResource(target,backing.p);
            repaired=true;
            ++restored;
        } else if (source==Background) {
            if (!backing.p) {
                auto d=desc;
                d.BindFlags=d.MiscFlags=d.CPUAccessFlags=0;
                d.Usage=D3D11_USAGE_DEFAULT;
                Owned<ID3D11Device> dev;
                ctx->GetDevice(&dev.p);
                if (FAILED(dev.p->CreateTexture2D(&d,nullptr,&backing.p))) return;
            }
            ctx->CopyResource(backing.p,target);
        }
    }
    void reset() { backing.reset(); destination=0; preceding=Other; seen=repaired=false; }
    void present() {
        if (!seen) reset();
        preceding=Other;
        seen=repaired=false;
    }
};
