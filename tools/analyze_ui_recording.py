#!/usr/bin/env python3
"""Measure beige dialog edges in window recordings, normalizing per-frame game bounds.

This is a screen-space diagnostic, not proof of simulation timing. Frames where
bounds/edge cannot be found are rejected rather than converted to x=0.
"""
import argparse
import json
from pathlib import Path
import subprocess
import numpy as np


def game_bounds(a):
    h,w=a.shape
    # Native window capture has black shadow margins. Beige UI spans this row
    # even when Retina/window dimensions change during a recording.
    row=int(h*.30)
    bright=(a[max(0,row-3):row+4]>145).any(axis=0)
    inds=np.flatnonzero(bright)
    if len(inds)<300: return None
    left,right=int(inds[0]),int(inds[-1])+1
    width=right-left
    if width<600: return None
    # Find the top title-bar row, excluding its rounded corner margins.
    rows=np.flatnonzero((a[:,left+width//5:right-width//5]>160).mean(axis=1)>.85)
    if not len(rows): return None
    top=int(rows[0]+round(28*width/1280))
    height=round(width*9/16)
    if top+height>h+3: return None
    return left,top,width,height


def analyze(path):
    info=json.loads(subprocess.check_output(['ffprobe','-v','error','-select_streams','v:0','-show_entries','stream=width,height','-show_entries','frame=best_effort_timestamp_time','-of','json',str(path)]))
    w,h=info['streams'][0]['width'],info['streams'][0]['height']
    pts=[float(f['best_effort_timestamp_time']) for f in info['frames']]
    p=subprocess.Popen(['ffmpeg','-v','error','-i',str(path),'-vf','format=gray','-fps_mode','passthrough','-f','rawvideo','-'],stdout=subprocess.PIPE,stderr=subprocess.DEVNULL)
    points={str(y):[] for y in (412,712,1012)}; bounds=[]; frame=0
    while True:
        b=p.stdout.read(w*h)
        if not b:break
        if len(b)!=w*h:raise ValueError('truncated decoded frame')
        a=np.frombuffer(b,np.uint8).reshape(h,w)
        rect=game_bounds(a)
        if rect:
            x,y,gw,gh=rect;bounds.append((frame,*rect))
            for rel_y in (412,712,1012):
                x0=round(x+354*gw/2560);x1=round(x+704*gw/2560)
                y0=round(y+rel_y*gh/1440);y1=max(y0+1,round(y+(rel_y+8)*gh/1440))
                line=a[y0:y1,x0:x1].mean(axis=0)
                above=np.flatnonzero(line>238)
                # The two ends must bracket the beige edge. Otherwise there is
                # an overlay, resizing artifact, or a different scene.
                if not len(above) or above[0]<2 or above[0]>len(line)-3 or line[0]>232 or line[-1]<240:continue
                k=int(above[0]);den=line[k]-line[k-1]
                if den<=0:continue
                px=k-1+(238-line[k-1])/den
                pos=(x0+px-x)*2560/gw
                points[str(rel_y)].append((frame,pts[frame],float(pos)))
        frame+=1
    p.stdout.close();p.wait()
    result={'video_size':[w,h],'frames':frame,'accepted_bounds':len(bounds),'bounds_samples':bounds[::max(1,len(bounds)//8)],'rows':{}}
    for row,pp in points.items():
        adjacent=[(q[1]-r[1],q[2]-r[2]) for r,q in zip(pp,pp[1:]) if q[0]==r[0]+1]
        dx=np.array([d[1] for d in adjacent])
        result['rows'][row]={'accepted_frames':len(pp),'adjacent_pairs':len(adjacent),'range':[min(p[2] for p in pp),max(p[2] for p in pp)] if pp else [],'jumps_over_3px':int((abs(dx)>3).sum()),'largest_steps':sorted(abs(dx).tolist())[-8:],'points':pp}
    return result

if __name__=='__main__':
    ap=argparse.ArgumentParser();ap.add_argument('videos',nargs='+',type=Path);args=ap.parse_args()
    for path in args.videos:
        r=analyze(path);out=path.parent/'normalized_motion.json';out.write_text(json.dumps(r,indent=2)+'\n')
        print(path.parent.name,{k:v for k,v in r.items() if k not in ('rows','bounds_samples')})
        print('bounds',r['bounds_samples'])
        print({row:{k:v for k,v in data.items() if k!='points'} for row,data in r['rows'].items()})
