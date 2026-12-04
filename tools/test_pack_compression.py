#!/usr/bin/env python3
"""make check: the compressed packs give the game exactly the data the packs
of before gave it (docs/COMPRESION.md).

From the same sources, two sets of cartridge files are built: the old one
(pack_scene.py --legacy and pack_mission.py --format 4: run-pair chunks,
every page stored in its own pack) and the new one (LZ4 chunks, version 5
mission packs that take shared actor pages from another mission's pack). The
loader itself, src/scene_assets.c, is compiled for the host
(tools/test_pack_loader.c) and run over both; what it hands to the game,
table by table and page by page, is written out and must be byte-identical.

The cartridge's own packs (romfs/) are then loaded the same way: they must
load (every chunk decodes to its CRC, the packs a mission takes pages from
are the ones it was built against) and, if they are not what the sources
give now, a warning says to rebuild them (tools/build_packs.py).
"""
import filecmp,os,shutil,subprocess,sys
from pathlib import Path
ROOT=Path(__file__).resolve().parents[1]
sys.path.insert(0,str(ROOT/'tools'))
import build_packs
def run(*cmd):subprocess.run([str(c) for c in cmd],check=True)
def main():
    if not (ROOT/'romfs/scene.pack').exists() or not (ROOT/'filesystem/sprites.bin').exists():
        print('SKIP: pack compression test (no private data)');return
    host=ROOT/'build/host';old=host/'pack-old';new=host/'pack-new'
    for d in (old,new):
        shutil.rmtree(d,ignore_errors=True);d.mkdir(parents=True)
    # The Slugnoid pilots of characters 1..3 (pack_mission.py): both loaders write each character's actors.
    import pack_mission;from decode_level_script import Program
    riders=host/'riders.txt';riders.write_text(''.join(f'{c} {d:06x}\n' for d,c in sorted(pack_mission.rider_descriptors(Program('/home/user/roms/mslugx.zip')).items())))
    os.environ['MSX_RIDERS']=str(riders)
    cc=os.environ.get('HOST_CC','cc').split()+'-std=gnu11 -Wall -Wextra -Werror -Wno-unused-function -O1'.split()
    cc+=[f'-I{ROOT}/tools/host_n64',f'-I{ROOT}/src',str(ROOT/'tools/test_pack_loader.c')]
    run(*cc,f'-I{ROOT}/build','-o',host/'pack-loader')
    # Without the scene pack's sources (lost on 27-XI; romfs/ then holds the ROM 52 packs, possibly rewritten by
    # tools/pack_add_actors.py) only the cartridge's packs are loaded below.
    scene_sources=[ROOT/'filesystem'/n for n in ('marco.bin','soldier.bin','desert.bin','rest-native.json','mission1/map.json')]
    if not all(f.exists() for f in scene_sources):
        print('SKIP: old/new pack comparison (no sources of the packs: '+', '.join(str(f.relative_to(ROOT)) for f in scene_sources if not f.exists())+')')
        missions=None
    else:
        missions=compare(old,new,host,cc)
    cart_packs(host,new,missions)
def compare(old,new,host,cc):
    run(sys.executable,ROOT/'tools/pack_scene.py','--legacy',old)
    shutil.copyfile(ROOT/'romfs/scene.pack',new/'scene.pack')
    missions=build_packs.build(old,4,quiet=True);assert build_packs.build(new,5,quiet=True)==missions
    # The old scene.pack has its own chunk table (scene_meta.h); the rest of the header is the same file.
    run(*cc,f'-I{old}',f'-I{ROOT}/build','-o',host/'pack-loader-old')
    run(host/'pack-loader-old',old,host/'pack-old.txt');run(host/'pack-loader',new,host/'pack-new.txt')
    a=(host/'pack-old.txt').read_bytes();b=(host/'pack-new.txt').read_bytes()
    if a!=b:
        la=a.split(b'\n');lb=b.split(b'\n');i=next((i for i,(x,y) in enumerate(zip(la,lb)) if x!=y),min(len(la),len(lb)))
        sys.exit(f'FAIL: the compressed packs differ from the old ones at line {i+1} of build/host/pack-old.txt / pack-new.txt')
    sizes=lambda d:sum(f.stat().st_size for f in d.glob('*.pack'))
    print(f'PASS: scene.pack and missions {missions}: the loader gives the same {len(a)} bytes of tables, images and pages from the old packs ({sizes(old)} B) and the compressed ones ({sizes(new)} B)')
    return missions
def cart_packs(host,new,missions):
    # The cartridge's packs.
    cart=host/'pack-cart';shutil.rmtree(cart,ignore_errors=True);cart.mkdir()
    for f in (ROOT/'romfs').glob('*.pack'):os.symlink(f.resolve(),cart/f.name)
    run(host/'pack-loader',cart,host/'pack-cart.txt')
    print('PASS: romfs/ packs load (every chunk decodes to its CRC; each version 6 stage serves only the chosen character\'s pilots)')
    cell_phases(host/'pack-cart.txt')
    if missions is not None:
        stale=[f.name for f in sorted(new.glob('mission*.pack')) if not (ROOT/'romfs'/f.name).exists() or not filecmp.cmp(f,ROOT/'romfs'/f.name,shallow=False)]
        if stale:print('WARNING: '+', '.join(stale)+' in romfs/ are not what the sources give now: python3 tools/build_packs.py')
        else:print('PASS: romfs/ mission packs are the ones the sources give')
    for d in (host/'pack-old',new,cart):shutil.rmtree(d,ignore_errors=True)
    for f in ('pack-old.txt','pack-new.txt','pack-cart.txt','riders.txt'):(host/f).unlink(missing_ok=True)
def cell_phases(dump):
    # QA5 (ROM 56): every map cell's 8 images as the loader serves them
    # (scene_cell_phase) are the 8 ids of its record in the mission pack
    # (rebased to the stage's images), animated cells included: no pattern
    # stop. The pack lines are read in the loader's order (mission, stage).
    import struct
    loaded={};cur=None
    for line in dump.read_text().split('\n'):
        if line.startswith('mission ') and ' stage ' in line:
            w=line.split();cur=(int(w[1]),int(w[3]))
            if cur in loaded:cur=None   # the stage again (another character's pilots)
            else:loaded[cur]=[]
        elif line.startswith(('cell ','patch_cell ')) and cur:   # the stage's cells, then its patch cells
            loaded[cur].append(tuple(int(v) for v in line.rsplit('images=',1)[1].split(',')))
    total=animated=0
    for m in range(2,7):
        f=ROOT/'romfs'/f'mission{m}.pack'
        if not f.exists():continue
        d=f.read_bytes();stages=struct.unpack('>H',d[8:10])[0];at=48+128*stages
        for k in range(stages):
            st=d[48+128*k:48+128*k+128];first,count=struct.unpack('>II',st[12:20]);image_first=struct.unpack('>I',st[36:40])[0]
            got=loaded.get((m,k+1))
            if got is None or len(got)!=count:sys.exit(f'FAIL: mission {m} stage {k+1}: {0 if got is None else len(got)} cells dumped, {count} in the pack')
            for i in range(count):
                o=at+22*(first+i);ph=tuple((v-image_first)&0xffff for v in struct.unpack('>8H',d[o+6:o+22]))
                if got[i]!=ph:sys.exit(f'FAIL: mission {m} stage {k+1} cell {i}: loader images {got[i]}, pack {ph}')
                total+=1;animated+=len(set(ph))>1
    print(f'PASS: {total} map cells of the mission packs ({animated} animated) give the 8 images of their pack record in every phase')
if __name__=='__main__':main()
