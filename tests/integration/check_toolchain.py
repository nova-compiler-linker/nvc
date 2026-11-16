"""Subprocess/CLI regression using explicit test doubles, not an ELF validation."""
import json
import os
import pathlib
import subprocess
import sys
import tempfile

if os.name!='posix':
    print('POSIX process orchestration check skipped on this host');sys.exit(0)
import fcntl
compiler=sys.argv[1]
with tempfile.TemporaryDirectory(prefix='nvc toolchain ') as temporary:
    root=pathlib.Path(temporary)
    app=root/'app.nova';helper=root/'helper.nova'
    app.write_text('function main() -> int { return helper::answer(); }')
    helper.write_text('function answer() -> int { return 42; }')
    def tool(name,body):
        path=root/name
        path.write_text('#!'+sys.executable+'\nimport sys,pathlib,json\na=sys.argv[1:]\n'+body)
        path.chmod(0o700);return path
    backend=tool('backend ; $literal',"pathlib.Path(a[a.index('--output')+1]).write_bytes(b'TEST OBJECT')\n")
    binder=tool('binder ; $literal',"assert a[0]=='--declarations' and a[1]=='--runtime-interface'\nassert json.loads(pathlib.Path(a[4]).read_text())['extensions']['nvc-2.0-static-link']['module'] in ['app','helper']\npathlib.Path(a[5]).write_bytes(pathlib.Path(a[3]).read_bytes())\nprint(json.dumps({'status':'ok'}))\n")
    linker=tool('linker ; $literal',"assert a.count('--application')==2\nif '--check-output' in a: print(json.dumps({'status':'ok'}));sys.exit(0)\npathlib.Path(a[a.index('--output')+1]).write_bytes(b'TEST IMAGE')\nprint(json.dumps({'status':'ok','test-double':True}))\n")
    sdk=root/'sdk.json';sdk.write_text('{}');interface=root/'runtime.json';interface.write_text('{}')
    output=root/'program';temps=root/'saved'
    base=[compiler,'--emit=exe','--target','x86_64-unknown-linux-gnu','--package','demo',
        '--abi-package-origin','local:test','--abi-package-version','1.0.0','--backend',str(backend),
        '--nvld-object-bind',str(binder),'--nvld-compiler-link',str(linker),'--sdk',str(sdk),
        '--runtime-interface',str(interface),'-o',str(output),str(app),str(helper)]
    def run(args=(),expected=0):
        result=subprocess.run([*base,*args],text=True,capture_output=True)
        assert result.returncode==expected,(result.stdout,result.stderr)
        return result
    result=run(['--save-temps',str(temps)])
    assert json.loads(result.stdout)=={'status':'ok','test-double':True}
    assert output.read_bytes()==b'TEST IMAGE'
    artifacts=[json.loads(p.read_text()) for p in sorted(temps.glob('*.abi.json'))]
    assert len(artifacts)==2
    assert sum(v['extensions']['nvc-2.0-static-link']['entry'] is not None for v in artifacts)==1
    run(['--save-temps',str(temps)],2) # Never overwrite an existing scratch tree.
    run(['--link-map',str(app)],2)
    before=app.read_bytes();run(['-o',str(app)],2);assert app.read_bytes()==before
    alias=root/'source-alias';os.link(app,alias);run(['-o',str(alias)],2);assert app.read_bytes()==before
    run(['--emit=ir'],2)
    persistent=root/'persistent'
    run(['--build-directory',str(persistent)])
    assert len(list(persistent.glob('module-*.bound.o')))==2
    assert not list(persistent.glob('nvc-link-*'))
    before_objects={p.name:p.read_bytes() for p in persistent.glob('module-*.bound.o')}
    run(['--build-directory',str(persistent)])
    assert before_objects=={p.name:p.read_bytes() for p in persistent.glob('module-*.bound.o')}
    with (persistent/'.nvc-build.lock').open('rb') as lock:
        fcntl.flock(lock,fcntl.LOCK_EX|fcntl.LOCK_NB)
        run(['--build-directory',str(persistent)],2)
    run(['--build-directory',str(persistent),'--save-temps',str(root/'other')],2)
    alias_dir=root/'alias-dir';alias_dir.symlink_to(persistent,target_is_directory=True)
    run(['--build-directory',str(alias_dir)],2)
    # Stable objects cannot overwrite a source through a physical alias.
    slot=persistent/'module-0.bound.o';slot.unlink();os.link(app,slot)
    run(['--build-directory',str(persistent)],2);assert app.read_bytes()==before
    # Failed tools preserve the old primary and carry their machine response.
    backend.write_text('#!'+sys.executable+'\nimport sys\nprint("fixture backend failed")\nsys.exit(9)\n')
    result=run(expected=2)
    assert 'fixture backend failed' in result.stderr and output.read_bytes()==b'TEST IMAGE'
print('per-module orchestration, literal process arguments and failure preservation passed (test doubles)')
