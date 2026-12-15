#!/usr/bin/env python3
"""Three frames of a lib/Profile capture as a page, and the capture's summary (docs/profiling.md).

    python3 tools/perf-frames.py <trace.json> [--allocs <trace.json.allocs.txt>] [--out page.html]
        [--title TEXT] [--note TEXT]

Reads the Chrome trace a capture writes (RAE_PROFILE, RAE_PROFILE_OUT) and, with --allocs, the
allocation sites written beside it (RAE_PROFILE_ALLOC_SITES). Prints a summary: the frame times
(median, p95, how many at each refresh step), the main thread's work and its waiting, the GPU's
busy time and its passes, the Metal command buffers, the allocations a frame and their top sites.
With --out, writes an HTML page with two groups of three frames in a row: three near the median
frame, and three around a slow frame (one past 1.5 times the median) when the capture has one.
Each frame is a strip: the main thread's zones by depth and the GPU passes under them, hover for a
zone's time, the mouse wheel zooms, a drag pans, a double-click resets; beside it, the zones by
their own time. A zone takes its top-level zone's color; zones with "present" or "acquire" in their
name (the present, the wait for the screen's next drawable), and spans of the category "wait",
count as waiting, also inside a working zone.

Frames start at the zone named by --frame-zone (default "app.frame begin", app3d's frame loop);
without it in the capture, at each top-level zone named like the first one."""
import argparse
import html
import json
import statistics
import sys

PALETTE = ["#257de0", "#00b894", "#f47230", "#6a4ce2", "#f2a600", "#ee7fac", "#ec4647"]
WAIT = "#d9d9d9"
GPU = "#008a17"
RUNTIME_PREFIXES = ("rae_ext_", "rae_mem", "rae_str", "rae_string", "rae_deep_copy")


def load(path):
    data = json.load(open(path))
    return data["traceEvents"] if isinstance(data, dict) else data


def waits(name, category):
    # the frame pacer's sleep, the present, and the wait for the screen's next drawable (gpu/
    # FramePacing "drawable acquire": a GPU-bound frame waits there for the GPU)
    return category == "wait" or "present" in name or "acquire" in name


def mainSpans(events):
    """The main thread's zones as [start, end, depth, name, category, inWait], paired in the file's
    order; inWait is true for a zone inside a waiting zone"""
    spans = []
    opened = {}
    for event in [e for e in events if e.get("pid") == 1 and e.get("tid") == 0 and e.get("ph") in ("B", "E")]:
        if event["ph"] == "B":
            opened.setdefault(event["name"], []).append((event["ts"], event.get("cat", "")))
        elif opened.get(event["name"]):
            start, category = opened[event["name"]].pop()
            spans.append([start, event["ts"], 0, event["name"], category])
    spans.sort(key=lambda span: (span[0], -span[1]))
    stack = []
    for span in spans:
        while stack and stack[-1][1] <= span[0]:
            stack.pop()
        span[2] = len(stack)
        span.append(any(waits(outer[3], outer[4]) for outer in stack))
        stack.append(span)
    return spans


def frameStarts(spans, frameZone):
    starts = sorted(span[0] for span in spans if span[3] == frameZone)
    if len(starts) < 4:
        tops = [span for span in spans if span[2] == 0]
        if tops:
            starts = sorted(span[0] for span in tops if span[3] == tops[0][3])
    return starts


def busy(intervals):
    total = 0.0
    current = None
    for start, end in sorted(intervals):
        if current and start <= current[1]:
            current[1] = max(current[1], end)
        else:
            if current:
                total += current[1] - current[0]
            current = [start, end]
    if current:
        total += current[1] - current[0]
    return total


def siteName(stack):
    frames = [frame for frame in stack.split(";") if frame and not frame.startswith(RUNTIME_PREFIXES)]
    if not frames:
        return stack.split(";")[0] or "?"
    # a Rae function's C name carries its parameters' types after "_rae_"
    return frames[0].split("_rae_")[0]


def readSites(path):
    lines = open(path).read().splitlines()
    header = lines[0] if lines and lines[0].startswith("#") else ""
    counts = {}
    total = 0
    for line in lines[1:]:
        parts = line.split("|", 2)
        if len(parts) < 3 or not parts[0].isdigit():
            continue
        count = int(parts[0])
        total += count
        name = siteName(parts[2])
        counts[name] = counts.get(name, 0) + count
    return header, total, sorted(counts.items(), key=lambda item: -item[1])


def median(values):
    return statistics.median(values) if values else 0.0


