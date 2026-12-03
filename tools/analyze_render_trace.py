#!/usr/bin/env python3
"""Read ATR1 snapshots, find original layout resources and report transform continuity."""
import argparse
from collections import Counter, defaultdict
import hashlib
import json
from pathlib import Path
import re
import struct
import lz4.block

STAGES = {1:'animation_controller',2:'animation_content',3:'pane_before',4:'pane_after',5:'pane_matrix',6:'material_cb',7:'draw',8:'shaders',9:'guest_ubo',10:'gx2_ubo',11:'guest_vbo',12:'gx2_vbo',13:'tex2d_source',14:'gx2_texture',15:'guest_ssbo',16:'render_target',17:'viewport',18:'animation_resource',19:'texture_descriptor',21:'material_before',22:'material_srt',23:'material_after',24:'material_content',25:'material_controller',26:'sampled_texture_memory',27:'clear_color',28:'render_target_memory'}
def records(path):
    b=Path(path).read_bytes(); off=0; previous=0
    while off<len(b):
        if len(b)-off<48: raise ValueError(f'truncated header at {off}')
        h=struct.unpack_from('>12I',b,off); off+=48
        if h[0]!=0x41545231 or h[2]!=previous+1 or h[9]>4096 or off+h[9]>len(b):
            raise ValueError(f'invalid record at {off-48}')
        previous=h[2]
        yield dict(stage=h[1],seq=h[2],us=(h[3]<<32)|h[4],obj=h[5],aux=h[6],slot=h[7],addr=h[8],data=b[off:off+h[9]])
        off+=h[9]
def sarc_files(b):
    if b[:4]!=b'SARC': return
    e='<' if b[6:8]==b'\xff\xfe' else '>'
    dataoff=struct.unpack_from(e+'I',b,12)[0]; sfat=struct.unpack_from(e+'H',b,4)[0]
    n=struct.unpack_from(e+'H',b,sfat+6)[0]; nodes=sfat+12; names=nodes+n*16+8
    for i in range(n):
        _,no,lo,hi=struct.unpack_from(e+'4I',b,nodes+i*16)
        p=names+(no&0xffffff)*4
        name=b[p:b.find(b'\0',p)].decode('utf-8','replace')
        payload=b[dataoff+lo:dataoff+hi]
        if payload[:4]==b'SARC':
            for child,data in sarc_files(payload): yield name+'/'+child,data
        else: yield name,payload
def strings(b): return [m.decode('ascii') for m in re.findall(rb'[A-Za-z_][A-Za-z0-9_ .:-]{3,}',b)]
def curve_checks(rr,origins,layouts):
    archives={}; pending={}; counts=Counter(); worst=[]
    def source(addr):
        matches=origins.get(f'{addr:08x}',[])
        if len(matches)!=1 or not layouts: return None
        o=matches[0]; name=o['archive']
        if name not in archives:
            b=(Path(layouts)/name).read_bytes()
            if b[:4]==b'WLZ4': b=lz4.block.decompress(b[8:],uncompressed_size=int.from_bytes(b[4:8],'big'))
            archives[name]=dict(sarc_files(b))
        return archives[name][o['file']][o['offset']:]
    def curves(b):
        for k in range(b[28]):
            off=struct.unpack_from('<I',b,32+4*k)[0];g=b[off:]
            if g[:4]!=b'FLPA': continue
            for i in range(g[4]):
                off=struct.unpack_from('<I',g,8+4*i)[0];t=g[off:]
                channel,kind=t[1:3];n=struct.unpack_from('<H',t,4)[0];ko=struct.unpack_from('<I',t,8)[0]
                if kind==2 and channel<8:
                    yield channel,[struct.unpack_from('<3f',t,ko+12*j) for j in range(n)]
    def value(f,kk):
        if f<=kk[0][0]: return kk[0][1]
        if f>=kk[-1][0]: return kk[-1][1]
        for a,b in zip(kk,kk[1:]):
            if a[0]<=f<b[0]:
                dt=b[0]-a[0];t=(f-a[0])/dt;t2=t*t;t3=t2*t
                return (2*t3-3*t2+1)*a[1]+(t3-2*t2+t)*dt*a[2]+(-2*t3+3*t2)*b[1]+(t3-t2)*dt*b[2]
    for r in rr:
        key=r['obj'],r['aux']
        if r['stage']==1: pending[key]={'frame':struct.unpack_from('<f',r['data'],0x20)[0]}
        elif r['stage']==2 and key in pending: pending[key]['content']=r['addr']
        elif r['stage']==4 and key in pending:
            p=pending[key];b=source(p.get('content',0))
            if not b: continue
            for channel,kk in curves(b):
                actual=struct.unpack_from('<f',r['data'],0x30+4*channel)[0]
                expected=value(p['frame'],kk);diff=abs(actual-expected)
                counts['checked']+=1;counts['mismatch' if diff>0.0001 else 'match']+=1
                worst.append(dict(error=diff,pane=f'{r["obj"]:08x}',frame=p['frame'],channel=channel,actual=actual,expected=expected))
    return dict(counts=dict(counts),worst=sorted(worst,key=lambda x:x['error'],reverse=True)[:10])

