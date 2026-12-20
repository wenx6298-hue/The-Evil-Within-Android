from pathlib import Path
import os,hashlib,json,shutil
ROOT=Path.cwd().resolve()
FW=ROOT/"kit"
def check(ok, why):
    if not ok:
        raise RuntimeError(why)


def waterline():
    check(shutil.disk_usage(ROOT).free>=512*1024**2,"Low storage")

def directory(path):
    waterline()
    check(ROOT in path.parents and path.resolve() == path, f"Invalid output: {path}")
    path.mkdir(exist_ok=True, parents=True)
    return path


def digest(data):
    return hashlib.sha256(data).hexdigest()


def file_hash(path):
    with path.open("rb") as stream:
        return hashlib.file_digest(stream, "sha256").hexdigest()


def encode(obj):
    return (json.dumps(obj, sort_keys=True, separators=(",", ":")) + "\n").encode()


def put(path, data):
    waterline()
    check(ROOT in path.parents and path.resolve() == path, "Output redirection")
    tmp = path.with_name(path.name + f".{os.getpid()}.tmp")
    check(tmp.resolve() == tmp, "Temporary output redirection")
    tmp.write_bytes(data)
    tmp.replace(path)


def save(path, obj):
    put(path, encode(obj))


def load(path):
    return json.loads(path.read_bytes())
