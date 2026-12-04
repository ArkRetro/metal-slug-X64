#!/usr/bin/env python3
"""The N64 pad's remap in ares 146 (docs/CONTROLES.md) on the normal cartridge
(mslugx-explorer.z64): the test menu's MISSION 5 STAGE 3 with the life bar.
On foot R throws a grenade (`MSX grenade thrown`) and resets nothing (no `MSX
reset`), C-up / C-down add nothing; the pad walks to the crank 095C98 (kind 5,
`MSX crank waiting`), grabs it facing it with fire alone (0C069E), lets go
with C-down (095C76: down, `MSX player left vehicle`), grabs it again and lets
go with C-up (the original's A+B). The ridden vehicles' exits are checked on
the MAME families (tools/test_neo_family.c) and tools/test_vehicle_pad.c.
C-up / C-down are keys u / j in a private copy of the ares data
(tools/ares_private_data.py). Wall limit --limit seconds. Needs DISPLAY."""
import argparse,os,re,subprocess,sys,time
sys.path.insert(0,os.path.dirname(os.path.abspath(__file__)))
from pathlib import Path
from ares_private_data import private_data
import ares_menu
EMU='/workspace/emulator'
p=argparse.ArgumentParser();p.add_argument('rom');p.add_argument('--out',required=True);p.add_argument('--limit',type=float,default=75)
a=p.parse_args();out=Path(a.out);out.mkdir(parents=True,exist_ok=True)
data=private_data(EMU+'/data146',out)
env=dict(os.environ,XDG_DATA_HOME=data,XDG_CONFIG_HOME=EMU+'/config146',XDG_RUNTIME_DIR=EMU+'/runtime',
    LD_LIBRARY_PATH=EMU+'/root/usr/lib/x86_64-linux-gnu',VK_DRIVER_FILES=EMU+'/root/usr/share/vulkan/icd.d/lvp_icd.json',LIBGL_ALWAYS_SOFTWARE='1')
XD='/usr/bin/xdotool';logp=out/'ares.log'
def key(action,name):subprocess.run([XD,action,name],check=True,env=env)
held={}
def hold(n,on):
    if held.get(n)!=on:key('keydown' if on else 'keyup',n);held[n]=on
def tap(n,t=.15):hold(n,True);time.sleep(t);hold(n,False)
T0=time.monotonic()
proc=subprocess.Popen([EMU+'/build/rundir/bin/ares','--setting','Video/Driver=OpenGL 3.2','--setting','Audio/Driver=None','--setting','General/HomebrewMode=true',
    '--system','Nintendo 64','--no-file-prompt',str(Path(a.rom).resolve())],stdout=open(logp,'w'),stderr=subprocess.STDOUT,env=env)
def log():return logp.read_text(errors='replace')
def left_time():return a.limit-(time.monotonic()-T0)
checks={}
def snap(n):subprocess.run(['import','-display',os.environ['DISPLAY'],'-window','root',str(out/(n+'.png'))])
def count(pat):return len(re.findall(pat,log()))
def until(cond,secs,step=None):
    d=time.monotonic()+secs
    while time.monotonic()<d and left_time()>0:
        assert proc.poll() is None,'ares exited'
        if cond():return True
        if step:step()
        time.sleep(.05)
    return cond()
try:
    win=None
    while not win:
        r=subprocess.run([XD,'search','--onlyvisible','--class','ares'],text=True,capture_output=True,env=env).stdout.split()
        if r:win=r[-1]
        time.sleep(.3)
    subprocess.run([XD,'windowmove',win,'0','0'],env=env);subprocess.run([XD,'windowfocus',win],env=env)
    ares_menu.choose(key,log,proc,5,3,lifebar=True,seconds=a.limit)
    until(lambda:re.search(r'MSX stage \d+ camera x=',log()),max(1,left_time()))
    subprocess.run([XD,'windowfocus',win],env=env)
    until(lambda:any(int(x)>=240 for x in re.findall(r'MSX stage \d+ camera x=[^\n]*ticks=(\d+)',log())),25);time.sleep(.3)
    print('stage at',round(time.monotonic()-T0,1),flush=True)
    # On foot: R = grenade, never a reset; C-up / C-down nothing.
    g0=count(r'MSX grenade thrown');tap('e',.2);time.sleep(.8)
    checks['R throws a grenade on foot']=count(r'MSX grenade thrown')>g0
    tap('u',.3);tap('j',.3);time.sleep(.3)
    checks['R resets nothing']='MSX reset' not in log()
    # The crank 095C98 (kind 5): steer to it, face it, fire alone grabs it (0C069E); then the exits.
    shots=[0];t1=time.monotonic();mode=['fwd']
    def towards():
        t=time.monotonic()-t1;text=log()
        if t>shots[0]:snap('walk%03d'%int(t));shots[0]=t+3
        vw=re.findall(r'MSX crank waiting routine=\w+ dx=(-?\d+) dy=(-?\d+)',text[-4000:])
        if vw:
            # the grab rectangle 095938 (crank facing left): crank - player in -4..15, the player facing right (0C069E)
            dx=int(vw[-1][0]);hold('a',False)
            if dx<-3 or mode[0]=='back':
                mode[0]='back' if dx<14 else 'fwd';hold('Right',False);hold('Left',True);hold('b',False)
            elif dx>9:hold('Left',False);hold('Right',True);hold('b',False)
            else:hold('Left',False);hold('Right',False);hold('b',int(t*5)%2==0)
        else:hold('Left',False);hold('Right',True);hold('b',int(t*10)%2==0);hold('a',False)
    def grab():
        m0=count(r'MSX player mounted vehicle kind=5')
        ok=until(lambda:count(r'MSX player mounted vehicle kind=5')>m0,max(1,left_time()-6),towards)
        for n in list(held):hold(n,False)
        return ok
    checks['grabbed the crank (kind 5)']=grab()
    print('grab',checks['grabbed the crank (kind 5)'],round(time.monotonic()-T0,1),flush=True)
    if checks['grabbed the crank (kind 5)']:
        time.sleep(.8);snap('crank');l0=count(r'MSX player left vehicle')
        hold('j',True);ok=until(lambda:count(r'MSX player left vehicle')>l0,3);hold('j',False)
        checks['C-down lets go of the crank']=ok
        if left_time()>10:
            time.sleep(.5);checks['grabbed again']=grab()
            if checks['grabbed again']:
                time.sleep(.8);l0=count(r'MSX player left vehicle')
                hold('u',True);ok=until(lambda:count(r'MSX player left vehicle')>l0,3);hold('u',False)
                checks['C-up lets go of the crank (A+B, 095C76)']=ok
    checks['no reset']='MSX reset' not in log()
finally:
    for n in list(held):
        try:hold(n,False)
        except Exception:pass
    proc.terminate()
    try:proc.wait(timeout=10)
    except subprocess.TimeoutExpired:proc.kill()
for k,v in checks.items():print(('ok   ' if v else 'FAIL ')+k)
print('RESULT: '+('PASS' if checks and all(checks.values()) else 'FAIL'))
for ln in re.findall(r'MSX (?:player (?:mounted|left) vehicle[^\n]*|grenade thrown[^\n]*|crank waiting[^\n]*)',log())[-30:]:print(ln)
