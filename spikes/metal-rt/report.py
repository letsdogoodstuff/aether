#!/usr/bin/env python3
"""Prints the markdown tables used in docs/research/metal-rt-spike.md. Usage: report.py main.json pacing_accel.json repeat.json"""
import json, sys
J = json.load(open(sys.argv[1])); J2 = json.load(open(sys.argv[2])); K = json.load(open(sys.argv[3]))
J['pacing'], J['accel'] = J2['pacing'], J2['accel']
R = J['trace']['results']; PX = 1280 * 720
WL = ['primary', 'diffuse', 'reflect_r0.1', 'reflect_r0.4', 'shadow', 'ao']
SC = ['cornell', 'interior', 'outdoor']
I, Q = 'intersector', 'intersection_query'
F, A, C = 'forced_opaque', 'alpha_test', 'accept_all_candidates'
def get(src=R, **k):
    x = [r for r in src if all(r[a] == b for a, b in k.items())]
    assert len(x) == 1, (len(x), k); return x[0]
def m(s, h, w, api=I, al=None, src=R, kind='matrix'):
    return get(src, kind=kind, scene=s, height=h, workload=w, api=api, alpha_mode=al or (F if s == 'cornell' else A), null_trace=False)
def table(head, rows):
    print('| ' + ' | '.join(head) + ' |'); print('|' + '---|' * len(head))
    for r in rows: print('| ' + ' | '.join(str(c) for c in r) + ' |')
    print()
k = lambda r: f"{r['rays_per_ms'] / 1e3:,.0f}"
print('## Scenes'); table(['Scene', 'Meshes', 'Instances', 'Unique tris', 'Instanced tris', 'Alpha tris', 'BLAS MB (uncompacted)', 'TLAS MB'],
  [[s['name'], s['meshes'], f"{s['instances']:,}", f"{s['unique_triangles']:,}", f"{s['instanced_triangles']:,}", f"{s['instanced_alpha_triangles']:,}",
    f"{s['accel']['default+compacted']['blas_bytes']/1e6:.2f} ({s['accel']['default+compacted']['blas_uncompacted_bytes']/1e6:.2f})", f"{s['accel']['default+compacted']['tlas_bytes']/1e6:.3f}"] for s in J['scenes']])
print('## Headline'); rows = []
for s in SC:
    for h in (720, 1080):
        for w in WL:
            r = m(s, h, w); rows.append([s, f'{h}p', w, f"{r['rays']:,}", f"{r['median_ms']:.2f}", f"{r['p95_ms']:.2f}", k(r), f"{r['rays_per_ms_at_p95']/1e3:,.0f}"])
table(['Scene', 'Res', 'Workload', 'Active rays', 'Median ms', 'p95 ms', 'Krays/ms median', 'Krays/ms p95'], rows)
print('## API x alpha, 720p ms')
table(['Scene', 'Workload', 'opaque I', 'opaque Q', 'accept-all I', 'accept-all Q', 'alpha I', 'alpha Q', 'Q/I alpha'],
  [[s, w] + [f"{m(s,720,w,a,al)['median_ms']:.2f}" for al in (F, C, A) for a in (I, Q)] + [f"{m(s,720,w,Q)['median_ms']/m(s,720,w)['median_ms']:.1f}x"] for s in SC[1:] for w in WL])
table(['Cornell', 'I', 'Q'], [[w, f"{m('cornell',720,w)['median_ms']:.3f}", f"{m('cornell',720,w,Q)['median_ms']:.3f}"] for w in WL])
print('## Null'); table(['Res', 'median ms'] , [[h, ', '.join(f"{r['median_ms']:.3f}" for r in R if r['null_trace'] and r['height'] == h)] for h in (720, 1080)])
print('## Combined'); table(['Scene', 'Res', 'API', 'Alpha', 'Rays', 'median', 'p95', 'Krays/ms'],
  [[r['scene'], r['height'], r['api'], r['alpha_mode'], f"{r['rays']:,}", f"{r['median_ms']:.2f}", f"{r['p95_ms']:.2f}", k(r)] for r in R if r['kind'] == 'combined'])
print('## Coherence'); co = [r for r in R if r['kind'] == 'coherence']
table(['Rays', 'Order'] + [f'{s} {a[:9]} ms (Krays/ms)' for a in (I, Q) for s in SC],
  [[w, o] + [(lambda r: f"{r['median_ms']:.2f} ({k(r)})")(get(co, scene=s, workload=w, order=o, api=a)) for a in (I, Q) for s in SC]
   for w, o in dict.fromkeys((r['workload'], r['order']) for r in co)])
for kind, key in (('accel_variant', 'accel'), ('threadgroup', 'threadgroup')):
    print('##', kind); x = [r for r in R if r['kind'] == kind]
    table(['Scene', 'Workload', key, 'median', 'p95'], [[r['scene'], r['workload'], r[key], f"{r['median_ms']:.3f}", f"{r['p95_ms']:.3f}"] for r in x])
