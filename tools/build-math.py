#!/usr/bin/env python3
"""Build the fixed GNU math object from the compiler's shared interface table."""
import argparse
import hashlib
import json
import pathlib
import re
import subprocess
import sys


def main():
    parser=argparse.ArgumentParser(description=__doc__)
    for name in ['cxx','sysroot','gcc-version','nvld-object-bind','runtime-interface','work-dir','output','package-origin','package-version']:
        parser.add_argument('--'+name,required=True)
    args=parser.parse_args()
    root=pathlib.Path(__file__).resolve().parent.parent
    source=root/'packages/math/Math.cpp';table=root/'include/nova/Std/Math.def';header=root/'include/nvc/runtime/ABI.h'
    interface=pathlib.Path(args.runtime_interface).resolve();output=pathlib.Path(args.output).resolve()
    for protected in [source,table,header,interface,pathlib.Path(__file__).resolve(),pathlib.Path(args.cxx).resolve(),pathlib.Path(args.nvld_object_bind).resolve()]:
        if output==protected or (output.exists() and output.samefile(protected)):
            raise ValueError('output aliases a producer input')
    runtime=json.loads(interface.read_text())
    if runtime['header-digest']!='sha256:'+hashlib.sha256(header.read_bytes()).hexdigest():
        raise ValueError('Runtime interface does not match the shared C declarations')
    trap=[e for e in runtime['provides'] if e['contract']['symbol']=='__nova_trap']
    if len(trap)!=1:raise ValueError('shared Runtime interface must provide exactly one trap')
    target={'profile':'x86_64-linux-gnu','os':'linux','arch':'x86_64','environment':'gnu','cpu-features':[],
        'minimum-os':'4.19','minimum-libc':'2.36','abi':'nvc-nova-2.0-elf-v1',
        'runtime':{'family':'nova-runtime-v1','minimum-version':'1.0.0'}}
    provides=[]
    for line in table.read_text().splitlines():
        if not line.strip() or line.lstrip().startswith('//'):continue
        match=re.fullmatch(r'NOVA_MATH_(INT1|FLOAT1|FLOAT2|CONSTANT)\((\w+),\s*(\w+),\s*"([^"]+)",\s*([^()]+)\)',line)
        if not match:raise ValueError('unsupported math interface row: '+line)
        kind,name,bridge,symbol,implementation=match.groups()
        identity={'kind':'storage' if kind=='CONSTANT' else 'function','package':'math','module':'math','owner':None,'name':name}
        if kind=='CONSTANT':
            contract={'symbol':symbol,'type':'float','size':8,'alignment':8,'writable':False}
        else:
            logical='int' if kind=='INT1' else 'float';physical='i32' if kind=='INT1' else 'double'
            params=[{'mode':'value','type':logical} for _ in range(2 if kind=='FLOAT2' else 1)]
            identity.update(execution='sync',params=params)
            contract={'symbol':symbol,'cc':'sysv-amd64','execution':'sync','receiver':None,'params':params,
                'result':{'mode':'value','type':logical},'physical':{'params':[{'type':physical,'attributes':[]} for _ in params],
                'result':{'type':physical,'attributes':[]}}}
        provides.append({'identity':identity,'contract':contract})
    record={'schema':1,'requires':['nvc-2.0-static-link'],'abi':target['abi'],'target':target,'runtime':target['runtime'],
        'package':{'origin':args.package_origin,'namespace':'math','name':'math','version':args.package_version},
        'series':'v1','variant':'default','interface-digests':[],'provides':provides,'needs':[],'initialization':[],
        'extensions':{'nvc-2.0-static-link':{'semantic-baseline':'nova-2.0-2026-10-15','triple':'x86_64-unknown-linux-gnu',
        'data-layout':'e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-f80:128-n8:16:32:64-S128','module':'math','entry':None,'uses':[],
        'runtime-requirements':[{'symbol':'__nova_trap','physical':trap[0]['contract']['physical']}]}}}
    work=pathlib.Path(args.work_dir).resolve();work.mkdir(mode=0o700)
    metadata=work/'math.abi.json';metadata.write_text(json.dumps(record,ensure_ascii=False)+'\n')
    sysroot=pathlib.Path(args.sysroot).resolve();gcc=args.gcc_version
    command=[args.cxx,'--target=x86_64-unknown-linux-gnu','--sysroot='+str(sysroot),'-nostdinc++']
    for include in [sysroot/'usr/include/c++'/gcc,sysroot/'usr/include/x86_64-linux-gnu/c++'/gcc,
                    sysroot/'usr/include/c++'/gcc/'backward',sysroot/'usr/include/x86_64-linux-gnu']:
        command+=['-isystem',str(include)]
    obj=work/'math.o'
    subprocess.run([*command,'-I'+str(root/'include'),'-std=c++17','-O2','-fno-pie','-ffunction-sections','-fdata-sections',
        '-c',str(source),'-o',str(obj)],check=True)
    result=subprocess.run([args.nvld_object_bind,'--declarations','--runtime-interface',str(interface),str(obj),str(metadata),str(output)],check=True,capture_output=True,text=True)
    print(result.stdout,end='')


if __name__=='__main__':
    try:main()
    except (OSError,ValueError,KeyError,subprocess.SubprocessError) as error:
        print('math package build failed: '+str(error),file=sys.stderr);sys.exit(2)
