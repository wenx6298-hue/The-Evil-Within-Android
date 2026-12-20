"""Offline typed calls from the pinned DXVK Native headers. No game input."""
from pathlib import Path
import re

UNKNOWN = [("HRESULT","QueryInterface","REFIID iid, void **out"),("ULONG","AddRef",""),("ULONG","Release","")]
ARRAYS = {"ppShaderResourceViews":"NumViews", "ppSamplers":"NumSamplers",
          "ppConstantBuffers":"NumBuffers", "ppVertexBuffers":"NumBuffers",
          "ppSOTargets":"NumBuffers", "ppUnorderedAccessViews":"NumUAVs",
          "ppClassInstances":"NumClassInstances", "resources":"resource_count"}
SPECIAL = {"GetWindowAssociation":"get_window", "MakeWindowAssociation":"set_window",
           "CreateSwapChain":"create_chain", "CreateSoftwareAdapter":"unavailable",
           "OpenSharedResource":"unavailable", "GetSharedHandle":"unavailable",
           "SetPrivateDataInterface":"unavailable"}


def flags(iface, name, slot):
    bits = []
    if name == "Present": bits.append("GFX_PRESENT")
    if name == "GetBuffer": bits.append("GFX_BUFFER")
    if name.startswith("Draw"): bits.append("GFX_DRAW")
    if name.startswith("Dispatch"): bits.append("GFX_DISPATCH")
    if name.startswith("Create"):
        bits.append("GFX_FACTORY")
        if name.endswith("Shader"): bits.append("GFX_SHADER")
    if iface == "ID3D11DeviceContext" and 7 <= slot <= 71 and slot not in (33, 58):
        bits.append("GFX_CONTEXT_FAST")
    for state, bind, tag in (("Blend", "OMSetBlendState", "BLEND"),
                             ("Rasterizer", "RSSetState", "RASTER"),
                             ("DepthStencil", "OMSetDepthStencilState", "DEPTH")):
        if iface == "ID3D11DeviceContext" and name == bind:
            bits.append(f"GFX_{tag}_BIND")
        if iface == "ID3D11Device" and name == f"Create{state}State":
            bits.append(f"GFX_{tag}_NEW")
    return "|".join(bits) or "0"


def parse(root):
    classes = {"IUnknown":(None, UNKNOWN)}
    for filename in ["d3d11.h","dxgi.h"]:
        source = (root/"include/native/directx"/filename).read_text()
        for iface, parent, body in re.findall(r"(I\w+) : public (I\w+)\s*\{(.*?)\n\};",source,re.S):
            if iface.startswith(("ID3D11Video","ID3D11Authenticated","ID3D11Crypto","IDXGISurface1")):
                continue
            methods = [(r, n, " ".join(a.split())) for r, n, a in re.findall(
                r"virtual\s+(\S+)\s+STDMETHODCALLTYPE\s+(\w+)\((.*?)\)\s*=\s*0;",body,re.S)]
            if len(methods)!=body.count("virtual"): raise ValueError(iface)
            classes[iface]=(parent,methods)
    return classes


def parameters(signature):
    for item in signature.split(",") if signature else []:
        kind, name, dims = re.fullmatch(r"(.+?)(\w+)(\[\d+\])?",item.strip()).groups()
        yield kind.strip() + (" *" if dims else ""), name


