"""Rebuild the offline launcher native tools after running fetch.py."""
import os,hashlib,subprocess,shutil
from pathlib import Path
HERE=Path(__file__).resolve().parent
ROOT=HERE.parents[1]
WORK=ROOT/'build/mobile-aot'
SYS=Path(os.environ['ANDROID_NDK_HOME'])/'toolchains/llvm/prebuilt/windows-x86_64'
PYTHON=WORK/'python/prefix'
CS=WORK/'capstone/capstone-5.0.9'
NATIVE=WORK/'native'

def check(x,m):
    if not x: raise RuntimeError(m)
def sha(p):
    with p.open('rb') as f:return hashlib.file_digest(f,'sha256').hexdigest()
def cp(src,dest):
    dest.parent.mkdir(exist_ok=True,parents=True)
    shutil.copyfile(src,dest)
def compile_native():
    NATIVE.mkdir(exist_ok=True)
    clang=SYS/'bin/clang.exe'
    args=[clang,'--target=aarch64-linux-android29','-fPIC','-O2','-Wl,-z,max-page-size=16384,-z,now,-z,relro','-Wl,--no-undefined','-s']
    subprocess.run([*args,'-fPIE','-pie','-I',PYTHON/'include/python3.14',HERE/'runner.c','-L',PYTHON/'lib','-lpython3.14','-Wl,-rpath,$ORIGIN','-o',NATIVE/'libbuilder.so'],check=True)
    src=CS/'src'
    subprocess.run([*args,'-shared','-Wl,-soname,libcapstone.so','-ffile-prefix-map='+str(src)+'=capstone', '-DCAPSTONE_HAS_X86','-DCAPSTONE_USE_SYS_DYN_MEM','-I',src/'include',*sorted(src.glob('*.c')),*sorted((src/'arch/X86').glob('*.c')),'-o',NATIVE/'libcapstone.so'],check=True)
    check(sha(WORK/'zig.tar.xz')=='958ed7d1e00d0ea76590d27666efbf7a932281b3d7ba0c6b01b0ff26498f667f','compiler')
    cp(WORK/'libzig.so',NATIVE/'libzig.so')
    for name in ['libpython3.14.so','libcrypto_python.so']:cp(PYTHON/'lib'/name,NATIVE/name)
    for path in (PYTHON/'lib/python3.14/lib-dynload').glob('*.so'):
        name=path.name.split('.')[0]
        if 'test' in name or name in ('_ssl','_sqlite3','_tkinter','_dbm','_gdbm','_curses','_curses_panel'):continue
        cp(path,NATIVE/('libpy_'+name+'.so'))

if __name__=='__main__':
    compile_native()