def analyze(path,layouts):
    rr=list(records(path)); counts=Counter(STAGES.get(r['stage'],str(r['stage'])) for r in rr)
    panes=defaultdict(list);contents={}
    for r in rr:
        if r['stage']==4: panes[r['obj']].append(r)
        if r['stage'] in (2,24): contents.setdefault(r['addr'],r)
    needles={a:r['data'][:128] for a,r in contents.items() if len(r['data'])>=32}
    origins=defaultdict(list)
    if layouts:
        for p in sorted(Path(layouts).glob('*')):
            if not p.is_file(): continue
            b=p.read_bytes()
            try:
                if b[:4]==b'WLZ4': b=lz4.block.decompress(b[8:],uncompressed_size=int.from_bytes(b[4:8],'big'))
            except Exception: continue
            for name,data in sarc_files(b) or []:
                if not name.endswith(('.bflan','.bflyt')): continue
                for a,needle in needles.items():
                    pos=data.find(needle)
                    if pos>=0: origins[f'{a:08x}'].append(dict(archive=p.name,file=name,offset=pos))
    draw_records=defaultdict(list)
    for r in rr:
        if r['stage']>=7 and r['stage']!=18: draw_records[r['obj'],r['aux']].append(r)
    tex_checks=Counter()
    for key,dr in draw_records.items():
        for src in dr:
            if src['stage']!=13: continue
            dst=next((r for r in dr if r['stage']==14 and r['slot']==src['slot']),None)
            if dst is None: continue
            raw=src['data']; n=min(len(raw),len(dst['data']))//4*4
            swapped=b''.join(raw[i:i+4][::-1] for i in range(0,n,4))
            tex_checks['match' if dst['data'][:n]==swapped else 'mismatch']+=1
    matrices=defaultdict(list)
    for r in rr:
        if r['stage']==5: matrices[r['data'][0x70:0xa0]].append(r)
    links=Counter()
    for r in rr:
        if r['stage']!=13 or r['slot']!=0 or len(r['data'])<112: continue
        matches=matrices.get(r['data'][0x40:0x70],[])
        prior=[m for m in matches if m['us']<=r['us']]
        if prior:
            m=max(prior,key=lambda x:x['us'])
            links[r['aux'],f'{m["obj"]:08x}',tuple(strings(m['data']))]+=1
    summaries=[]
    for pane,rs in panes.items():
        # One pane can receive several channels/controllers per animation frame.
        vals=[struct.unpack_from('<8f',r['data'],0x30) for r in rs]
        summaries.append(dict(pane=f'{pane:08x}',samples=len(rs),controllers=sorted({f'{r["aux"]:08x}' for r in rs}),names=strings(rs[0]['data']),
            xy_range=[[min(v[j] for v in vals),max(v[j] for v in vals)] for j in range(2)],
            unique_transforms=len({r['data'][0x30:0x50] for r in rs})))
    out=dict(records=len(rr),duration_ms=(rr[-1]['us']-rr[0]['us'])/1000 if rr else 0,stages=dict(counts),
        tex2d_snapshot_checks=dict(tex_checks),
        curve_checks=curve_checks(rr,origins,layouts),
        matrix_draw_links=[dict(draw=k[0],pane=k[1],names=k[2],samples=n) for k,n in links.most_common()],animation_origins=dict(origins),content_names={f'{a:08x}':strings(r['data']) for a,r in contents.items()},panes=summaries)
    return rr,out
if __name__=='__main__':
    ap=argparse.ArgumentParser();ap.add_argument('trace',type=Path);ap.add_argument('--layouts',type=Path);ap.add_argument('--output',type=Path)
    a=ap.parse_args();rr,out=analyze(a.trace,a.layouts)
    dest=a.output or a.trace.with_suffix('.json');dest.write_text(json.dumps(out,indent=2,ensure_ascii=False)+'\n')
    print(json.dumps({k:v for k,v in out.items() if k not in ['panes','animation_origins','content_names']},indent=2))
    print(f'{len(out["panes"])} panes, {len(out["animation_origins"])} content pointers matched to resource files -> {dest}')
