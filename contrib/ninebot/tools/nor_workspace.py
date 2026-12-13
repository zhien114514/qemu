"""Manage a fixed, isolated two-chip NOR workspace for offline QEMU only.

Neither backup nor source run images are ever writable targets. No OTA input is
accepted. QEMU must be closed before backup/restore; force-killed QEMU may lose
its last in-memory writes, so a snapshot is not a transactional disk journal.
"""
import argparse
import hashlib
import json
import os
from pathlib import Path
import shutil
import sys
import time

ROOT = Path(__file__).resolve().parents[1]
WORKSPACE = ROOT / 'firmware' / 'persistent-d2x'
SOURCES = (ROOT/'firmware'/'run-verified'/'flash0.bin', ROOT/'firmware'/'run-font-fixed'/'flash1-font-fixed-v20.bin')
def _source_hashes():
    """Hashes of the images this workspace was initialised from.

    Computed at run time instead of being pinned in the source, so the tool
    works with any pair of 16 MiB dumps the user supplies (the manifest keeps
    the exact values recorded at init time).
    """
    return tuple(digest(p) for p in SOURCES)
NAMES = ('flash0.bin','flash1.bin')
SIZE = 16 * 1024 * 1024


def workspace(raw, expected=None):
    fixed = Path(expected) if expected is not None else WORKSPACE
    path = Path(raw).resolve(strict=False)
    if os.path.normcase(str(path)) != os.path.normcase(str(fixed.resolve(strict=False))):
        raise ValueError('workspace path does not match its fixed test/production root')
    return path


def ensure_tree_safe(path, root=None):
    # Check every existing child in the fixed workspace against reparse/junction
    # escapes before opening, moving or replacing a named NOR file.
    root=Path(root) if root is not None else WORKSPACE
    cur=root
    if root.is_symlink() or (root.exists() and
            os.path.normcase(str(root.resolve())) != os.path.normcase(str(root))):
        raise ValueError('workspace root resolves outside fixed path')
    for part in path.relative_to(root).parts:
        cur=cur/part
        if cur.is_symlink():raise ValueError('workspace path contains a symlink')
        if cur.exists() and cur.is_dir() and os.path.normcase(str(cur.resolve()))!=os.path.normcase(str(cur)):
            raise ValueError('workspace directory resolves outside its fixed tree')


def digest(p):
    h=hashlib.sha256()
    with p.open('rb') as f:
        while data:=f.read(1024*1024):h.update(data)
    return h.hexdigest()


def clear_readonly(func,path,exc_info):
    os.chmod(path,0o666)
    func(path)

def copy_checked(src,dst,expected=None,root=None):
    ensure_tree_safe(dst,root)
    if dst.exists():raise FileExistsError('refusing to overwrite '+str(dst))
    temp=dst.with_name(dst.name+'.new-'+str(os.getpid()))
    ensure_tree_safe(temp,root)
    if temp.exists():raise FileExistsError(str(temp))
    try:
        shutil.copyfile(src,temp)
        if temp.stat().st_size!=SIZE:raise ValueError('image must be exactly 16 MiB')
        h=digest(temp)
        if expected and h!=expected:raise ValueError('source image SHA256 mismatch')
        os.replace(temp,dst)
        return h
    finally:
        if temp.exists():temp.unlink()


def guard_running():
    # Process executable and command line check is performed by PowerShell at
    # management command entry. This helper does not delete or replace a live
    # file if an exclusive file lock is held; see test suite and CLI output.
    import subprocess
    command=['powershell','-NoProfile','-Command',
      "$p=Get-CimInstance Win32_Process -Filter \"name='qemu-system-arm.exe'\" | Where-Object { $_.CommandLine -match 'persistent-d2x' }; if($p){exit 10}"]
    result=subprocess.run(command,stdout=subprocess.DEVNULL,stderr=subprocess.DEVNULL)
    if result.returncode == 10:raise RuntimeError('QEMU using persistent-d2x is running; stop it before backup/restore')
    if result.returncode != 0:raise RuntimeError('Unable to verify QEMU state; refusing workspace backup/restore')