def percentile(values, share):
    ordered = sorted(values)
    return ordered[min(len(ordered) - 1, int(share * len(ordered)))] if ordered else 0.0


def summary(events, spans, starts, sites):
    lines = []
    lengths = [(b - a) / 1000.0 for a, b in zip(starts, starts[1:])]
    if lengths:
        steps = {}
        for length in lengths:
            step = round(length / (1000.0 / 60.0))
            steps[step] = steps.get(step, 0) + 1
        stepText = ", ".join(f"{count} at {step * 1000.0 / 60.0:.1f} ms" for step, count in sorted(steps.items()) if step > 0)
        lines.append(f"frames: {len(lengths)}, median {median(lengths):.1f} ms, p95 {percentile(lengths, 0.95):.1f} ms ({stepText})")
    work = []
    waiting = []
    for a, b in zip(starts, starts[1:]):
        inside = [span for span in spans if a <= span[0] < b]
        tops = [span for span in inside if span[2] == 0]
        # a wait nested in a working zone (a frame zone around the whole loop body) is waiting too
        nested = sum(s[1] - s[0] for s in inside if s[2] > 0 and waits(s[3], s[4]) and not s[5])
        work.append((sum(s[1] - s[0] for s in tops if not waits(s[3], s[4])) - nested) / 1000.0)
        waiting.append((sum(s[1] - s[0] for s in tops if waits(s[3], s[4])) + nested) / 1000.0)
    if work:
        lines.append(f"main thread a frame: work {median(work):.1f} ms, waiting {median(waiting):.1f} ms (medians)")
    acquire = []
    for a, b in zip(starts, starts[1:]):
        acquire.append(sum(s[1] - s[0] for s in spans if a <= s[0] < b and s[3] == "drawable acquire") / 1000.0)
    if any(acquire):
        held = median(acquire)
        reading = ("the GPU still held the screen's drawables: the frame is GPU bound" if held >= 2.0
                   else "a drawable was free: the GPU kept up")
        lines.append(f"waiting for the screen's next drawable: {held:.1f} ms a frame (median; counted as waiting): {reading}")
    zones = {}
    for span in spans:
        zones.setdefault(span[3], []).append((span[1] - span[0]) / 1000.0)
    top = sorted(zones.items(), key=lambda item: -median(item[1]))[:8]
    lines.append("main thread zones (median ms): " + ", ".join(f"{name} {median(values):.2f}" for name, values in top))
    passes = {}
    for event in events:
        if event.get("ph") == "X" and event.get("pid") == 2 and event.get("tid") == 0:
            passes.setdefault(event["name"], []).append(event["dur"] / 1000.0)
    buffers = [(e["ts"], e["ts"] + e["dur"]) for e in events if e.get("ph") == "X" and e.get("pid") == 2 and e.get("tid") == 1]
    frames = max(1, len(starts) - 1)
    if buffers:
        lines.append(f"GPU: busy {busy(buffers) / 1000.0 / frames:.1f} ms a frame, {len(buffers) / frames:.0f} Metal command buffers a frame")
    if passes:
        ranked = sorted(passes.items(), key=lambda item: -median(item[1]))[:6]
        lines.append("GPU passes (median ms; a timestamp slot, not a cost, on a tile GPU): "
                     + ", ".join(f"{name} {median(values):.2f}" for name, values in ranked))
        if "composite" in passes:
            lines.append(f"GPU pass composite (the tone mapping and grading, and the upscale of a scene drawn below the screen's size): {median(passes['composite']):.2f} ms median slot")
    allocations = [e["args"]["v"] for e in events if e.get("name") == "mem.frame allocations"]
    if allocations:
        lines.append(f"allocations a frame: median {median(allocations):.0f}, p95 {percentile(allocations, 0.95):.0f}")
    if sites:
        header, total, ranked = sites
        lines.append("allocation sites: " + ", ".join(f"{name} {100.0 * count / max(1, total):.1f}%" for name, count in ranked[:6])
                     + (f" ({header.lstrip('# ')})" if header else ""))
    return lines


def pickFrames(starts, gpu, slow):
    lengths = [b - a for a, b in zip(starts, starts[1:])]
    if len(lengths) < 3:
        return None
    timed = set()
    for event in gpu:
        for index in range(len(starts) - 1):
            if starts[index] <= event["ts"] < starts[index + 1]:
                timed.add(index)
                break
    middle = median(lengths)
    if slow:
        picks = [(abs(lengths[i + 1] - median([l for l in lengths if l > 1.5 * middle])), i)
                 for i in range(len(lengths) - 2) if lengths[i + 1] > 1.5 * middle]
        picks = [p for p in picks if p[1] + 1 in timed] or picks
    else:
        picks = [(abs(sum(lengths[i:i + 3]) - 3 * middle), i) for i in range(len(lengths) - 2)]
        picks = [p for p in picks if p[1] in timed or p[1] + 1 in timed] or picks
    return min(picks)[1] if picks else None


