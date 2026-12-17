#!/usr/bin/env python3
"""Incremental rebuild driver. Invoked by rebuild.sh; --dry-run prints only."""
import argparse
import json
import os
from pathlib import Path
import shlex
import subprocess
import sys

parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument('--dry-run', action='store_true')
parser.add_argument('--jobs', type=int, default=max(1, min(8, (os.cpu_count() or 4) // 2)))
a = parser.parse_args()
if a.jobs < 1:
    parser.error('--jobs must be positive')
os.chdir(Path(__file__).resolve().parent.parent)
tools = list(Path('ps3recomp/tools').glob('*.py'))
dirty = set()


def step(name, inputs, patterns, commands, parents=()):
    """Record the complete output set after success; detect deleted outputs too."""
    stamp = Path('work/.rebuild') / (name + '.json')
    inputs = [Path(p) for p in inputs] + [Path(__file__), Path('scripts/rebuild.sh')]
    try:
        outputs = [Path(p) for p in json.loads(stamp.read_text())]
        fresh = (outputs and all(p.is_file() for p in inputs + outputs)
                 and min(p.stat().st_mtime_ns for p in outputs + [stamp])
                 > max(p.stat().st_mtime_ns for p in inputs)
                 and not dirty.intersection(parents))
    except (OSError, ValueError):
        fresh = False
    if fresh:
        print('# skip ' + name, flush=True)
        return
    dirty.add(name)
    print('# ' + name, flush=True)
    for cmd in commands:
        print('+ ' + shlex.join(cmd), flush=True)
        if not a.dry_run:
            subprocess.run(cmd, check=True)
    if not a.dry_run:
        outputs = sorted({str(p) for pattern in patterns for p in Path('.').glob(pattern) if p.is_file()})
        if not outputs:
            raise RuntimeError('No outputs from ' + name)
        stamp.parent.mkdir(parents=True, exist_ok=True)
        stamp.write_text(json.dumps(outputs) + '\n')


def py(tool, *args):
    return [sys.executable, '-B', 'ps3recomp/tools/' + tool + '.py', *args]


IS_WIN = (sys.platform == 'win32')
relift_cmd = (
    [sys.executable, '-B', '-c',
     'import re,subprocess,sys;'
     'out=subprocess.check_output([sys.executable,"-B","ps3recomp/tools/spu_disasm.py","work/spu/spu_0003_at_01AA1200.elf"],text=True);'
     'rets=sorted({int(m.group(1),16)+0x2F04 for l in out.splitlines() for m in [re.match(r"^([0-9A-F]{8}):\\s+[0-9A-F]{8}\\s+(bisl|brsl|brasl|bisled)\\b",l,re.I)] if m});'
     'addrs=",".join("0x%05X"%a for a in rets);'
     'subprocess.run([sys.executable,"-B","ps3recomp/tools/build_spu_workloads.py","--images","work/spu","--lifted","work/spu-lifted","--out","work/spu-lifted/spu_workloads.c","--register-fn","acv_spu_register_all","--constructor","--title","acv","--extra-funcs","spu_0003_at_01AA1200="+addrs,"--relift"],check=True);'
     'subprocess.run([sys.executable,"-B","ps3recomp/tools/spu_lifter.py","--auto-functions","work/spu/spu_0000_at_01A06C00.elf","--symbol-prefix","spu_0000_at_01A06C00_","--native-hook","0x8768=spu_hook_inflate_ls","-o","work/spu-lifted/spu_0000_at_01A06C00"],check=True);'
     'subprocess.run([sys.executable,"-B","ps3recomp/tools/spu_lifter.py","--auto-functions","work/spu/spu_0001_at_01A20380.elf","--regions","--symbol-prefix","spu_0001_at_01A20380_","--bi-switch","0x5548=0x554C:43","--bi-switch","0x9230=0x9234:16","--bi-switch","0x11958=0x1195C:4","--bi-switch","0x12500=0x12504:4","--native-hook","0x6178=acv_hook_spu1_flush_rs0","--native-hook","0x6680=acv_hook_spu1_flush_rs","--native-hook","0x6E58=acv_hook_spu1_flush_fp","--native-hook","0x7638=acv_hook_spu1_flush_rs3","--native-hook","0x7928=acv_hook_spu1_flush_rs2","--native-hook","0x8128=acv_hook_spu1_flush_tex","--native-hook","0x8DA8=acv_hook_spu1_flush_vp_rt","--native-hook","0x9D50=acv_hook_spu1_flush_vp","--native-hook","0xA580=spu_hook_put_wait","--native-hook","0xA6F0=acv_hook_get_wait","--native-hook","0x12F90=acv_hook_jq_push","--native-hook","0x131E0=acv_hook_jq_trysync","--native-block","0x5420-0x5524=acv_hook_ring_fetch","--native-block","0x56E8-0x56F8=acv_hook_ring_post","-o","work/spu-lifted/spu_0001_at_01A20380"],check=True)']
    if IS_WIN else ['bash', 'scripts/relift_fmod_master.sh']
)

elf = 'work/game/EBOOT.elf'
step('loader', [elf, *tools], ['work/loader/*.json'], [py('ppu_loader', elf, '-o', 'work/loader')])
step('ppu', [elf, *tools, 'work/loader/EBOOT.functions.json', 'work/loader/EBOOT.imports.json'],
     ['work/recomp/*'], [py('ppu_lifter', elf, '--functions', 'work/loader/EBOOT.functions.json',
     '--hle-stubs', 'work/loader/EBOOT.imports.json', '--shadow-stack',
     '--native-hook', '0x0016BE94=acv_hook_ppu_memcpy', '--chunk-lines', '150000',
     '--output', 'work/recomp', '-j', str(a.jobs))], ['loader'])
step('spu-extract', [elf, *tools], ['work/spu/*.elf'], [py('extract_spu_images', elf, '-o', 'work/spu')])
step('spu-lift', [elf, *tools, 'scripts/relift_fmod_master.sh', *Path('work/spu').glob('*.elf')],
     ['work/spu-lifted/spu_workloads.c', 'work/spu-lifted/spu_*/*'],
     [py('build_spu_workloads', '--images', 'work/spu', '--lifted', 'work/spu-lifted',
         '--out', 'work/spu-lifted/spu_workloads.c', '--register-fn', 'acv_spu_register_all',
         '--constructor', '--title', 'acv', '--relift'), relift_cmd], ['spu-extract'])
for name, base in [('libsre', '0x30000000'), ('libspurs_jq', '0x30200000')]:
    root = 'work/' + name
    step(name + '-extract', ['work/firmware/' + name + '.prx', *tools], [root + '/*.*'],
         [py('lift_prx', 'work/firmware/' + name + '.prx', '--base', base, '-o', root)])
    # Read the TOC at execution time, including on a clean work directory.
    code = ('import json,subprocess; toc=json.load(open(' + repr(root + '/' + name + '_exports.json')
            + '))["toc"]; subprocess.run(' + repr(py('ppu_lifter', root + '/' + name + '_image.bin',
            '--raw', '--base', base, '--functions', root + '/' + name + '_functions.json',
            '--symbol-prefix', name + '_', '--output', root + '/lifted')) + ' + ["--toc",toc],check=True)')
    step(name + '-lift', [root + '/' + name + '_image.bin', root + '/' + name + '_functions.json',
         root + '/' + name + '_exports.json', *tools], [root + '/lifted/*'],
         [[sys.executable, '-B', '-c', code]], [name + '-extract'])
step('glue', ['scripts/gen_prx_glue.py', *Path('work/libsre').glob('*.*'), *Path('work/libspurs_jq').glob('*.*')],
     ['work/gen/prx_glue.c'], [[sys.executable, '-B', 'scripts/gen_prx_glue.py', '--out', 'work/gen/prx_glue.c',
     'libsre=work/libsre:0x30040000', 'libspurs_jq=work/libspurs_jq:0x30220000']], ['libsre-extract', 'libspurs_jq-extract'])
code = '''from pathlib import Path
p=Path('work/spu-jobs'); p.mkdir(parents=True,exist_ok=True)
b=Path('work/libspurs_jq/libspurs_jq_image.bin').read_bytes()[29184:29184+31488]
if len(b)!=31488: raise ValueError('short JobQueue policy module')
(p/'jq_pm.bin').write_bytes(b)
(p/'jobs.json').write_text('{"jq_pm":{"base":"0xA00","entry":"0xA00","fp_bytes":16384}}\\n')
'''
step('job-extract', ['work/libspurs_jq/libspurs_jq_image.bin'], ['work/spu-jobs/jq_pm.bin', 'work/spu-jobs/jobs.json'],
     [[sys.executable, '-B', '-c', code]], ['libspurs_jq-extract'])
step('job-lift', ['scripts/build_spu_jobs.py', *tools, 'work/spu-jobs/jq_pm.bin', 'work/spu-jobs/jobs.json'],
     ['work/spu-lifted/jq_pm/*', 'work/spu-lifted/jobmods_register.c'],
     [[sys.executable, '-B', 'scripts/build_spu_jobs.py']], ['job-extract'])
cmake_cmd = [
    'cmake', '-S', 'port', '-B', 'build', '-G', 'Ninja', '-DCMAKE_BUILD_TYPE=Release',
    '-DPS3RECOMP_DIR=' + str(Path('ps3recomp').resolve()),
    '-DRECOMP_DIR=' + str(Path('work/recomp').resolve()),
]
if IS_WIN:
    cmake_cmd += ['-DCMAKE_C_COMPILER=clang-cl', '-DCMAKE_CXX_COMPILER=clang-cl']
else:
    cmake_cmd += [
        '-DCMAKE_C_COMPILER=clang', '-DCMAKE_CXX_COMPILER=clang++',
        '-DPS3RECOMP_RSX_D3D12_VKD3D=ON', '-DPS3RECOMP_RSX_VULKAN=ON',
        '-DPS3RECOMP_FFMPEG_RUNTIME=ON',
    ]
step('configure', [*Path('port').rglob('CMakeLists.txt'), *Path('ps3recomp').rglob('CMakeLists.txt')],
     ['build/build.ninja', 'build/CMakeCache.txt'], [cmake_cmd], tuple(dirty))
# Ninja performs its own dependency checks, including headers and runtime edits.
print('+ ' + shlex.join(['ninja', '-C', 'build', '-j', str(a.jobs)]), flush=True)
if not a.dry_run:
    subprocess.run(['ninja', '-C', 'build', '-j', str(a.jobs)], check=True)
