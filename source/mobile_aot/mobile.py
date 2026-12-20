"""Install-time translator. Input and intermediate identities are checked before linking."""
import os,sys,struct,time,traceback,subprocess,shutil
from pathlib import Path
from r_host import ROOT,check,load,save,put,file_hash,waterline,digest
import r_catalog as rc, r_emit as em
import fh3, r_host
from concurrent.futures import ThreadPoolExecutor
EXE="727d19780cc40071575d42829c3ab5d96bc61fe7be90cadd635f0168ded077bb"
CATALOG="9c52be1c1d4c39be4e3fcd6ecdc60ce96a1cffa3552e34c21b3845300f38cc24"
GAME=Path(sys.argv[3])
TOOL=Path(sys.argv[2])/'libzig.so'
KIT=ROOT/'kit'
OUT=ROOT/'out'
CAT=OUT/'catalog.json'
def status(phase,n=0,total=0):
    print('AOT',phase,n,total,flush=True)
def setup():
    OUT.mkdir(exist_ok=True)
    check(GAME.is_file() and GAME.stat().st_size==38104064 and file_hash(GAME)==EXE,"Unsupported GOG EXE")
    status("CHECK")
    if not CAT.is_file() or file_hash(CAT)!=CATALOG:
        status("DISCOVER")
        rc.seeds(GAME,None,OUT)
        status("CFG")
        rc.close_cfg(GAME,OUT,1)
    print('catalog',file_hash(CAT),flush=True)
    check(file_hash(CAT)==CATALOG,"Unexpected GOG catalog")
    status("READY")

FLAGS=['--target=aarch64-linux-android29','-std=gnu17','-fPIC','-fvisibility=hidden','-fno-strict-aliasing','-fwrapv','-ffp-contract=off','-fno-fast-math','-Werror=implicit-function-declaration','-Werror=return-type','-DRT_TSO=1','-Wno-parentheses-equality','-fno-crash-diagnostics','-march=armv8.2-a+rcpc+lse','-DRT_RELAX_FP','-mno-outline-atomics','-nostdinc','-isystem','kit/builtin','-isystem','kit/include/aarch64-linux-android','-isystem','kit/include','-I','out','-I','kit/headers']
def check_stop():
    waterline()
    while (ROOT/'pause').exists():
        if (ROOT/'stop').exists(): raise InterruptedError('Stopped')
        time.sleep(.5)
    if (ROOT/'stop').exists():raise InterruptedError('Stopped')
def invoke(*args):
    check_stop()
    cmd=[str(TOOL),*map(str,args)]
    p=subprocess.run(cmd,stdout=subprocess.PIPE,stderr=subprocess.STDOUT,timeout=360)
    if p.returncode:
        print(p.stdout.decode('utf8','replace')[:2200],flush=True)
        raise RuntimeError(f'{args[0]} {args[-1]} failed ({p.returncode})')
def compile_one(name,data,level,host=False):
    obj=OUT/(name+'.o')
    src=OUT/(name+'.c')
    temp=OUT/(name+'.tmp')
    put(src,data)
    extra=['-DR_MULTI=1','-DR_G3=1','-DR_HLE=1','-ffunction-sections','-fdata-sections'] if host else []
    invoke('clang',*FLAGS,*extra,'-O'+str(level),'-c',src,'-o',temp)
    temp.replace(obj)
    put(obj.with_suffix('.ok'),file_hash(obj).encode())
    src.unlink()
def unit(addrs):
    rows,_=em.lift_group(addrs)
    check(all(body for _,body in rows) and len(rows)==len(addrs),'Incomplete translation')
    body=b'\n'.join(body for _,body in rows)
    decl=b''.join(b'void F_'+a+b'(CPU *);\n' for a in sorted(set(em.PROTOTYPE.findall(body))))
    return em.HEAD+decl+body
def patch(i,data,expected):
    if not expected:return data
    lines=data.splitlines(keepends=True)
    if i in (18,282):
        pos=6082 if i==18 else 6022
        lines[pos]=lines[pos].split(b', ',1)[0]+b', 1);\n'
    elif i==94:
        lines.insert(10844,b"""    {
        const uint64_t tew_opts = rd64((uint64_t)(R_rbx));
        const uint64_t tew_view = rd64((uint64_t)(R_rbx + 0x8ull));
        if (tew_opts && tew_view &&
            (rd8((uint64_t)(tew_opts + 0x37ull)) & 0x30u) == 0x30u &&
            (rd8((uint64_t)(tew_view + 0x880ull)) & 0x01u) != 0 &&
            rd32((uint64_t)(tew_view + 0x984ull)) == 1u) {
            goto L_1402f59ab;
        }
    }
""")
    data=b''.join(lines)
    check(digest(data)==expected,f'Patch mismatch {i}')
    return data
