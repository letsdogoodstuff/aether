# Tests tools/heavy.sh: sends made-up jobs that only sleep through its lanes, in a folder of its own, and checks who ran beside whom.
# Usage: python3 tools/heavy_test.py      about 20 s; not in ctest, since a busy machine can upset its times
import os, signal, subprocess, sys, tempfile, time
HEAVY = os.path.join(os.path.dirname(os.path.abspath(__file__)), "heavy.sh"); folder = tempfile.TemporaryDirectory(); W = folder.name
env0 = {**os.environ, "TMPDIR": W + "/"}; env0.pop("AETHER_HEAVY_KIND", None); env0.pop("AETHER_HEAVY_FIRST", None)
log = W + "/ran"
def job(name, kind, seconds, first=False):
    env = dict(env0)
    if kind != "alone": env["AETHER_HEAVY_KIND"] = kind
    if first: env["AETHER_HEAVY_FIRST"] = "1"
    code = f'import time; f=open("{log}","a"); f.write("%s %s + %.2f\\n"%("{name}","{kind}",time.time())); f.flush(); time.sleep({seconds}); f.write("%s %s - %.2f\\n"%("{name}","{kind}",time.time()))'
    return subprocess.Popen([HEAVY, sys.executable, "-c", code], env=env, stderr=subprocess.PIPE)
def spans():
    out = {}
    for l in open(log):
        n, k, s, t = l.split(); out.setdefault(n, [k, 0, 0])[1 if s == "+" else 2] = float(t)
    return out
def check(jobs):
    for j in jobs: assert j.wait(120) == 0, j.stderr.read()
    s = spans(); worst = 0
    for a, (ka, a0, a1) in s.items():
        beside = [(b, kb) for b, (kb, b0, b1) in s.items() if b != a and b0 < a1 - 0.02 and a0 < b1 - 0.02]
        if ka == "alone": assert not beside, (a, beside)
        if ka == "build": assert all(k == "results" for _, k in beside), (a, beside)
        at = max(sum(1 for b, (kb, b0, b1) in s.items() if kb == "results" and b0 <= t < b1 - 0.02) for t in [a0])
        worst = max(worst, at)
    assert worst <= 2, worst
    return s, worst
t0 = time.time()
jobs = []
for i in range(4):
    jobs += [job(f"r{i}", "results", 1.2), job(f"b{i}", "build", 0.7), job(f"q{i}", "results", 0.8), job(f"a{i}", "alone", 0.5)]
    time.sleep(0.1)
time.sleep(0.6); jobs += [job("F1", "alone", 0.4, True), job("F2", "results", 0.4, True)]
s, worst = check(jobs); order = sorted(s, key=lambda n: s[n][1])
print("mixed: 18 jobs in %.1f s, most pictures at once %d, order %s" % (time.time() - t0, worst, " ".join(order)))
assert worst == 2; assert order.index("F1") < 8 and order.index("F2") < 8, order
# Exit codes, a job that is ended, a limit, a job whose holder is killed.
r = subprocess.run([HEAVY, "/bin/sh", "-c", "exit 7"], env=env0); assert r.returncode == 7, r.returncode
env = {**env0, "AETHER_HEAVY_LIMIT": "1"}; t = time.time(); r = subprocess.run([HEAVY, "sleep", "30"], env=env, stderr=subprocess.PIPE); assert r.returncode != 0 and time.time() - t < 6, r
p = job("k", "alone", 30); time.sleep(1.5); p.send_signal(signal.SIGKILL); p.wait(); t = time.time(); assert job("after", "alone", 0.1).wait(20) == 0; print("after a killed holder: %.1f s" % (time.time() - t))
p = job("t", "alone", 30); time.sleep(1.5); p.send_signal(signal.SIGTERM); assert p.wait(5) != 0; assert job("after2", "alone", 0.1).wait(20) == 0
assert subprocess.run([HEAVY, "true"], env={**env0, "AETHER_HEAVY_KIND": "picture"}, stderr=subprocess.PIPE).returncode == 64
print("exit codes, limit, killed and ended holders: right"); subprocess.run(["pkill", "-f", log])