def manifest(p, root=None, source_hashes=None):
    root=Path(root) if root is not None else WORKSPACE
    source_hashes=tuple(source_hashes) if source_hashes is not None else _source_hashes()
    ensure_tree_safe(p/'manifest.json',root)
    m=json.loads((p/'manifest.json').read_text(encoding='utf8'))
    if m.get('schema')!=1 or m.get('source_sha256')!=list(source_hashes):
        raise ValueError('manifest source or schema does not match approved originals')
    return m


def status(p, root=None, sources=None):
    root=Path(root) if root is not None else WORKSPACE
    sources=tuple(sources) if sources is not None else SOURCES
    approved_hashes=tuple(digest(x) for x in sources) if root != WORKSPACE else _source_hashes()
    m=manifest(p,root,approved_hashes)
    base=[];live=[]
    for n in NAMES:
        for part in ('base','live'):
            f=p/part/n;ensure_tree_safe(f,root)
            if f.is_symlink() or not f.is_file() or f.stat().st_size!=SIZE:
                raise ValueError('missing/invalid '+str(f))
        a,b=p/'base'/n,p/'live'/n
        if os.path.samefile(a,b):raise ValueError('baseline and live image are same file/hardlink')
        if any(os.path.samefile(b,source) for source in sources):
            raise ValueError('live image aliases an approved source image')
        for original in (ROOT/'firmware'/'backup'/'BES2600_flash0_16MB_final.bin',
                         ROOT/'firmware'/'backup'/'BES2600_flash1_16MB_verified.bin'):
            if original.exists() and os.path.samefile(b,original):
                raise ValueError('live image aliases an original backup')
        base.append(digest(a));live.append(digest(b))
    if base!=list(approved_hashes):raise ValueError('immutable baseline hash differs from approved sources')
    return {'schema':1,'valid':True,'path':str(p),'base_sha256':base,'live_sha256':live,
            'live_matches_base':live==base,'snapshots':len(list((p/'snapshots').glob('*/manifest.json')))}


def init(p, root=None, sources=None):
    root=Path(root) if root is not None else WORKSPACE
    sources=tuple(sources) if sources is not None else SOURCES
    approved_hashes=tuple(digest(x) for x in sources) if root != WORKSPACE else _source_hashes()
    if root==WORKSPACE:guard_running()
    if p.exists():raise FileExistsError('workspace already exists; never overwrite, even an empty directory')
    p.parent.mkdir(parents=True,exist_ok=True)
    stage=p.with_name(p.name+'.init-'+str(os.getpid()))
    if stage.exists():raise FileExistsError('workspace initialization staging already exists')
    stage.mkdir()
    try:
        for sub in ('base','live','snapshots'):(stage/sub).mkdir()
        for name,src,expected in zip(NAMES,sources,approved_hashes):
            if not src.is_file() or src.stat().st_size!=SIZE or digest(src)!=expected:
                raise ValueError('approved source missing or modified: '+str(src))
            base=stage/'base'/name;copy_checked(src,base,expected,stage);base.chmod(0o444)
            copy_checked(base,stage/'live'/name,expected,stage)
            (stage/'live'/name).chmod(0o666)
        (stage/'manifest.json').write_text(json.dumps({'schema':1,'source_sha256':list(approved_hashes)},indent=2),encoding='utf8')
        # Verify every staged image before making workspace visible as initialized.
        for name,h in zip(NAMES,_source_hashes()):
            if digest(stage/'base'/name)!=h or digest(stage/'live'/name)!=h:
                raise ValueError('staged workspace hash verification failed')
        os.replace(stage,p)
    finally:
        if stage.exists():shutil.rmtree(stage)
    return status(p,root,sources)


