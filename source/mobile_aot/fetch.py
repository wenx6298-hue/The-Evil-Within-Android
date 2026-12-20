"""Download pinned official source/binary packages for the local Android build environment."""
import concurrent.futures,hashlib,os,shutil,tarfile,urllib.request
from pathlib import Path
WORK=Path(__file__).resolve().parents[2]/'build/mobile-aot'
SOURCES=[
    ('zig.tar.xz','https://ziglang.org/download/0.15.2/zig-aarch64-linux-0.15.2.tar.xz',
     '958ed7d1e00d0ea76590d27666efbf7a932281b3d7ba0c6b01b0ff26498f667f'),
    ('python.tar.gz','https://www.python.org/ftp/python/3.14.5/python-3.14.5-aarch64-linux-android.tar.gz',
     'f008321abf837fcaec569df143283ece0e764b18d8c75763200160553f906af1'),
    ('capstone.tar.gz','https://files.pythonhosted.org/packages/39/01/6516910f546fbb996068207b9dd0229b14bc8dae223114d5e0e27d3cad11/capstone-5.0.9.tar.gz',
     '0429af292ddc604d3c9344696807e281d5e728db029f00e6a4ea9e3bff1aac9e')]
def download(item):
    name,url,expected=item
    target=WORK/name
    tmp=target.with_suffix('.tmp')
    if not target.exists():
        with urllib.request.urlopen(url,timeout=120) as req,tmp.open('wb') as dst:shutil.copyfileobj(req,dst)
    src=target if target.exists() else tmp
    with src.open('rb') as f:
        if hashlib.file_digest(f,'sha256').hexdigest()!=expected: raise ValueError('Unexpected hash '+name)
    if src==tmp:tmp.replace(target)
    with tarfile.open(target) as f:
        if name=='zig.tar.xz':
            for member,dest in [('zig','libzig.so'),('LICENSE','Zig-LICENSE.txt')]:
                with (WORK/dest).open('wb') as dst:
                    shutil.copyfileobj(f.extractfile('zig-aarch64-linux-0.15.2/'+member),dst)
        else:
            f.extractall(WORK/name.split('.')[0],filter='data')
    print(name,expected)
if __name__=='__main__':
    WORK.mkdir(exist_ok=True,parents=True)
    if shutil.disk_usage(WORK).free<40*1024**3:raise RuntimeError('Disk space')
    with concurrent.futures.ThreadPoolExecutor(3) as pool:
        list(pool.map(download,SOURCES))
