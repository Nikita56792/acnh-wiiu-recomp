#!/usr/bin/env python3
"""Freeze this session's Nov30 source inventory and baseline-relative runtime diff."""
from pathlib import Path
from datetime import datetime, timezone, timedelta
import difflib
import hashlib
import json

ROOT=Path(__file__).resolve().parents[1]
OUT=ROOT/'build/diagnostics/changes_2026-11-30'
BASE=ROOT/'build/diagnostics/manual_20261130_before_fix/runtime'
TZ=timezone(timedelta(hours=3))
CREATED_TOOLS=set('check_save_integrity test_resource_heap_eviction test_replay_buffer_cache test_swapped_buffer_cache test_guest_buffer_cache test_ubo_ring_retirement test_nvn_gpu_fence test_nvn_submit_lifetime test_guest_ubo_snapshot test_present_cadence test_serial_gpu_present test_serial_cpu_submit test_serial_gpu_draw test_acnh_ui_trace test_render_trace test_nested_perf_cadence analyze_render_trace analyze_ui_recording audit_daily_changes'.split())
MODIFIED_TOOLS={'test_acnh_perf_hooks.py','test_game_hot_hle_t3.py','test_cemu.py'}
CREATED_DOCS={'DIAGNOSTIC_2026-11-30.md','GFX_DIAGNOSTIC_2026-11-30.md','WORKLOG_2026-11-30.md','STATUS_2026-12-01.md'}

def sha(b):return hashlib.sha256(b).hexdigest()
def entry(p,status,old=None):
 b=p.read_bytes()
 return dict(path=str(p.relative_to(ROOT)),status=status,size=len(b),sha256=sha(b),before_sha256=sha(old) if old is not None else None,mtime_moscow=datetime.fromtimestamp(p.stat().st_mtime,TZ).isoformat(timespec='seconds'))
def main():
 OUT.mkdir(exist_ok=True);sources=[];patch=[];unchanged_today=[]
 for p in sorted((ROOT/'runtime').rglob('*')):
  if not p.is_file() or p.suffix not in ('.c','.h','.inc'):continue
  rel=p.relative_to(ROOT/'runtime');q=BASE/rel;before=q.read_bytes() if q.exists() else None;after=p.read_bytes()
  if before==after:
   if datetime.fromtimestamp(p.stat().st_mtime,TZ).date().isoformat()=='2026-11-30':unchanged_today.append(str(p.relative_to(ROOT)))
   continue
  sources.append(entry(p,'modified' if before is not None else 'created',before))
  patch.extend(difflib.unified_diff((before or b'').decode().splitlines(True),after.decode().splitlines(True),fromfile='before/runtime/'+str(rel),tofile='runtime/'+str(rel)))
 for top in ('tools','docs'):
  for p in sorted((ROOT/top).rglob('*')):
   if not p.is_file() or p.suffix not in ('.py','.md'):continue
   if top=='tools' and p.stem in CREATED_TOOLS:status='created'
   elif top=='tools' and p.name in MODIFIED_TOOLS:status='modified'
   elif top=='docs' and p.name in CREATED_DOCS:status='created'
   elif top=='docs' and p.name in ('ARCHITECTURE_AND_STATUS.md','TOOLS_AND_WORKFLOW.md'):status='modified'
   else:continue
   sources.append(entry(p,status))
 (OUT/'runtime.patch').write_text(''.join(patch))
 manifest=dict(date='2026-11-30',updated_at_moscow=datetime.now(TZ).isoformat(timespec='seconds'),timezone='Europe/Moscow',runtime_baseline=str(BASE.relative_to(ROOT)),source_files=sources,unchanged_runtime_with_today_mtime=unchanged_today,limitations=['Session began on Nov30; this manifest can include documented follow-up work on Dec1.','Runtime status is verified against the immutable baseline; tool/doc status uses session action history.','Generated objects, Cemu app clones, save data, stage resources and paks are grouped; their copied mtimes do not prove source changes.'])
 (OUT/'file_manifest.json').write_text(json.dumps(manifest,indent=2)+'\n')
 artifacts=[]
 for p in sorted((ROOT/'build/diagnostics').iterdir()):
  if p==OUT:continue
  artifacts.append(dict(path=str(p.relative_to(ROOT)),kind='directory' if p.is_dir() else 'file',size=p.stat().st_size if p.is_file() else None))
 groups=[str(p.relative_to(ROOT)) for p in sorted((ROOT/'build').iterdir()) if p.name.startswith(('title_gfx_','title_loading_','manual_gfx_','manual_loading_','ACNH_WiiU_WUP_loading_','nus-work_loading_'))]
 (OUT/'artifact_inventory.json').write_text(json.dumps(dict(diagnostics=artifacts,build_groups=groups,regenerated_outputs=['build/acnh.rpx','build/acnh.elf','build/obj_rpx/'],module_canonical_copy='build/rpls',previous_canonical_copy='build/diagnostics/rpls_pre_loading_fix'),indent=2)+'\n')
 print(f'{len(sources)} source/tool/doc files; {len(artifacts)} diagnostic entries; runtime.patch saved')
if __name__=='__main__':main()
