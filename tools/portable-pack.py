r"""把 dist/ 打包成单文件（PIT-201 / PIT-213）。

**从 0.9.92 起，真正的打包由 exe 自己做**（`SeedRecover.exe pack-self`）：
容器载荷用自带 LZMA SDK 压缩（ZJF4，保留旧格式读取），Python 侧不再重复
实现一份压缩器 —— 两套实现必然漂移。

用法（Makefile 不变）：
  python tools/portable-pack.py <stub.exe> <out.exe> <distDir> [releaseDir]

  stub.exe  : 仅为兼容旧命令行保留（实际用 <distDir>\bootfiles\portable-stub.exe）
  out.exe   : 输出路径
  distDir   : 要打包的目录（程序的 AppDir）
  releaseDir: 可选的发布目录（按版本号复制一份，如 D:\九转大还原1.0-beta.6.exe）

历史版本不可变（beta.6，测试台记账）：
  打包/发布一律**先写临时文件、再原子改名**，绝不在已存在的输出文件上原地重写。
  否则输出若被外部做成硬链接（例如 share\b3.exe → dist\SeedRecover-Portable.exe），
  一次重建就会把共享端的历史原件一起改掉（1.0.0.3 已因此丢失）。
"""
import importlib.util
import ctypes
import hashlib
import json
import os
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path


def _load_hygiene():
    path = os.path.join(os.path.dirname(os.path.abspath(__file__)),
                        'check-pack-hygiene.py')
    spec = importlib.util.spec_from_file_location('check_pack_hygiene', path)
    mod = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(mod)
    return mod


def _scratch():
    root = Path(__file__).resolve().parent.parent / 'temp' / 'scratch'
    root.mkdir(parents=True, exist_ok=True)
    return root


def _digest(path):
    with open(path, 'rb') as f:
        return hashlib.file_digest(f, 'sha256').hexdigest()


def check_size(path):
    """Official publication uses decimal MB, independent of Explorer's MiB display."""
    if os.path.getsize(path) >= 50_000_000:
        raise ValueError('portable must be < 50,000,000 bytes')


def _file_version(path):
    """Read PE fixed version, not a filename or a sidecar supplied by the caller."""
    api = ctypes.WinDLL('version', use_last_error=True)
    size_fn = api.GetFileVersionInfoSizeW
    size_fn.argtypes = [ctypes.c_wchar_p, ctypes.POINTER(ctypes.c_ulong)]
    size_fn.restype = ctypes.c_ulong
    get_fn = api.GetFileVersionInfoW
    get_fn.argtypes = [ctypes.c_wchar_p, ctypes.c_ulong, ctypes.c_ulong, ctypes.c_void_p]
    query_fn = api.VerQueryValueW
    query_fn.argtypes = [ctypes.c_void_p, ctypes.c_wchar_p,
                        ctypes.POINTER(ctypes.c_void_p), ctypes.POINTER(ctypes.c_uint)]
    n = size_fn(str(path), None)
    if not n:
        raise ValueError('missing PE version: %s' % path)
    buf = ctypes.create_string_buffer(n)
    ptr = ctypes.c_void_p()
    count = ctypes.c_uint()
    if not get_fn(str(path), 0, n, buf) or not query_fn(buf, '\\', ctypes.byref(ptr), ctypes.byref(count)) or count.value < 52:
        raise ValueError('unreadable PE version: %s' % path)
    fields = ctypes.cast(ptr, ctypes.POINTER(ctypes.c_uint32))
    if fields[0] != 0xFEEF04BD:
        raise ValueError('invalid PE version: %s' % path)
    ms, ls = fields[2], fields[3]
    return (ms >> 16, ms & 65535, ls >> 16, ls & 65535)


def _atomic_copy(src, dst):
    """复制到同目录临时名再原子改名：目标已存在时也不会原地截断旧 inode。"""
    # Publication must be on one volume; temporary artifacts remain in workspace.
    if os.path.splitdrive(os.path.abspath(dst))[0].lower() != os.path.splitdrive(str(_scratch()))[0].lower():
        raise ValueError('release and workspace scratch must be on the same volume')
    with tempfile.TemporaryDirectory(prefix='publish-', dir=_scratch()) as work:
        tmp = os.path.join(work, 'verified.exe')
        shutil.copyfile(src, tmp)
        if _digest(src) != _digest(tmp):
            raise ValueError('copy verification failed')
        os.replace(tmp, dst)


