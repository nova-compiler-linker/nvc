"""Check real semantic declarations; NVLD integration is exercised separately."""
import json
import os
import pathlib
import subprocess
import sys
import tempfile

compiler=sys.argv[1]
with tempfile.TemporaryDirectory(prefix='nvc-abi-') as temporary:
    root=pathlib.Path(temporary)
    main=root/'app.nova';helper=root/'helper.nova'
    helper.write_text('class box { public { value:int; function __constructor__(x:int) { value=x; } function get() -> int { return value; } } } function answer() -> int { return 42; }')
    main.write_text('function main() -> int { let b=helper::box(42); println("hello"); return b.get()+helper::answer(); }')
    ir=root/'app.ll';record=root/'app.json'
    base=[compiler,'--target','x86_64-unknown-linux-gnu','--package','demo',
        '--abi-declarations',str(record),'--abi-package-origin','local:abi-test',
        '--abi-package-version','1.0.0','-o',str(ir)]
    def run(options=(),sources=(main,helper),expected=0):
        result=subprocess.run([*base,*options,*map(str,sources)],text=True,capture_output=True)
        assert result.returncode==expected,(result.stdout,result.stderr)
        return result
    run(expected=1) # One independent module per ABI object is mandatory.
    assert not ir.exists() and not record.exists()
    run(['--primary-module','absent'],expected=1)
    run(['--primary-module','demo::app','--entrypoint'])
    value=json.loads(record.read_text());extension=value['extensions']['nvc-2.0-static-link']
    assert extension['module']=='app' and extension['entry']['id']['module']=='app'
    assert all(e['identity']['module']=='app' for e in value['provides'])
    needs=value['needs']
    assert any(e['identity']['name']=='answer' and e['identity']['module']=='helper' for e in needs)
    layout=next(e['contract'] for e in needs if e['identity']['kind']=='class-layout')
    assert layout['size']>=16 and layout['vptr-offset']==0 and layout['vtable-header-bytes']==24
    assert layout['fields'][0]['offset']>=8 and layout['slots']
    assert any(u['operation']=='allocation' for u in extension['uses'])
    assert any(u['operation']=='virtual-call' and isinstance(u['member'],int) for u in extension['uses'])
    assert any(u['operation']=='direct-call' and u['id']['name']=='answer' for u in extension['uses'])
    assert all(u['location']['path']==str(main) for u in extension['uses'] if u['location'])
    runtime={r['symbol']:r['physical'] for r in extension['runtime-requirements']}
    assert '__nova_rt_v1_write' in runtime and runtime['__nova_rt_v1_write']['result']['type']=='void'
    old=record.read_bytes();run(['--primary-module','app','--entrypoint']);assert record.read_bytes()==old
    run(['--primary-module','app','--entrypoint','--pass','strip-dead-prototypes','--pass','globaldce']);assert record.read_bytes()==old
    run(['--primary-module','helper'])
    library=json.loads(record.read_text());assert library['extensions']['nvc-2.0-static-link']['entry'] is None
    assert all(e['identity']['module']=='helper' for e in library['provides'])
    assert any(e['identity']['kind']=='class-layout' for e in library['provides'])
    # Hardlink outputs must never truncate source or other artifacts.
    alias=root/'alias.ll';os.link(main,alias);before=main.read_bytes()
    run(['--primary-module','app','-o',str(alias)],expected=2)
    assert main.read_bytes()==before
    run(['--primary-module','app','--abi-declarations',str(ir)],expected=2)
    run(['--primary-module','app','--abi-package-origin',''],expected=2)
    math=root/'math-user.nova'
    math.write_text('import math; function main() -> int { if math::PI<math::E { return 1; } return math::abs(-42)+int(math::sin(0.0)+math::cos(0.0)+math::sqrt(4.0)+math::abs(-1.5)); }')
    run(['--entrypoint'],sources=(math,))
    record_=json.loads(record.read_text())
    math_needs=[e for e in record_['needs'] if e['identity']['package']=='math']
    assert {e['identity']['name'] for e in math_needs}=={'PI','E','abs','sin','cos','sqrt'}
    assert all(e['identity']['module']=='math' and e['contract']['symbol'].startswith(('_NV4math4math','_NVG4math4math')) for e in math_needs)
    abs_params=[e['identity']['params'][0]['type'] for e in math_needs if e['identity']['name']=='abs']
    assert sorted(abs_params)==['float','int']
    original=record.read_bytes()
    math.write_text('import math; function main() -> int { math::PI=0.0; return 0; }')
    run(['--entrypoint'],sources=(math,),expected=1)
    assert record.read_bytes()==original
print('real module identities, frozen layouts, uses, Runtime signatures and rejection checks passed')
