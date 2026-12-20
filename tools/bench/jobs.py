# jobs.py <trace> <from-s> <to-s>: the GPU jobs of each frame (azahar-bench.sh GPUTRACE=1: kbase job slot
# events and the core's retro_run uprobe) between from-s and to-s after the first frame. Jobs are
# numbered in their order within the frame on each slot (0 fragment: one job per render pass;
# 1 vertex/tiler/compute); per number the median and mean time and how many frames had it.
import re, sys, statistics as st
# the thread's name may hold spaces ("Pipeline worker" takes kbase's interrupts too)
pat = re.compile(r"^\s*(.+)-(\d+)\s+\[\d+\]\s+\S+\s+([\d.]+): (\w+): (.*)$")
ev, frames = [], []
for line in open(sys.argv[1]):
    m = pat.match(line)
    if not m:
        continue
    t = float(m.group(3))
    if m.group(4) == "cv_run":
        frames.append(t)
    elif m.group(4) == "mali_job_slots_event":
        e = int(re.search(r"event=(\d+)", m.group(5)).group(1))
        ev.append((t, e >> 24, (e >> 16) & 0xff))
a, b = frames[0] + float(sys.argv[2]), frames[0] + float(sys.argv[3])
fr = [t for t in frames if a <= t <= b]
print(f"{len(fr) - 1} frames, {1000 * (fr[-1] - fr[0]) / (len(fr) - 1):.2f} ms each")
for slot in (0, 1):
    st_ = [t for t, ty, s in ev if s == slot and ty == 1]
    sp = [t for t, ty, s in ev if s == slot and ty in (2, 3)]
    if st_:
        sp = [t for t in sp if t >= st_[0]]
    # a job queued behind another starts its work when that one stops
    jobs, prev = [], 0
    for s0, e0 in zip(st_, sp):
        jobs.append((max(s0, prev), e0)); prev = e0
    per = {}
    busy = 0
    for i in range(len(fr) - 1):
        js = [(s, e) for s, e in jobs if fr[i] <= s < fr[i + 1]]
        for k, (s, e) in enumerate(js):
            per.setdefault(k, []).append(1000 * (e - s))
            busy += e - s
    n = len(fr) - 1
    print(f"slot {slot} ({'fragment' if slot == 0 else 'vertex/tiler/compute'}): busy {1000 * busy / n:.2f} ms/frame, "
          f"jobs/frame {sum(len(v) for v in per.values()) / n:.1f}")
    for k in sorted(per):
        v = per[k]
        if len(v) < n / 4:
            continue
        print(f"  job {k:2d}: in {100 * len(v) / n:3.0f}% of frames, median {st.median(v):6.3f} ms, mean {st.mean(v):6.3f} ms")
