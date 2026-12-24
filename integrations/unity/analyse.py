"""analyse.py DIRECTORY [NAME...]: medians of what plugin.mm and Runner.cs wrote."""
import csv, glob, os, sys
from statistics import median
def rows(path):
    with open(path) as f: return [{k: float(v) for k, v in r.items()} for r in csv.DictReader(f)]
def q(v, p): v = sorted(v); return v[min(len(v)-1, int(p*len(v)))] if v else float('nan')
d = sys.argv[1]; names = sys.argv[2:] or [os.path.basename(p)[:-4] for p in sorted(glob.glob(d+'/*.csv'), key=os.path.getmtime) if not p.endswith('_unity.csv')]
print(f"{'phase':<22}{'frames':>7}{'mean ms':>9}{'median':>8}{'p99':>8}{'max':>8} |{'wait':>7}{'draw':>7}{'join':>7}{'hand':>7} |{'ours gpu':>9}{'unity gpu':>10} | wrong/checked")
for n in names:
    r = rows(f'{d}/{n}.csv')
    r = [x for x in r if x['begun'] > 0]
    if len(r) < 5: print(n, 'too few'); continue
    step = [(b['begun']-a['begun'])*1000 for a, b in zip(r, r[1:]) if b['number'] == a['number']+1]
    ours = [x['ours_ms'] for x in r if x['ours_ms'] >= 0]
    unity = [(x['unity_end']-x['unity_start'])*1000 for x in r if x['unity_end'] > 0]
    checked = [x for x in r if x['verified']]
    wrong = sum(any(x[f'f{i}'] != x['expected'] for i in range(5)) for x in checked)
    m = lambda k: median(x[k] for x in r)
    print(f"{n:<22}{len(r):>7}{(r[-1]['begun']-r[0]['begun'])*1000/(len(r)-1):>9.3f}{median(step):>8.3f}{q(step,.99):>8.2f}{max(step):>8.2f} |{m('waited_ms'):>7.3f}{m('drawn_ms'):>7.3f}{m('joined_ms'):>7.3f}{m('handed_ms'):>7.3f} |"
          f"{median(ours) if ours else float('nan'):>9.3f}{median(unity) if unity else float('nan'):>10.3f} | {wrong}/{len(checked)}")
    u = f'{d}/{n}_unity.csv'
    if os.path.exists(u):
        t = [x for x in rows(u)]
        if t: print(' '*22 + 'unity says: ' + ', '.join(f"{k} {median(x[k] for x in t):.3f}" for k in ('interval_ms','handed_ms','cpu_ms','main_ms','render_ms','present_wait_ms','gpu_ms')))