def publish(src, dst, expected, reader=_file_version):
    """Fixed RC filename: only a strictly newer internal version may replace it."""
    want = tuple(int(x) for x in expected.split('.'))
    if len(want) != 4 or reader(src) != want:
        raise ValueError('source PE version does not match version.json')
    if os.path.exists(dst):
        old = reader(dst)
        if old == want and _digest(src) == _digest(dst):
            return  # idempotent rerun, never in-place rewrite a historical hardlink
        if old >= want:
            raise ValueError('refusing same-version mismatch or downgrade: %s -> %s' % (old, want))
    _atomic_copy(src, dst)
    if reader(dst) != want or _digest(src) != _digest(dst):
        raise ValueError('published file verification failed')


def main():
    if len(sys.argv) not in (4, 5):
        print(__doc__)
        return 2
    stub, out, dist = sys.argv[1], sys.argv[2], sys.argv[3]
    release_dir = sys.argv[4] if len(sys.argv) == 5 else None

    exe = os.path.join(dist, 'x64', 'SeedRecover.exe')
    if not os.path.exists(exe):
        exe = os.path.join(dist, 'SeedRecover.exe')  # 32 位入口（无 x64 子目录时）
    if not os.path.exists(exe):
        print('portable-pack: SeedRecover.exe not found under %s' % dist)
        return 1

    # beta.9（测试台第三）：运行产物不许进包。dist 里的 restore-task.conf /
    # _seedre*.log / SeedRecover-status.txt / logs 都说明打包输入被运行过。
    bad = _load_hygiene().scan(dist)
    if bad:
        print('portable-pack: REFUSE: runtime artifact(s) in %s' % dist)
        for x in bad:
            print('  - ' + x)
        print('  hint: python tools/check-pack-hygiene.py --clean %s' % dist)
        return 1

    out_abs = os.path.abspath(out)
    # 先写临时文件：输出路径若与外部文件是硬链接，原子改名只会替换本条目录项，
    # 另一个链接仍指向旧 inode（历史版本字节不变）。
    work = tempfile.TemporaryDirectory(prefix='portable-pack-', dir=_scratch())
    tmp_out = os.path.join(work.name, 'packed.exe')
    try:
        r = subprocess.run([exe, 'pack-self', '--out', tmp_out, '--stub',
                            os.path.abspath(stub)])
        if r.returncode != 0 or not os.path.exists(tmp_out):
            print('portable-pack: pack-self failed (rc=%d)' % r.returncode)
            return 1
        try:
            check_size(tmp_out)
        except ValueError as e:
            print('portable-pack: REFUSE: ' + str(e))
            return 1
        os.replace(tmp_out, out_abs)
    finally:
        work.cleanup()
    size = os.path.getsize(out_abs)
    print('portable-pack: %s (%.1f MB)' % (out, size / 1048576.0))

    # Test the REAL writer/reader/child chain, not only a synthetic container.
    # Refuse to replace the user's fixed RC file if first launch/reuse fails.
    with open(os.path.join(dist, 'version.json'), 'r', encoding='utf-8') as f:
        ver = json.load(f)['version']
    smoke = subprocess.run([sys.executable, os.path.join(os.path.dirname(__file__),
                            'smoke-portable.py'), out_abs, '--version', ver])
    if smoke.returncode:
        print('portable-pack: REFUSE: actual portable smoke failed')
        return 1
    safety = subprocess.run([sys.executable, os.path.join(os.path.dirname(__file__),
                             'smoke-bootstrap-safety.py'), out_abs, '--version', ver])
    if safety.returncode:
        print('portable-pack: REFUSE: bootstrap safety smoke failed')
        return 1

    if release_dir:
        # 2026-11-14 命名规则：RC 期间文件名 = 内部四段（如 九转大还原1.0.0.79.exe），
        # 直到正式版；对外显示仍是 1.0 RCN。统一由 tools/version.py 派生，避免两套规则。
        sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
        import version as vmod
        zh = vmod.derive(vmod.read_macros())['filename']
        dst_zh = os.path.join(release_dir, zh)
        try:
            publish(out_abs, dst_zh, ver)
            print('portable-pack: released -> %s' % dst_zh)
        except (OSError, ValueError) as e:
            print('portable-pack: release copy FAILED: %s' % e)
            return 1
    return 0


if __name__ == '__main__':
    sys.exit(main())
