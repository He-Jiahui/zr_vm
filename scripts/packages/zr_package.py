"""Implementation of `zr add` and `zr install`. Does not run package code or git hooks."""
from contextlib import contextmanager
import base64
import hashlib
import json
import os
from pathlib import Path, PurePosixPath
import re
import shutil
import stat
import subprocess
import sys
import tempfile
import zipfile


class PackageError(Exception):
    pass


def obj(pairs):
    result = {}
    for k, v in pairs:
        if k in result: raise PackageError(f'duplicate key: {k}')
        result[k] = v
    return result


def load(path):
    return json.loads(path.read_text(encoding='utf-8'), object_pairs_hook=obj)


def write(path, data):
    fd, tmp = tempfile.mkstemp(prefix='.zr-', dir=path.parent)
    try:
        with os.fdopen(fd, 'w', encoding='utf-8') as f:
            json.dump(data, f, ensure_ascii=False, indent=2); f.write('\n')
        os.replace(tmp, path)
    finally:
        Path(tmp).unlink(missing_ok=True)


def digest(data):
    return 'sha256:' + base64.urlsafe_b64encode(hashlib.sha256(data).digest()).decode().rstrip('=')


def canonical(obj):
    return json.dumps(obj, ensure_ascii=False, sort_keys=True, separators=(',', ':')).encode()


def manifest(path):
    if path.is_file() and path.suffix == '.zrp': return path
    matches = sorted(path.glob('*.zrp'))
    if len(matches) != 1: raise PackageError(f'expected exactly one .zrp in {path}')
    return matches[0]


def safe_segment(s):
    # Reject names Windows normalizes differently, ADS, links and path separators.
    return s not in ('', '.', '..') and not any(c in s for c in '\\/:*?"<>|\0') and not s.endswith((' ','.')) and not re.fullmatch(r'(con|aux|nul|prn|com[1-9]|lpt[1-9])(?:\..*)?', s, re.I)


def copy_tree(source, dest, ignore):
    dest.mkdir(); inventory = []
    for directory, dirs, names in os.walk(source):
        rel = Path(directory).relative_to(source)
        dirs[:] = sorted(d for d in dirs if d not in ignore)
        for d in dirs:
            if not safe_segment(d) or (Path(directory)/d).is_symlink(): raise PackageError(f'unsupported directory {rel/d}')
            (dest/rel/d).mkdir()
        for f in sorted(names):
            if f in ignore: continue
            p = Path(directory)/f
            if not safe_segment(f) or not stat.S_ISREG(p.lstat().st_mode): raise PackageError(f'unsupported file {rel/f}')
            target = dest/rel/f; shutil.copyfile(p,target)
            h = hashlib.sha256()
            with target.open('rb') as fp:
                for chunk in iter(lambda: fp.read(1048576), b''): h.update(chunk)
            inventory.append(((rel/f).as_posix(), h.hexdigest()))
    return digest(canonical(sorted(inventory)))


def git_tree(ref, tmp):
    # Git may fetch only HTTPS, or file:// for explicitly local offline development.
    m = re.fullmatch(r'((?:https|file)://[^#\s]+?)(?:[#@]([A-Za-z0-9][A-Za-z0-9._/-]*))?',ref)
    if not m: raise PackageError('expected an HTTPS git URL or file:// URL, optionally followed by @revision')
    url, revision = m.groups(); revision = revision or 'HEAD'
    if '@' in url or '..' in revision or revision.startswith('-'): raise PackageError('unsupported git URL or revision')
    repo = tmp/'git'; work = tmp/'source'; work.mkdir(); repo.mkdir()
    env = {**os.environ,'GIT_TERMINAL_PROMPT':'0','GIT_CONFIG_NOSYSTEM':'1','GIT_CONFIG_GLOBAL':os.devnull}
    def git(*args, capture=False):
        return subprocess.run(['git','-c','protocol.allow=never','-c','protocol.https.allow=always','-c','protocol.file.allow=always','-c','core.hooksPath='+os.devnull,*args],cwd=repo,env=env,check=True,stdout=subprocess.PIPE if capture else subprocess.DEVNULL)
    git('init','-q'); git('fetch','-q','--no-tags','--depth=1','--',url,revision)
    commit=git('rev-parse','--verify','FETCH_HEAD^{commit}',capture=True).stdout.decode().strip()
    if not re.fullmatch('[0-9a-f]{40}|[0-9a-f]{64}',commit): raise PackageError('invalid git commit identity')
    listing=git('ls-tree','-r','-z',commit,capture=True).stdout
    for row in listing.split(b'\0'):
        if row and row.split(b' ',1)[0] not in (b'100644',b'100755'): raise PackageError('git dependency contains a symlink or submodule')
    bundle = tmp/'tree.zip'; git('archive','--format=zip','--output='+str(bundle),commit)
    with zipfile.ZipFile(bundle) as z:
        for item in z.infolist():
            path=PurePosixPath(item.filename)
            if path.is_absolute() or not all(safe_segment(s) for s in path.parts): raise PackageError('unsafe archive path')
            if item.is_dir(): continue
            dest=work.joinpath(*path.parts); dest.parent.mkdir(parents=True,exist_ok=True)
            with z.open(item) as f, dest.open('xb') as out: shutil.copyfileobj(f,out)
    return manifest(work),url+'#'+commit


