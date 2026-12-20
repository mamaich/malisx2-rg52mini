#!/usr/bin/env python3
# hwsum.py <layout.xml> <out>... - where the GPU time goes, from mhwc totals (mhwc.c here):
# per frame ("F <frames>" in the file) the GPU, tiler and fragment busy time, what the shader core
# did per active cycle (instructions, texture filtering, load/store, varyings), how many quads the
# early and late depth tests and forward pixel kill dropped, and external memory traffic. Raw
# counters stay in hwc-ana.py. Ratios per cycle are of the core's own maxima only roughly: the
# engine count and texture rate of this G52 are not read from the hardware here.
import sys
import xml.etree.ElementTree as ET

layout = ET.parse(sys.argv[1]).getroot()
names = {}
order = {"GPU Front-end": 0, "Tiler": 1, "Memory System": 2, "Shader Core": 3}
for blk in layout.iter("CounterBlock"):
    t = order.get(blk.get("type"))
    if t is not None:
        for c in blk.iter("Counter"):
            names[(t, int(c.get("index")))] = c.get("name")


def load(path):
    v, ns, cyc, frames = {}, 0, 0, 0
    for line in open(path):
        p = line.split()
        if not p:
            continue
        if p[0] == "T":
            ns, cyc = int(p[1]), int(p[2])
        elif p[0] == "F":
            frames = int(p[1])
        elif p[0] == "C":
            n = names.get((int(p[1]), int(p[3])), p[1] + ":" + p[3])
            v[n] = v.get(n, 0) + int(p[4])
    return v, ns, cyc, frames


rows = []
for path in sys.argv[2:]:
    v, ns, cyc, fr = load(path)
    g = lambda k: v.get(k, 0)
    f = max(fr, 1)
    core = max(g("EXEC_CORE_ACTIVE"), 1)
    gpu = max(g("GPU_ACTIVE"), 1)
    mhz = cyc / (ns / 1e3) if ns else 0
    quads = max(g("FRAG_QUADS_RAST"), 1)
    ls = g("LS_MEM_READ_FULL") + g("LS_MEM_READ_SHORT") + g("LS_MEM_WRITE_FULL") + g("LS_MEM_WRITE_SHORT") + g("LS_MEM_ATOMIC")
    r = [
        ("frames in the window", "%d" % fr),
        ("fps", "%.1f" % (fr / (ns / 1e9)) if ns else "-"),
        ("GPU clock, MHz", "%.0f" % mhz),
        ("GPU busy ms/frame", "%.2f" % (g("GPU_ACTIVE") / f / mhz / 1e3) if mhz else "-"),
        ("GPU busy % of the window", "%.0f" % (100 * g("GPU_ACTIVE") / max(cyc, 1))),
        ("fragment slot ms/frame", "%.2f" % (g("JS0_ACTIVE") / f / mhz / 1e3) if mhz else "-"),
        ("vertex/tiler slot ms/frame", "%.2f" % (g("JS1_ACTIVE") / f / mhz / 1e3) if mhz else "-"),
        ("tiler active % of GPU busy", "%.0f" % (100 * g("TILER_ACTIVE") / gpu)),
        ("core active % of GPU busy", "%.0f" % (100 * g("EXEC_CORE_ACTIVE") / gpu)),
        ("frag active % of GPU busy", "%.0f" % (100 * g("FRAG_ACTIVE") / gpu)),
        ("instructions / core cycle", "%.2f" % (g("EXEC_INSTR_COUNT") / core)),
        ("texture filter ops / core cycle", "%.2f" % (g("TEX_FILT_NUM_OPERATIONS") / core)),
        ("load/store ops / core cycle", "%.2f" % (ls / core)),
        ("varying slots / core cycle", "%.2f" % ((g("VARY_SLOT_32") + g("VARY_SLOT_16")) / core)),
        ("starving instr. issue % of core", "%.0f" % (100 * g("EXEC_INSTR_STARVING") / core)),
        ("triangles/frame", "%.0f" % (g("TRIANGLES") / f)),
        ("  culled %", "%.0f" % (100 * g("PRIM_CULLED") / max(g("TRIANGLES"), 1))),
        ("quads rasterized/frame", "%.0f" % (g("FRAG_QUADS_RAST") / f)),
        ("  early ZS tested %", "%.0f" % (100 * g("FRAG_QUADS_EZS_TEST") / quads)),
        ("  early ZS killed %", "%.1f" % (100 * g("FRAG_QUADS_EZS_KILL") / quads)),
        ("  late ZS tested %", "%.0f" % (100 * g("FRAG_LZS_TEST") / quads)),
        ("  late ZS killed %", "%.1f" % (100 * g("FRAG_LZS_KILL") / quads)),
        ("  FPK killer quads %", "%.1f" % (100 * g("QUAD_FPK_KILLER") / quads)),
        ("  FPK unit active % of frag", "%.0f" % (100 * g("FRAG_FPK_ACTIVE") / max(g("FRAG_ACTIVE"), 1))),
        ("core cycles / rasterized quad", "%.1f" % (g("EXEC_CORE_ACTIVE") / quads)),
        ("instructions / rasterized quad", "%.1f" % (g("EXEC_INSTR_COUNT") / quads)),
        ("texture ops / rasterized quad", "%.2f" % (g("TEX_FILT_NUM_OPERATIONS") / quads)),
        ("blend shader calls/frame", "%.0f" % (g("CALL_BLEND_SHADER") / f)),
        ("tiles/frame", "%.0f" % (g("FRAG_PTILES") / f)),
        ("  unchanged (eliminated) %", "%.0f" % (100 * g("FRAG_TRANS_ELIM") / max(g("FRAG_PTILES"), 1))),
        ("ext. read MB/frame", "%.1f" % (g("L2_EXT_READ_BEATS") * 16 / f / 1e6)),
        ("ext. write MB/frame", "%.1f" % (g("L2_EXT_WRITE_BEATS") * 16 / f / 1e6)),
        ("  texture reads MB/frame", "%.1f" % (g("BEATS_RD_TEX_EXT") * 16 / f / 1e6)),
        ("  tile writes MB/frame", "%.1f" % (g("BEATS_WR_TIB") * 16 / f / 1e6)),
    ]
    rows.append((path.split("/")[-1][:18], r))
print("%-34s" % "" + "".join("%19s" % n for n, _ in rows))
for i, (k, _) in enumerate(rows[0][1]):
    print("%-34s" % k + "".join("%19s" % r[i][1] for _, r in rows))
