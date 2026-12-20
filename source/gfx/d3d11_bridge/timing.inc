// D3D11 GPU timestamps in the immediate command stream only. Never flush or
// block to recover an unavailable result. Keep the original frame ID even
// though the result is collected at a later Present.
struct GpuSpan {
    ID3D11Query *begin=nullptr, *end=nullptr;
    unsigned frame=0;
    ~GpuSpan() {
        if (begin) begin->Release();
        if (end) end->Release();
    }
};
struct GpuTimer {
    GpuSpan ring[12];
    GpuSpan *active=nullptr;
    ID3D11DeviceContext *context=nullptr;
    bool failed=false;
    ~GpuTimer() { if (context) context->Release(); }
    void start(ID3D11DeviceContext *ctx) {
        if (failed || active || ctx->GetType()!=D3D11_DEVICE_CONTEXT_IMMEDIATE) return;
        if (!context) { context=ctx; ctx->AddRef(); }
        if (ctx!=context) return;
        for (auto& s:ring) {
            if (s.frame) continue;
            if (!s.begin) {
                ID3D11Device *dev=nullptr;
                ctx->GetDevice(&dev);
                D3D11_QUERY_DESC d{D3D11_QUERY_TIMESTAMP,0};
                failed=FAILED(dev->CreateQuery(&d,&s.begin)) || FAILED(dev->CreateQuery(&d,&s.end));
                dev->Release();
                if (failed) return;
            }
            context->End(s.begin);
            active=&s;
            break;
        }
    }
    void finish(GfxCall& f) {
        if (!context) return;
        if (active) {
            context->End(active->end);
            active->frame=f.frame;
            active=nullptr;
        }
        for (auto& s:ring) {
            if (!s.frame || f.frame-s.frame<3) continue;
            UINT64 a=0,b=0;
            if (context->GetData(s.end,&b,sizeof b,D3D11_ASYNC_GETDATA_DONOTFLUSH)!=S_OK ||
                context->GetData(s.begin,&a,sizeof a,D3D11_ASYNC_GETDATA_DONOTFLUSH)!=S_OK) continue;
            // 48 valid timestamp bits on the pinned Adreno graphics queue.
            if (tickPeriod>0) {
                f.gpuFrame=s.frame;
                f.gpuNs=uint64_t(double((b-a)&0xffffffffffffull)*tickPeriod);
            }
            s.frame=0;
            break;
        }
    }
};