def extras(doc):
    r_host.GAME=GAME
    r_host.EXE_SHA=EXE
    r_host.VERSION_CODE=16
    added=fh3.discover(doc)
    base=doc['meta']['base']
    addresses=[base+r for r in sorted(added)]
    check(len(addresses)==104,'FH3 count')
    doc['regions'] += [[a,[[a,a+added[a-base]['bytes']]]] for a in addresses]
    doc['regions'].sort()
    save(OUT/'fh3.json',doc)
    rc.init_worker(GAME,OUT/'fh3.json')
    data=unit(addresses)
    check(digest(data)=='a49e2d855e00b37c056fa50053b5e9b38b1478d8180684b401bbd7f012d17664','FH3 code')
    lines=[f'void F_{a:x}(CPU *);' for a in addresses]+['static const RStaticEntry fh3_additions[] = {']
    lines+=[f'  {{0x{a-base:x}u,F_{a:x}}},' for a in addresses]+['};','']
    table='\n'.join(lines).encode()
    check(digest(table)=='cb5fa63b7203403a0a246920a415d07b877907d7c69f9e2d24a20fd669dbf5c0','FH3 entries')
    put(OUT/'fh3_additions.inc',table)
    compile_one('fh3_actions',data,2)
    compile_one('r_modules',(KIT/'headers/r_modules.c').read_bytes(),2,True)
def verify_elf(p):
    with p.open('rb') as f:
        h=f.read(64)
        check(h[:6]==b'\x7fELF\x02\x01' and struct.unpack_from('<HH',h,16)==(3,183),'Not ARM64')
        f.seek(struct.unpack_from('<Q',h,32)[0])
        size,count=struct.unpack_from('<HH',h,54)
        check(size==56 and count<100,'Invalid segments')
        loads=[]
        for _ in range(count):
            kind,flags,off,va,pa,filesz,memsz,align=struct.unpack('<IIQQQQQQ',f.read(56))
            if kind==1:
                check(flags&3!=3 and align==16384 and (off-va)%align==0 and filesz<=memsz and off+filesz<=p.stat().st_size,'Invalid LOAD')
                loads.append(flags)
        check(loads==[4,5,6,6],f'Unexpected segments {loads}')
def link(names):
    lib=KIT/'link'
    so=OUT/'candidate.so'
    host=[lib/n for n in load(KIT/'host.json')]
    invoke('ld.lld','-EL','--fix-cortex-a53-843419','-z','now','-z','relro','-z','noexecstack','-z','max-page-size=16384',
        '--use-android-relr-tags','--pack-dyn-relocs=relr','--hash-style=gnu','--eh-frame-hdr','-m','aarch64linux',
        '-shared','--no-undefined','--fatal-warnings','--build-id=sha1','--exclude-libs=ALL','--gc-sections','--strip-all',
        '-soname','libtew1_game.so',lib/'crtbegin_so.o','-L',lib,*[OUT/(n+'.o') for n in names],
        OUT/'r_modules.o',OUT/'fh3_actions.o',*host,'-lvulkan','-landroid','-llog','-lm','-ldl','-laaudio',
        '-lc++_static','-lc++abi','-lm','-lclang_rt.builtins-aarch64-android','-lunwind','-ldl','-lc',
        '-lclang_rt.builtins-aarch64-android','-lunwind','-ldl',lib/'crtend_so.o','-o',so)
    verify_elf(so)
    check(file_hash(GAME)==EXE,'Input changed')
    check_stop()
    print('AOT DONE',so.stat().st_size,file_hash(so),flush=True)
def valid(name):
    obj=OUT/(name+'.o')
    ok=obj.with_suffix('.ok')
    return obj.is_file() and ok.is_file() and file_hash(obj)==ok.read_text()
def main():
    setup()
    doc=load(CAT)
    addrs=[a for a,_ in doc['regions']]
    checks=load(KIT/'checks.json')
    check(len(addrs)==84061 and len(checks)==585,'Invalid catalog')
    status('EH')
    extras(load(CAT))
    rc.init_worker(GAME,CAT)
    names=[]
    cursor=0
    tasks=[]
    with ThreadPoolExecutor(max_workers=2) as pool:
        for i,(n,expected,adjusted,level) in enumerate(checks):
            check_stop()
            name=f'code_{i:05}' if i<584 else 'registry'
            names.append(name)
            chunk=addrs[cursor:cursor+n]
            cursor+=n
            if valid(name): continue
            while tasks and (len(tasks)>=2 or tasks[0].done()):tasks.pop(0).result()
            status('COMPILE',i+1,len(checks))
            data=unit(chunk) if i<584 else em.registration([(doc['meta'],addrs)])
            check(digest(data)==expected,f'Source digest mismatch in {name}: {digest(data)}')
            tasks.append(pool.submit(compile_one,name,patch(i,data,adjusted),level))
        for task in tasks:task.result()
    check(cursor==len(addrs) and all(valid(n) for n in names),'Incomplete object cache')
    status('LINK')
    link(names)