def matches(requirement, version):
    if requirement in ('*',version): return True
    if not isinstance(requirement,str) or requirement[:1] not in ('~','^'): return False
    def triplet(s):
        if not re.fullmatch(r'\d+\.\d+\.\d+',s): raise PackageError('range requires a numeric three-part version')
        return tuple(map(int,s.split('.')))
    v, low = triplet(version), triplet(requirement[1:]); a,b,c=low
    high = (a,b+1,0) if requirement[0]=='~' else ((a+1,0,0) if a else ((0,b+1,0) if b else (0,0,c+1)))
    return low <= v < high


def local_source(path, root):
    p = Path(path); return manifest((root/p).resolve() if not p.is_absolute() else p.resolve())


def package(decl, root, cache, active, known, expected=None, key=None, git_root=None):
    with tempfile.TemporaryDirectory(prefix='zr-pkg-') as scratch:
        tmp=Path(scratch)
        provider = 'git' if 'git' in decl else 'path' if 'path' in decl else None
        if not provider: raise PackageError('use path or git dependencies; registries are not supported')
        if provider=='git': source,exact=git_tree(decl['git'],tmp); git_root=source.parent
        else: source=local_source(decl['path'],root); exact=decl['path']
        cfg=load(source); name='@'+str(cfg.get('name','')).lstrip('@'); version=cfg.get('version','0.0.0')
        if cfg.get('buildDependencies'): raise PackageError(f'{name}: buildDependencies are not supported by source package installation')
        if not re.fullmatch(r'@[A-Za-z_][A-Za-z0-9_]*',name) or not re.fullmatch(r'\d+\.\d+\.\d+(?:-[\w.-]+)?',version): raise PackageError(f'invalid package identity: {name} {version}')
        if key and key!=name: raise PackageError(f'{key}: resolved to {name}')
        if name in active: raise PackageError('dependency cycle: '+' -> '.join([*active,name]))
        if not matches(decl.get('version','*'),version): raise PackageError(f'{name}: version {version} does not satisfy {decl["version"]}')
        if git_root and source.parent!=git_root and git_root not in source.parents: raise PackageError('git dependency path escapes its checkout')
        if source.parent==cache or source.parent in cache.parents and source.parent==root and not active: raise PackageError('cannot add the current project as its own dependency')
        stage=tmp/'tree';stage.mkdir(); prefix=stage/'contents'
        binary=cfg.get('binary','bin'); src=cfg.get('source','src'); entry=cfg.get('entry','index')
        for field in (src,binary):
            if not isinstance(field,str) or not all(safe_segment(part) for part in field.split('/')): raise PackageError(f'{name}: unsafe package directory')
        content=copy_tree(source.parent,prefix,{'.git','.zr','.zrcache','bin',binary,'zr.lock'})
        childpins={}; refs={}; deps=cfg.get('dependencies',{})
        for child,d in sorted(deps.items()):
            # A nested git package cannot make a relative path point outside its fetched tree.
            if git_root and 'path' in d:
                candidate=(source.parent/d['path']).resolve()
                if candidate!=git_root and git_root not in candidate.parents: raise PackageError('dependency path escapes its git checkout')
            if 'git' in d and (not re.search(r'[#@](?:[0-9a-f]{40}|[0-9a-f]{64})$', d['git']) or (git_root and d['git'].startswith('file://'))): raise PackageError('nested git dependencies must pin a commit and cannot use local file transport from a fetched tree')
            _,pin,_=package(d,source.parent,cache,[*active,name],known,key=child,git_root=git_root if 'path' in d else None)
            childpins[child]=pin; refs['$'+child[1:]]={'version':pin['version'],'path':'../'+pin['transitiveIdentity'][7:]+'/package.zrp'}
        identity=digest(canonical([name,version,content,childpins])); pin={'version':version,'contentHash':content,'transitiveIdentity':identity,'provider':provider}
        if expected is not None and pin!=expected: raise PackageError(f'{name}: locked content or transitive dependency mismatch')
        if (name,version) in known and known[name,version]!=identity: raise PackageError(f'{name}@{version}: conflicting content')
        known[name,version]=identity
        projection={'name':name[1:],'version':version,'source':'contents/'+src,'binary':'contents/'+binary,'entry':entry,'dependencies':refs,'exports':cfg.get('exports',{'.':entry})}
        write(stage/'package.zrp',projection)
        dest=cache/identity[7:]
        if dest.is_symlink() or (dest/'contents').is_symlink() or (dest/'package.zrp').is_symlink(): raise PackageError(f'{name}: installed package may not be a symlink')
        if dest.exists():
            with tempfile.TemporaryDirectory(dir=tmp) as audit:
                if load(dest/'package.zrp')!=projection or copy_tree(dest/'contents',Path(audit)/'contents',set())!=content: raise PackageError(f'{name}: installed files differ from their content hash; remove the damaged directory and retry')
        else:
            publish=Path(tempfile.mkdtemp(prefix='.publish-',dir=cache))
            try:
                shutil.copytree(stage,publish/'package'); os.rename(publish/'package',dest)
            finally: shutil.rmtree(publish)
        return name,pin,exact


