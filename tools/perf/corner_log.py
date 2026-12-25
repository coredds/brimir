# corner_log.py <log> [from-frame]: what the vertex tracker (VDP1 exact corners) recovers, and how much smoother the
# corners move with it, from a log of brimir_bench --vertex-tracking --corner-log <log> (56-byte records,
# VertexTracker::LogCommand)
import collections
import struct
import sys

REC = struct.Struct('<II16H8h'); ONE = 4096.0; UNK = -0x8000
def s13(v): return ((v & 0x1FFF) ^ 0x1000) - 0x1000
def load(path, start=0):
    data = open(path, 'rb').read()
    data = data[:len(data) // 56 * 56]
    frames = collections.OrderedDict()
    for r in REC.iter_unpack(data):
        if r[0] >= start: frames.setdefault(r[0], []).append(r)
    return frames
def main():
    path = sys.argv[1]; start = int(sys.argv[2]) if len(sys.argv) > 2 else 0
    frames = load(path, start)
    tot = known = nonzero = full = cmds = 0
    fr = []; bytype = collections.Counter(); bytk = collections.Counter(); worst = []
    big = 0
    prev = None; hist = []
    for f, rs in frames.items():
        t = k = 0
        for r in rs:
            ty = r[2] & 0xF; n = 4 if ty == 6 else 8; fs = r[18:18 + n]
            kn = sum(x != UNK for x in fs)
            t += n; k += kn; cmds += 1; full += kn == n
            nonzero += sum(x != UNK and x != 0 for x in fs)
            bytype[ty] += n; bytk[ty] += kn
            for x in fs:
                if x != UNK:
                    fr.append(x / ONE)
                    big += abs(x) > ONE
        tot += t; known += k
        if t: worst.append((k / t, f, t // 8))
        key = [r[2:10] + r[8:18] for r in rs]
        if key != prev: hist.append((f, rs))
        prev = key
    if not tot: print(path, 'no 3D commands'); return
    worst.sort()
    m = sum(fr) / max(1, len(fr))
    q = sorted(fr); p = lambda a: q[min(len(q) - 1, int(a * len(q)))] if q else 0
    print(f'{path.split("/")[-1]}: frames {len(frames)} ({len(hist)} different) commands/frame {cmds/len(frames):.0f} known {100*known/tot:.2f}% '
          f'nonzero {100*nonzero/tot:.2f}% fully-known commands {100*full/cmds:.2f}% | mean frac {m:.3f} p1 {p(.01):.2f} p10 {p(.1):.2f} p50 {p(.5):.2f} '
          f'p90 {p(.9):.2f} p99 {p(.99):.2f} |f|>1px {100*big/max(1,len(fr)):.2f}%')
    print('   by type', {t: f'{100*bytk[t]/bytype[t]:.2f}% of {bytype[t]//8}' for t in sorted(bytype)}, '| worst frames', [(f'{100*a:.1f}%', f) for a, f, _ in worst[:4]],
          '| frames >=95%:', f'{100*sum(w[0] >= .95 for w in worst)/len(worst):.1f}%')
    # wobble: second difference of the same corner over three successive different frames, integer against exact
    def index(rs):
        d = {}
        seen = collections.Counter()
        for r in rs:
            w = r[2:18]; base = (w[0], w[2], w[3], w[4], w[5])
            d.setdefault(base, []).append(r)
        return {k: v[0] for k, v in d.items() if len(v) == 1}
    si = []; se = []; n = 0; fx = []; fy = []
    for _, rs in hist:
        for r in rs:
            fx += [v / ONE for v in r[18:26:2] if v != UNK]; fy += [v / ONE for v in r[19:26:2] if v != UNK]
    print(f'   mean frac x {sum(fx)/len(fx):.3f} y {sum(fy)/len(fy):.3f}')
    ix = [index(rs) for _, rs in hist]
    for a, b, c, fa, fb, fc in zip(ix, ix[1:], ix[2:], hist, hist[1:], hist[2:]):
        if fb[0] - fa[0] != fc[0] - fb[0]: continue
        for k in a.keys() & b.keys() & c.keys():
            ra, rb, rc = a[k], b[k], c[k]
            for i in range(8 if (ra[2] & 0xF) != 6 else 4):
                if UNK in (ra[18 + i], rb[18 + i], rc[18 + i]): continue
                p = [s13(r[8 + i]) for r in (ra, rb, rc)]
                e = [x + r[18 + i] / ONE for x, r in zip(p, (ra, rb, rc))]
                v = abs(e[2] - e[0]) / 2
                if v > 8 or max(map(abs, p)) > 600 or v == 0: continue
                a2 = abs(p[0] - 2 * p[1] + p[2]); b2 = abs(e[0] - 2 * e[1] + e[2])
                if a2 > 4 or b2 > 4 or v > 3: continue
                n += 1; si.append(a2); se.append(b2)
    if n:
        md = lambda a: sorted(a)[len(a) // 2]
        print(f'   wobble: corners moving under 3 px/frame, {n} samples: jitter mean rounded {sum(si)/n:.3f} exact {sum(se)/n:.3f}; median {md(si):.3f} / {md(se):.3f}; jumps of 1 px or more {100*sum(x >= 1 for x in si)/n:.1f}% / {100*sum(x >= 1 for x in se)/n:.1f}%')
main()