def frameData(spans, starts, first, gpu, buffers, allocations, colors):
    frames = []
    for k in range(3):
        a, b = starts[first + k], starts[first + k + 1]
        inside = [s for s in spans if a <= s[0] < b]
        rows = []
        top = None
        for span in inside:
            if span[2] == 0:
                top = span[3]
            children = sum(o[1] - o[0] for o in inside if o[2] == span[2] + 1 and span[0] <= o[0] and o[1] <= span[1])
            wait = waits(span[3], span[4])
            rows.append({"s": (span[0] - a) / 1000, "e": (span[1] - a) / 1000, "d": span[2], "n": span[3],
                         "col": WAIT if wait else colors.get(top, "#9c9c9c"), "top": top, "w": wait,
                         "self": (span[1] - span[0] - children) / 1000})
        passes = [{"s": (g["ts"] - a) / 1000, "e": (g["ts"] + g["dur"] - a) / 1000, "n": g["name"]} for g in gpu if a <= g["ts"] < b]
        count = sum(1 for e in buffers if a <= e["ts"] < b)
        allocated = [v for t, v in allocations if a <= t < b + 2000]
        frames.append({"len": (b - a) / 1000, "spans": rows, "gpu": passes, "buffers": count,
                       "allocs": allocated[0] if allocated else None})
    return frames