print('## Pacing')
table(['Scene', 'Workload', 'Mode', 'median', 'p95', 'repeat medians'], [[r['scene'], r['workload'], r['mode'], f"{r['median_ms']:.2f}", f"{r['p95_ms']:.2f}", ', '.join(f'{x:.2f}' for x in r['repeat_medians_ms'])] for r in J['pacing']['results']])
print('## Budgets at 720p, rays per pixel = budget * rays_per_ms / 921600; median (p95)')
table(['Scene', 'Workload', '2 ms', '4 ms', '6 ms'], [[s, w] + [f"{b*r['rays_per_ms']/PX:.1f} ({b*r['rays_per_ms_at_p95']/PX:.1f})" for b in (2, 4, 6)] for s in SC for w in WL for r in [m(s, 720, w)]])
table(['Scene', 'gi_combined samples/px', '2 ms', '4 ms', '6 ms'], [[s, r['rays']] + [f"{b/r['median_ms']:.1f} ({b/r['p95_ms']:.1f})" for b in (2, 4, 6)] for s in SC for r in [m(s, 720, 'gi_combined', kind='combined')]])
print('## AS'); table(['Op', 'Shape', 'Usage', 'median ms', 'p95 ms', 'alloc MB', 'compacted MB', 'B/tri', 'build scratch MB'],
  [[r['op'], r['shape'], r['usage'], f"{r['median_ms']:.3f}", f"{r['p95_ms']:.3f}", f"{r.get('allocated_bytes',0)/1e6:.3f}", f"{r.get('compacted_bytes',0)/1e6:.3f}", f"{r.get('bytes_per_tri_compacted',0):.0f}", f"{r.get('build_scratch_bytes',0)/1e6:.3f}"] for r in J['accel']['results']])
S = J['trace']['sentinel']; v = [x['median_ms'] for x in S]
print('sentinel', len(v), 'min', min(v), 'max', max(v), 'thermal', {x['thermal_state'] for x in S}, 'load', min(x['loadavg1'] for x in S), max(x['loadavg1'] for x in S), 'duration', J['trace']['duration_s'], J['started'], J['finished'])
sp = sorted(((max(r['round_medians_ms']) / min(r['round_medians_ms']), r['kind'], r['scene'], r['height'], r['workload'], r['api'], r['alpha_mode'], [round(x, 2) for x in r['round_medians_ms']]) for r in R), key=lambda x: -x[0])
print('round spread >10%:', sum(x[0] > 1.1 for x in sp), 'of', len(sp)); [print('  ', x) for x in sp[:12]]
if K:
    d = []
    key = ('kind', 'scene', 'height', 'workload', 'order', 'api', 'alpha_mode', 'null_trace', 'accel', 'threadgroup')
    ix = {tuple(r[x] for x in key): r for r in K['trace']['results']}
    for r in R: d.append((ix[tuple(r[x] for x in key)]['median_ms'] / r['median_ms'] - 1, tuple(r[x] for x in key)))
    d.sort(key=lambda x: -abs(x[0])); print('repeat run: median |diff|', sorted(abs(x[0]) for x in d)[len(d)//2], '>5%:', sum(abs(x[0]) > .05 for x in d), 'of', len(d)); [print('  ', f'{x[0]:+.1%}', x[1]) for x in d[:12]]
    ia = {(r['op'], r['shape'], r['usage']): r for r in K['accel']['results']}
    e = sorted(((ia[(r['op'], r['shape'], r['usage'])]['median_ms'] / r['median_ms'] - 1, r['op'], r['shape'], r['usage']) for r in J['accel']['results']), key=lambda x: -abs(x[0])); print('AS repeat worst:'); [print('  ', f'{x[0]:+.1%}', x[1:]) for x in e[:8]]
V = J['verification']['results']; print('verify', len(V), 'rows; cpu rays', sum(r['cpu_rays'] for r in V), 'hit/miss', sum(r['cpu_hit_miss_disagree'] for r in V), 't', sum(r['cpu_distance_disagree'] for r in V), 'tri', sum(r['cpu_same_distance_other_triangle'] for r in V), 'brute', sum(r['cpu_bvh_vs_brute_rays'] for r in V), sum(r['cpu_bvh_vs_brute_disagree'] for r in V), 'api rays', sum(r['active_rays'] for r in V), sum(r['api_hit_miss_disagree'] for r in V), sum(r['api_triangle_disagree'] for r in V))
for r in V:
    if r['alpha_mode'] == A: print('  cand', r['scene'], r['workload'], round(r['alpha_candidates_per_ray'], 2), r['alpha_candidates_max'])