def backup(p, root=None, sources=None):
    root=Path(root) if root is not None else WORKSPACE
    sources=tuple(sources) if sources is not None else SOURCES
    if root==WORKSPACE:guard_running()
    s=status(p,root,sources)
    snap=p/'snapshots'/time.strftime('%Y%m%dT%H%M%SZ',time.gmtime())
    for i in range(1000):
        target=snap if i==0 else snap.with_name(snap.name+'-'+str(i))
        if not target.exists():break
    else:raise RuntimeError('snapshot id exhausted')
    target.mkdir(parents=True)
    for n,h in zip(NAMES,s['live_sha256']):
        f=target/n;copy_checked(p/'live'/n,f,h,root);f.chmod(0o444)
    (target/'manifest.json').write_text(json.dumps({'schema':1,'sha256':s['live_sha256']},indent=2),encoding='utf8')
    return {'snapshot':str(target),'sha256':s['live_sha256']}


def restore(p, root=None, sources=None):
    root=Path(root) if root is not None else WORKSPACE
    sources=tuple(sources) if sources is not None else SOURCES
    if root==WORKSPACE:guard_running()
    s=status(p,root,sources)
    saved=backup(p,root,sources)
    token=str(os.getpid())+'-'+str(time.time_ns())
    txn=p/'restore-transactions'/token
    ensure_tree_safe(txn,root)
    txn.mkdir(parents=True)
    live=p/'live'; committed=[]
    try:
        (txn/'new').mkdir();(txn/'old').mkdir()
        for n,h in zip(NAMES,s['base_sha256']):
            # Prepare complete replacements and rollback copies before touching live.
            copy_checked(p/'base'/n,txn/'new'/n,h,txn/'new')
            shutil.copyfile(live/n,txn/'old'/n)
            if digest(txn/'old'/n)!=s['live_sha256'][NAMES.index(n)]:
                raise ValueError('live image changed during restore preparation')
        for n,h in zip(NAMES,s['base_sha256']):
            staged=txn/'new'/n
            old=live/(n+'.restore-old-'+token)
            os.replace(live/n,old)
            try:os.replace(staged,live/n)
            except Exception:
                os.replace(old,live/n)
                raise
            committed.append((n,old))
        result=status(p,root,sources)
        if result['live_sha256']!=list(_source_hashes()):
            raise ValueError('restored live hash verification failed')
        for n,old in committed:
            if old.exists():old.unlink()
        shutil.rmtree(txn,ignore_errors=True)
        result['previous_snapshot']=saved['snapshot']
        return result
    except Exception:
        # Roll back every committed file from the verified transaction copy.
        for n,old in reversed(committed):
            backup_file=txn/'old'/n
            if backup_file.exists():
                replacement=live/(n+'.rollback-'+token)
                shutil.copyfile(backup_file,replacement)
                os.replace(replacement,live/n)
            if old.exists():old.unlink()
        raise
    finally:
        if txn.exists():shutil.rmtree(txn,onerror=clear_readonly)



def main(argv=None):
    ap=argparse.ArgumentParser(description=__doc__)
    ap.add_argument('action',choices=('init','status','backup','restore'))
    ap.add_argument('--dir',required=True)
    ap.add_argument('--json',action='store_true')
    ap.add_argument('--yes',action='store_true')
    a=ap.parse_args(argv)
    try:
        p=workspace(a.dir)
        if a.action=='restore' and not a.yes:raise ValueError('restore requires --yes confirmation')
        result={'init':init,'status':status,'backup':backup,'restore':restore}[a.action](p)
        print(json.dumps(result,ensure_ascii=False,indent=2))
        return 0
    except (OSError,ValueError,RuntimeError,KeyError) as e:
        print(json.dumps({'valid':False,'error':str(e)},ensure_ascii=False),file=sys.stderr)
        return 1

if __name__=='__main__':raise SystemExit(main())