PAGE = r"""<!doctype html><html><head><meta charset="utf-8"><title>TITLE</title>
<style>
body{font:13px -apple-system,system-ui,sans-serif;margin:20px 28px;color:#1a1a1a;background:#fff}
h1{font-size:18px;margin:0 0 4px} h2{font-size:16px;margin:26px 0 0} .sub{color:#555;margin-bottom:10px;white-space:pre-wrap}
.frame{display:grid;grid-template-columns:1fr 380px;gap:18px;margin:14px 0 20px;border-top:1px solid #ddd;padding-top:10px}
.title{font-weight:600;font-size:14px;margin-bottom:4px} .facts{color:#555;margin-bottom:8px}
svg{display:block;width:100%;background:#fff;cursor:crosshair}
table{border-collapse:collapse;width:100%;font-size:12px} td{padding:2px 6px;border-bottom:1px solid #eee}
td.n{text-align:right;font-variant-numeric:tabular-nums;white-space:nowrap}
.sw{display:inline-block;width:10px;height:10px;border-radius:2px;margin-right:6px;vertical-align:-1px}
#tip{position:fixed;pointer-events:none;background:#fff;border:1px solid #ccc;border-radius:6px;padding:6px 8px;box-shadow:0 2px 8px rgba(0,0,0,.15);font-size:12px;display:none;max-width:420px}
.legend span{margin-right:16px;white-space:nowrap} pre{background:#f6f6f6;padding:8px 10px;border-radius:6px;white-space:pre-wrap;font-size:12px}
</style></head><body>
<h1>TITLE</h1><div class="sub">NOTE</div>
<pre>SUMMARY</pre>
<div class="legend" id="legend"></div>
<div id="groups"></div><div id="tip"></div>
<script>
const GROUPS = DATA, LEGEND = COLORS, WAIT = "#d9d9d9", GPU = "#008a17";
document.getElementById("legend").innerHTML = Object.entries(LEGEND).map(([n, c]) => `<span><i class="sw" style="background:${c}"></i>${n} and what it calls</span>`).join("")
  + `<span><i class="sw" style="background:${WAIT}"></i>waiting (present)</span><span><i class="sw" style="background:${GPU}"></i>GPU pass</span>`;
const tip = document.getElementById("tip");
const esc = s => s.replace(/&/g, "&amp;").replace(/</g, "&lt;");
GROUPS.forEach(group => {
  const h = document.createElement("h2"); h.textContent = group.title; document.getElementById("groups").appendChild(h);
  group.frames.forEach((f, fi) => {
    const box = document.createElement("div"); box.className = "frame";
    const tops = f.spans.filter(s => s.d === 0);
    const work = tops.filter(s => !s.w).reduce((a, s) => a + s.e - s.s, 0), wait = tops.filter(s => s.w).reduce((a, s) => a + s.e - s.s, 0);
    const gpuMs = f.gpu.reduce((a, g) => a + g.e - g.s, 0);
    const left = document.createElement("div");
    left.innerHTML = `<div class="title">Frame ${fi + 1}: ${f.len.toFixed(1)} ms</div><div class="facts">main thread work ${work.toFixed(1)} ms, waiting ${wait.toFixed(1)} ms · GPU passes ${f.gpu.length ? gpuMs.toFixed(1) + " ms" : "not timed this frame"} · ${f.buffers} Metal command buffers${f.allocs != null ? " · " + f.allocs.toLocaleString() + " allocations" : ""}</div>`;
    const W = 1000, rowH = 22, depths = Math.max(1, ...f.spans.map(s => s.d + 1)), rows = [];
    f.gpu.sort((a, b) => a.s - b.s).forEach(g => { let r = 0; while (rows[r] !== undefined && rows[r] > g.s) r++; rows[r] = g.e; g.r = r; });
    const gTop = depths * rowH + 34, H = gTop + Math.max(1, rows.length) * rowH + 30;
    const svg = document.createElementNS("http://www.w3.org/2000/svg", "svg"); svg.setAttribute("viewBox", `0 0 ${W} ${H}`); svg.style.height = H + "px";
    let v0 = 0, v1 = f.len;
    const label = (x, y, w, text) => { const fit = Math.floor((w - 6) / 6.2); return fit >= 3 ? `<text x="${Math.max(x, 0) + 3}" y="${y + 14}" font-size="11" fill="#111" pointer-events="none">${esc(text.length <= fit ? text : text.slice(0, fit - 1) + "…")}</text>` : ""; };
    function draw() {
      const x = t => (t - v0) / (v1 - v0) * W; let s = "";
      const steps = [0.05, 0.1, 0.2, 0.5, 1, 2, 5, 10, 20], step = steps.find(st => (v1 - v0) / st <= 12) || 20;
      for (let t = Math.ceil(v0 / step) * step; t <= v1; t += step) s += `<line x1="${x(t)}" x2="${x(t)}" y1="0" y2="${H - 18}" stroke="#eee"/><text x="${x(t) + 2}" y="${H - 5}" font-size="10" fill="#888">${+t.toFixed(2)} ms</text>`;
      s += `<text x="2" y="12" font-size="11" fill="#555">main thread</text>`;
      f.spans.forEach((b, i) => { const a = x(b.s), w = Math.max(0.6, x(b.e) - a); if (a > W || a + w < 0) return; const y = 16 + b.d * rowH;
        s += `<rect data-k="s${i}" x="${a}" y="${y}" width="${w}" height="${rowH - 3}" rx="2" fill="${b.col}" stroke="#fff"/>` + label(a, y, w, b.n); });
      s += `<text x="2" y="${gTop - 6}" font-size="11" fill="#555">GPU passes</text>`;
      f.gpu.forEach((g, i) => { const a = x(g.s), w = Math.max(0.6, x(g.e) - a), y = gTop + g.r * rowH;
        s += `<rect data-k="g${i}" x="${a}" y="${y}" width="${w}" height="${rowH - 3}" rx="2" fill="${GPU}" stroke="#fff"/>` + label(a, y, w, g.n); });
      svg.innerHTML = s;
    }
    draw();
    svg.addEventListener("mousemove", ev => { const k = ev.target.getAttribute && ev.target.getAttribute("data-k"); if (!k) { tip.style.display = "none"; return; }
      const o = k[0] === "s" ? f.spans[+k.slice(1)] : f.gpu[+k.slice(1)];
      tip.innerHTML = `<b>${esc(o.n)}</b><br>${(o.e - o.s).toFixed(3)} ms${o.self != null ? `, its own ${o.self.toFixed(3)} ms` : ""}<br>from ${o.s.toFixed(2)} to ${o.e.toFixed(2)} ms${o.top && o.top !== o.n ? `<br><span style="color:#666">in ${esc(o.top)}</span>` : ""}`;
      tip.style.display = "block"; tip.style.left = (ev.clientX + 14) + "px"; tip.style.top = (ev.clientY + 14) + "px"; });
    svg.addEventListener("mouseleave", () => tip.style.display = "none");
    svg.addEventListener("wheel", ev => { ev.preventDefault(); const r = svg.getBoundingClientRect(), t = v0 + (ev.clientX - r.left) / r.width * (v1 - v0), z = ev.deltaY > 0 ? 1.25 : 0.8;
      v0 = Math.max(0, t - (t - v0) * z); v1 = Math.min(f.len, t + (v1 - t) * z); if (v1 - v0 < 0.02) v1 = v0 + 0.02; draw(); }, { passive: false });
    let drag = null; svg.addEventListener("mousedown", ev => drag = { x: ev.clientX, v0, v1 }); window.addEventListener("mouseup", () => drag = null);
    window.addEventListener("mousemove", ev => { if (!drag) return; const r = svg.getBoundingClientRect(), d = (ev.clientX - drag.x) / r.width * (drag.v1 - drag.v0);
      let a = drag.v0 - d, b = drag.v1 - d; if (a < 0) { b -= a; a = 0; } if (b > f.len) { a -= b - f.len; b = f.len; } v0 = a; v1 = b; draw(); });
    svg.addEventListener("dblclick", () => { v0 = 0; v1 = f.len; draw(); });
    left.appendChild(svg); box.appendChild(left);
    const own = {}; f.spans.forEach(s => { own[s.n] = own[s.n] || { t: 0, col: s.col }; own[s.n].t += s.self; });
    const ranked = Object.entries(own).sort((a, b) => b[1].t - a[1].t).slice(0, 16);
    const gpuOwn = {}; f.gpu.forEach(g => gpuOwn[g.n] = (gpuOwn[g.n] || 0) + g.e - g.s);
    const gRanked = Object.entries(gpuOwn).sort((a, b) => b[1] - a[1]).slice(0, 8);
    const right = document.createElement("div");
    right.innerHTML = `<div class="title">Where the main thread's time went (own time)</div><table>${ranked.map(([n, o]) => `<tr><td><i class="sw" style="background:${o.col}"></i>${esc(n)}</td><td class="n">${o.t.toFixed(2)} ms</td><td class="n">${(o.t / f.len * 100).toFixed(0)}%</td></tr>`).join("")}</table>`
      + (gRanked.length ? `<div class="title" style="margin-top:10px">GPU passes</div><table>${gRanked.map(([n, t]) => `<tr><td><i class="sw" style="background:${GPU}"></i>${esc(n)}</td><td class="n">${t.toFixed(2)} ms</td></tr>`).join("")}</table>` : "");
    box.appendChild(right); document.getElementById("groups").appendChild(box);
  });
});
</script></body></html>"""