def body(classes, iface, ret, method, signature, fast=False):
    # x64 passes This in RCX. The index of the argument determines the
    # integer or XMM register even when different kinds of arguments mix.
    params=list(parameters(signature))
    ids={name:i for i,(_,name) in enumerate(params,1)}
    before, after, args=[], [], []
    if method in ("AddRef","Release"):
        return f"return h.ref(a[0], {str(method=='AddRef').lower()});"
    if method=="GetDesc" and iface=="IDXGISwapChain": return "return h.chain_desc(o,a[1]);"
    if method=="GetDesc" and iface=="IDXGIOutput": return "return h.output_desc(o,a[1]);"
    if method=="GetDesc" and iface=="IDXGIAdapter": return "return h.adapter_desc<DXGI_ADAPTER_DESC>(o,a[1]);"
    if method=="GetDesc1": return "return h.adapter_desc<DXGI_ADAPTER_DESC1>(o,a[1]);"
    if method in SPECIAL:
        if SPECIAL[method]=="unavailable": return 'throw Unsupported{};'
        return f"return h.{SPECIAL[method]}(o,a);"
    for i,(kind,name) in enumerate(params,1):
        raw=f"a[{i}]"
        obj=kind.split("*")[0].strip().removeprefix("const ")
        if kind in ("REFGUID","REFIID"):
            args.append(f"guid({raw})")
        elif kind=="void **":
            if params[i-2][0]!="REFIID": raise ValueError((method,name))
            before.extend([f"Kind k=h.kind(guid(a[{i-1}]));",
                           f"if (k==Invalid) {{ if ({raw}) store({raw},0); return uint32_t(E_NOINTERFACE); }}",
                           "void *value=nullptr;"])
            args.append(f"{raw}?&value:nullptr")
            after.append(f"if ({raw}) store({raw}, h.adopt(value,k));")
        elif obj in classes and kind.count("*")==1:
            if fast:
                before.append(f"auto *obj{i}=h.tryUnwrap<{obj}>({raw},K_{obj}); "
                              f"if ({raw} && !obj{i}) return Retry;")
                args.append(f"obj{i}")
            else:
                args.append(f"h.unwrap<{obj}>({raw},K_{obj})")
        elif obj in classes and kind.count("*")==2:
            count=ARRAYS.get(name)
            if name=="ppRenderTargetViews": count="NumRTVs" if "NumRTVs" in ids else "NumViews"
            if method=="CreateSurface": count="surface_count"
            if count=="NumClassInstances" and count not in ids: count="pNumClassInstances"
            if count=="pNumClassInstances":
                size=f"read_count(a[{ids[count]}])"
            else: size=f"uint32_t(a[{ids[count]}])" if count else "1"
            inp="const" in kind
            if fast:
                if not inp: raise ValueError(method)
                before.append(f"{obj} *list{i}[16]; "
                              f"if (!h.tryArray(list{i},{raw},{size},K_{obj})) return Retry;")
                args.append(f"({raw} && {size} && {size}!=UINT32_MAX)?list{i}:nullptr")
            else:
                before.append(f"Objects<{obj}> list{i}(h,{raw},{size},K_{obj},{str(inp).lower()});")
                args.append(f"list{i}.data()")
            if not inp:
                suffix=f"read_count(a[{ids[count]}])" if count=="pNumClassInstances" else ""
                after.append(f"list{i}.publish({suffix});")
        elif kind=="FLOAT": args.append(f"f.fp[{i}]" if i<4 else f"as_float({raw})")
        elif kind in ("LPSTR","LPCSTR") or "*" in kind:
            if "**" in kind or obj.startswith(("ID3D","IDXGI","IUnknown")):
                raise ValueError((iface,method,kind,name))
            args.append(f"reinterpret_cast<{kind}>({raw})")
        else: args.append(f"static_cast<{kind}>({raw})")
    call=f"o->{method}({','.join(args)})"
    if fast:
        if after: raise ValueError(method)
        if ret=="void": result=[call+"; f.result=0;"]
        elif ret=="FLOAT": result=[f"f.floatResult=true; f.value={call}; f.result=0;"]
        elif ret=="HRESULT": result=[f"f.result=uint32_t({call});"]
        else: raise ValueError((method,ret))
        return " ".join(before+result+["return Done;"])
    if ret=="void": result=[call+";",*after,"return 0;"]
    elif ret=="FLOAT": result=["f.floatResult=true;",f"f.value={call};","return 0;"]
    elif ret in ("HRESULT","ULONG","WINBOOL","UINT","D3D_FEATURE_LEVEL","D3D11_DEVICE_CONTEXT_TYPE"):
        result=["auto result="+call+";",*after,"return static_cast<uint32_t>(result);"]
    else: raise ValueError((iface,ret,method))
    if iface in ("ID3D11DeviceContext", "IDXGISwapChain", "ID3D11Device"):
        before.append("uint64_t t0=f.profile ? mono() : 0;")
        result.insert(1, "if (f.profile) f.driverNs=mono()-t0;")
    return " ".join(before+result)


