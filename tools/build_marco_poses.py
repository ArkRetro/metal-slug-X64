#!/usr/bin/env python3
"""Convert verified Marco descriptors to anchored CI4 chunks, at most 2 KiB TMEM.

Only local assets are written. Metadata retains source tags as provenance;
none of these tags is ever an executable address in the N64 renderer.
"""
import argparse,hashlib,json,struct,subprocess,zlib
from pathlib import Path
from PIL import Image
from export_vehicle import program
from export_marco import palette_rgb
from mission_tiles import decode
ROOT=Path(__file__).resolve().parents[1]
def main():
 p=argparse.ArgumentParser(description=__doc__);p.add_argument('capture',type=Path);p.add_argument('--audit',type=Path);p.add_argument('--extra-audit',type=Path,action='append',default=[]);p.add_argument('--rom',type=Path,required=True);p.add_argument('--mksprite',type=Path,required=True);p.add_argument('--extra-profile-min-uses',type=int,default=0,help='palette profiles of the extra audits seen in fewer frames (fades, flashes) are left out');p.add_argument('--name-palette',action='append',default=[],help='NAME=W1,W2,..: #define MARCO_PALETTE_NAME for the profile whose colours 1.. start with these words');p.add_argument('--out-dir',type=Path,default=ROOT,help='where build/ and romfs/marco are written (default: this tree)');p.add_argument('--base-meta',type=Path,help='an earlier marco_pose_meta.h whose captures are not all on disk: its descriptors join the audits\', its palettes (and their names) are kept as they are; the poses are converted again from the ROM');a=p.parse_args();OUT=a.out_dir
 audit_path=a.audit or a.capture/'audit.json';audit=json.loads(audit_path.read_text());assert audit['status']=='PASS'
 sha=lambda p:hashlib.sha256(p.read_bytes()).hexdigest()
 assert all(sha(a.capture/n)==h for n,h in audit['provenance'].items()),'Preserve audited source capture'
 extra_audits=[]
 for path in a.extra_audit:
  extra=json.loads(path.read_text());assert extra['status']=='PASS'
  assert all(sha(path.parent/n)==h for n,h in extra['provenance'].items()),'Preserve additional audited capture'
  # The descriptors are read from the ROM (physical cartridge offsets), not
  # from the capture: the fixed program must be the same; the bank window a
  # capture dumped may be another (Mission 6, w6d2).
  assert extra['provenance']['program-fixed.bin']==audit['provenance']['program-fixed.bin']
  extra_audits.append(dict(path=str(path),sha256=sha(path)))
  audit['descriptor_addresses']=sorted(set(audit['descriptor_addresses'])|set(extra['descriptor_addresses']))
  audit.setdefault('palette_profiles',[]).extend(x for x in extra.get('palette_profiles',[]) if x['frame_uses']>=a.extra_profile_min_uses and any(x['words'][1:]))
 base=None
 if a.base_meta:
  import re
  text=a.base_meta.read_text();i=text.index('marco_poses[')
  base=dict(tags=[int(t) for t in re.findall(r'\{(\d+)u,',text[i:text.index('};',i)])],   # the poses only (not the CRC pairs after them)
            palettes=[[int(v) for v in g.split(',')] for g in re.findall(r'\{([0-9,]+)\}',text[text.index('marco_palettes['):text.index('};',text.index('marco_palettes['))])],
            names=re.findall(r'#define MARCO_PALETTE_(\w+) (\d+)u',text))
  audit['descriptor_addresses']=sorted(set(audit['descriptor_addresses'])|{f'0x{t:06X}' for t in base['tags']})
 data=program(a.rom);crom=(ROOT/'filesystem/sprites.bin').read_bytes()
 pal=struct.unpack('>4096H',(a.capture/'palette2104.bin').read_bytes())[0x630:0x640]
 def convert_palette(words):return [0]+[((r>>3)<<11)|((g>>3)<<6)|((b>>3)<<1)|1 for r,g,b in (palette_rgb(v) for v in words[1:])]
 rgba16=convert_palette(pal);palettes=[rgba16]
 for profile in audit.get('palette_profiles',[]):
  converted=convert_palette(profile['words'])
  if converted not in palettes:palettes.append(converted)
 if base:
  assert base['palettes'][0]==rgba16,'the base catalog has the same player palette'
  assert all(x in base['palettes'] for x in palettes),'a palette profile not in the base catalog'
  palettes=base['palettes']
 colors=[((v>>11&31)*255//31,(v>>6&31)*255//31,(v>>1&31)*255//31,255 if v&1 else 0) for v in rgba16]
 # Pens with the same colour (3 and 6 of the player's palette): mksprite
 # maps a pixel to a palette index by colour, so a later duplicate is moved
 # by one 8-bit step that keeps its RGBA5551 value (the palette is the same).
 for i in range(len(colors)):
  while colors[i] in colors[:i]:
   c=list(colors[i])
   for k in range(3):
    if (c[k]+1)>>3==c[k]>>3 and (c[k]+1)*31//255>=0:c[k]+=1;break
    if c[k] and (c[k]-1)>>3==c[k]>>3:c[k]-=1;break
   else:raise AssertionError(('no free 8-bit colour',i,colors[i]))
   colors[i]=tuple(c)
 source=OUT/'build/marco-png';source.mkdir(parents=True,exist_ok=True);out=OUT/'romfs/marco';out.mkdir(parents=True,exist_ok=True)
 parts=[];poses=[];paths=[]
 for tag in audit['descriptor_addresses']:
  address=int(tag,16);at=address-0x100000;n,hi=data[at:at+2];at+=2;tiles=[]
  for _ in range(n):
   dx,dy,w,h=struct.unpack_from('>hhBB',data,at);at+=6
   for col in range(w):
    for row in range(h):
     code=struct.unpack_from('>H',data,at)[0]|(hi<<12);at+=2;tiles.append((dx+col*16,-dy+row*16,decode(crom,code,0)))
  opaque={}
  for x,y,tile in tiles:
   for py in range(16):
    for px in range(16):
     if tile[py*16+px]:opaque[(x+px,y+py)]=tile[py*16+px]
  assert opaque
  left=min(x for x,y in opaque);top=min(y for x,y in opaque);right=max(x for x,y in opaque)+1;bottom=max(y for x,y in opaque)+1
  start=len(parts);pixels=bytearray((right-left)*(bottom-top))
  for (x,y),pen in opaque.items():pixels[(y-top)*(right-left)+x-left]=pen
  for y in range(top,bottom,64):
   for x in range(left,right,64):
    w=min(64,right-x);h=min(64,bottom-y)
    pens=[opaque.get((x+px,y+py),0) for py in range(h) for px in range(w)]
    im=Image.new('P',(w,h));im.putpalette([v for color in colors for v in color[:3]]);im.putdata(pens);im.info['transparency']=bytes([0]+[255]*15)
    path=source/f'p{len(parts)}.png';im.save(path,bits=4,optimize=False)
    assert list(Image.open(path).tobytes())==pens
    fingerprint=2166136261
    for pen in pens:fingerprint=((fingerprint^pen)*16777619)&0xffffffff
    paths.append(str(path));parts.append(dict(x=x,y=y,width=w,height=h,indices_fnv=fingerprint))
  union_left=min(left,-right-1);union_right=max(right,-left-1)
  assert union_right-union_left<=320 and bottom-top<=240,(hex(address),(left,top,right,bottom))
  anchor_x=-union_left+(320-(union_right-union_left))//2;anchor_y=-top+(240-(bottom-top))//2
  checks=[]
  for palette in palettes:
   pair=[]
   for mirror in (False,True):
    fb=bytearray(b'\x00\x01'*(320*240))
    for (x,y),pen in opaque.items():
     xx=anchor_x+(-x-2 if mirror else x);yy=anchor_y+y;assert 0<=xx<320 and 0<=yy<240
     struct.pack_into('>H',fb,(yy*320+xx)*2,palette[pen])
    pair.append(zlib.crc32(fb))
   checks.append(pair)
  poses.append(dict(tag=address,first=start,count=len(parts)-start,crc=checks,opaque_pixels=len(opaque),bounds=[left,top,right,bottom],anchor=[anchor_x,anchor_y]))
 subprocess.run([str(a.mksprite),'-f','CI4','-D','NONE','-c','0','-o',str(out),*paths],check=True,stdout=subprocess.DEVNULL)
 lines=['/* Original descriptor geometry; see the local audited capture. */',f'#define MARCO_POSES {len(poses)}u',f'#define MARCO_PARTS {len(parts)}u',f'#define MARCO_PALETTES {len(palettes)}u',
 'static const uint16_t marco_palettes[MARCO_PALETTES][16] __attribute__((aligned(16)))={'+','.join('{'+','.join(str(v) for v in palette)+'}' for palette in palettes)+'};',
 'static const struct {int16_t x,y;uint16_t width,height;uint32_t indices_fnv;} marco_parts[]={']
 lines += ['{'+','.join(str(part[k]) for k in ('x','y','width','height','indices_fnv'))+'},' for part in parts]
 lines += ['};','static const struct {uint32_t source_tag;uint16_t first,count;int16_t anchor_x,anchor_y;} marco_poses[]={']
 for pose in poses:lines.append('{'+str(pose['tag'])+'u,'+str(pose['first'])+','+str(pose['count'])+','+str(pose['anchor'][0])+','+str(pose['anchor'][1])+'},')
 lines.append('};')
 # The pixel checks of every pose, palette and mirror: only the test ROM
 # (tools/test_marco_render.c) reads them, the game does not carry them.
 lines += ['#ifdef MARCO_POSE_CRC','static const uint32_t marco_pose_crc[MARCO_POSES][MARCO_PALETTES][2]={']
 for pose in poses:lines.append('{'+','.join('{'+','.join(str(v)+'u' for v in pair)+'}' for pair in pose['crc'])+'},')
 lines += ['};','#endif']
 if base:lines+=[f'#define MARCO_PALETTE_{n} {v}u' for n,v in base['names']]
 for spec in a.name_palette:
  name,_,words=spec.partition('=');prefix=[int(w,16) for w in words.split(',')]
  found=[i for i,pal in enumerate(palettes) if convert_palette([0]+prefix+[0]*(15-len(prefix)))[1:1+len(prefix)]==pal[1:1+len(prefix)]]
  assert len(found)==1,(name,found);lines.append(f'#define MARCO_PALETTE_{name} {found[0]}u')
 (OUT/'build/marco_pose_meta.h').write_text('\n'.join(lines)+'\n')
 report=dict(source='Verified original descriptors, C-ROM and observed Marco palette',poses=poses,parts=parts,palette_rgba5551=palettes,audit_sha256=sha(audit_path),additional_audits=extra_audits,rom_sha256=sha(a.rom),limits='Observed descriptors only, not complete Marco coverage. Native control/state selection is separate.')
 (OUT/'build/marco_pose_assets.json').write_text(json.dumps(report,indent=2)+'\n');(OUT/'build/marco-poses.stamp').write_text(str(len(poses))+' anchored poses; '+str(len(parts))+' CI4 chunks; <=2048 texture bytes per upload\n')
 print('Built',len(poses),'anchored poses,',len(palettes),'observed palette profiles,',len(parts),'CI4 parts,',sum(p.stat().st_size for p in out.glob('*.sprite')),'ROM bytes')
if __name__=='__main__':main()