def main():
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("trace")
    parser.add_argument("--allocs", default="")
    parser.add_argument("--out", default="")
    parser.add_argument("--title", default="Three frames of a capture")
    parser.add_argument("--note", default="")
    parser.add_argument("--frame-zone", default="app.frame begin")
    args = parser.parse_args()
    events = load(args.trace)
    spans = mainSpans(events)
    starts = frameStarts(spans, args.frame_zone)
    if len(starts) < 4:
        print("perf-frames: fewer than 4 frames in the capture", file=sys.stderr)
        return 1
    # a zone open across a frame's end is a zone left open: the frame's own parts only
    longest = 2.5 * percentile([b - a for a, b in zip(starts, starts[1:])], 0.99)
    spans = [s for s in spans if s[1] - s[0] <= longest]
    sites = readSites(args.allocs) if args.allocs else None
    lines = summary(events, spans, starts, sites)
    for line in lines:
        print(line)
    if not args.out:
        return 0
    colors = {}
    for span in spans:
        if span[2] == 0 and not waits(span[3], span[4]) and span[3] not in colors:
            colors[span[3]] = PALETTE[len(colors)] if len(colors) < len(PALETTE) else "#9c9c9c"
    gpu = [e for e in events if e.get("ph") == "X" and e.get("pid") == 2 and e.get("tid") == 0]
    buffers = [e for e in events if e.get("ph") == "X" and e.get("pid") == 2 and e.get("tid") == 1]
    allocations = sorted((e["ts"], e["args"]["v"]) for e in events if e.get("name") == "mem.frame allocations")
    groups = []
    typical = pickFrames(starts, gpu, slow=False)
    if typical is not None:
        groups.append({"title": "Three frames near the median", "frames": frameData(spans, starts, typical, gpu, buffers, allocations, colors)})
    slow = pickFrames(starts, gpu, slow=True)
    if slow is not None:
        groups.append({"title": "Three frames around a slow one", "frames": frameData(spans, starts, slow, gpu, buffers, allocations, colors)})
    page = (PAGE.replace("TITLE", html.escape(args.title)).replace("NOTE", html.escape(args.note))
            .replace("SUMMARY", html.escape("\n".join(lines))).replace("DATA", json.dumps(groups))
            .replace("COLORS", json.dumps(colors)))
    open(args.out, "w").write(page)
    print(f"perf-frames: wrote {args.out}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