def generate(root, out):
    classes=parse(root)
    def chain(iface):
        parent,methods=classes[iface]
        return (chain(parent) if parent else []) + [(iface,*m) for m in methods]
    methods={k:chain(k) for k in classes}
    for name,n in [("ID3D11Device",43), ("ID3D11DeviceContext",115), ("IDXGISwapChain",18),
                   ("ID3D11Texture2D",11), ("IDXGIAdapter",10), ("IDXGIFactory",12)]:
        if len(methods[name])!=n: raise ValueError((name,"ABI drift"))
    kinds=["enum Kind { Invalid, "+", ".join("K_"+k for k in classes)+", KindCount };"]
    kinds.append("static const IID ids[]={ {},"+",".join(f"__uuidof({k})" for k in classes)+"};")
    kinds.append("static constexpr Kind baseKind[]={Invalid,"+
                 ",".join("K_"+p if p else "Invalid" for p,_ in classes.values())+"};")
    names,slots,dispatch,offsets,fast=[],[],[],{},[]
    for k,items in methods.items():
        offsets[k]=len(names)
        for slot,(owner,ret,name,args) in enumerate(items):
            argc=len(list(parameters(args)))+1
            bits=flags(k,name,slot)
            if any(t=="FLOAT" for t,_ in list(parameters(args))[:3]): bits+="|GFX_FP_ARGS"
            if "GFX_CONTEXT_FAST" in bits:
                code=body(classes,owner,ret,name,args,fast=True)
                fast.append(f"case {slot}: {{ {code} }}")
            names.append(f'    {{"{k}", "{name}", K_{k}, {slot}, {argc}, {bits}}},')
            slots.append(f"    case {len(slots)}: return f_{owner}_{name}(h, f, self);")
    for owner,(_,items) in classes.items():
        for ret,name,args in items:
            code=body(classes,owner,ret,name,args)
            dispatch.append(f"static uint64_t f_{owner}_{name}(Bridge& h, GfxCall& f, IUnknown *self) {{\n"
                            f"    [[maybe_unused]] auto a=f.args; [[maybe_unused]] auto o=static_cast<{owner}*>(self);\n"
                            f"    {code}\n}}")
    kinds.append("static const Method methods[]={\n"+"\n".join(names)+"\n};")
    kinds.append("static constexpr unsigned first[]={0,"+",".join(map(str,offsets.values()))+"};")
    dispatch.append("static uint64_t invoke(Bridge& h,GfxCall& f,unsigned id,IUnknown *self) { switch(id) {\n"+
                    "\n".join(slots)+"\ndefault: throw Unsupported{}; }}")
    dispatch.append("""enum FastResult { Retry, Done, DriverError };
static FastResult invokeFast(Bridge& h, GfxCall& f, unsigned slot, ID3D11DeviceContext *o) noexcept {
    auto a=f.args;
    try { switch(slot) {
"""+"\n".join(fast)+"""
    default: return Retry;
    }} catch (const std::exception& e) {
        snprintf(f.error,sizeof f.error,"DXVK %.176s",e.what());
    } catch (...) { snprintf(f.error,sizeof f.error,"DXVK native exception"); }
    return DriverError;
}""")
    for name,data in [("gfx_types.inc",kinds),("gfx_thunks.inc",dispatch)]:
        (out/name).write_text("\n".join(data)+"\n",encoding="utf-8",newline="\n")
    return dict(interfaces=len(classes), slots=len(names), methods=len(dispatch)-2,
                explicit_stop=sorted(k for k,v in SPECIAL.items() if v=="unavailable"))