@contextmanager
def writer_lock(directory):
    path=directory/'package-writer.lock'
    if path.is_symlink(): raise PackageError('invalid package lock path')
    with path.open('a+b') as f:
        if os.name=='nt':
            import msvcrt
            if not f.tell(): f.write(b'0'); f.flush()
            f.seek(0);msvcrt.locking(f.fileno(),msvcrt.LK_LOCK,1)
        else:
            import fcntl
            fcntl.flock(f,fcntl.LOCK_EX)
        yield


def snapshot(path):
    return digest(canonical(load(path))) if path.exists() else None


def replay(project,lockpath,journal):
    if not journal.exists():return
    if journal.is_symlink(): raise PackageError('invalid package transaction path')
    txn=load(journal)
    for path,item in ((project,'project'),(lockpath,'lock')):
        if snapshot(path) not in (txn['old'][item],digest(canonical(txn[item]))):
            raise PackageError(f'{path.name} was edited during a pending package update')
    write(lockpath,txn['lock']);write(project,txn['project']);journal.unlink()


def main(argv):
    if not argv or argv[0] not in ('add','install') or (len(argv)!=2 if argv[0]=='add' else len(argv)!=1):
        print('invalid package arguments\nsee `zr help add` or `zr help install`',file=sys.stderr);return 2
    root=Path.cwd(); project=manifest(root); lockpath=root/'zr.lock'; cache=root/'.zr'/'deps'
    if project.is_symlink() or lockpath.is_symlink() or (root/'.zr').is_symlink() or cache.is_symlink(): raise PackageError('project, lock and cache paths must not be symlinks')
    cache.mkdir(parents=True,exist_ok=True)
    with writer_lock(cache.parent):
        try:
            with (cache.parent/'.gitignore').open('x') as f: f.write('*\n')
        except FileExistsError:pass
        journal=cache.parent/'package-transaction.json'
        replay(project,lockpath,journal)
        return operate(argv,root,project,lockpath,cache,journal)


def operate(argv,root,project,lockpath,cache,journal):
    cfg=load(project)
    if cfg.get('buildDependencies'): raise PackageError('buildDependencies must be resolved with the existing compile-tool workflow')
    if cfg.get('manifestVersion',1)<2:
        if cfg.get('dependencies') or cfg.get('references'): raise PackageError('migrate legacy dependency declarations to v2 first')
        cfg.update(manifestVersion=2);cfg.setdefault('version','0.0.0');cfg.setdefault('kind','application')
    deps=cfg.setdefault('dependencies',{});lock=load(lockpath) if lockpath.exists() else {'lockVersion':1,'dependencies':{}}
    if set(lock)!= {'lockVersion','dependencies'} or lock['lockVersion']!=1: raise PackageError('unsupported zr.lock shape')
    pins=lock['dependencies'];known={}
    if argv[0]=='install':
        if not lockpath.exists() or set(deps)!=set(pins):raise PackageError('zr.lock does not match declared dependencies')
        for name,decl in sorted(deps.items()):package(decl,root,cache,[],known,expected=pins[name],key=name)
    else:
        if set(deps)!=set(pins):raise PackageError('existing dependencies need a matching zr.lock before adding another')
        spec=argv[1];provider='git' if spec.startswith(('https://','file://')) else 'path'
        decl={provider:spec if provider=='git' else os.path.relpath(local_source(spec,root),root).replace(os.sep,'/')}
        name,pin,exact=package(decl,root,cache,[],known)
        # A successful add must leave a lock that install can replay as one graph.
        for other, existing in sorted(deps.items()):
            if other != name:
                package(existing,root,cache,[],known,expected=pins[other],key=other)
        deps[name]={'version':pin['version'],provider:exact};pins[name]=pin
        write(journal,{'old':{'project':snapshot(project),'lock':snapshot(lockpath)},'project':cfg,'lock':lock});replay(project,lockpath,journal)
    print(f'{len(deps)} direct dependencies installed');return 0

if __name__=='__main__':
    try: sys.exit(main(sys.argv[1:]))
    except (PackageError,ValueError,KeyError,OSError,TypeError,subprocess.SubprocessError) as error:
        print(f'zr package: {error}',file=sys.stderr);sys.exit(1)
