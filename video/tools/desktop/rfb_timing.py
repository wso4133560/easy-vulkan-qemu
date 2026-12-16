"""Measure RFB transport stalls across mismatched stream and WebSocket chunks.

Uses timestamps and byte counts only. The upstream may split/coalesce chunks:
correlate the last byte of each received chunk, never treat a chunk as a frame.
"""
import argparse
from bisect import bisect_left
import csv
import json
import math
from pathlib import Path
from statistics import mean, median


def _ends(records):
    ends = []
    total, previous = 0, -1
    for ts, size in records:
        if type(ts) is not int or type(size) is not int or ts < previous or size <= 0:
            raise ValueError("non-monotonic time or invalid length")
        total += size
        previous = ts
        ends.append(total)
    if not ends:
        raise ValueError("empty byte stream")
    return ends


def match(source, observer, uncertainty):
    """Return (send_us, receive_us, signed_elapsed_us, bytes) for each receive."""
    if type(uncertainty) is not int or uncertainty < 0:
        raise ValueError("invalid clock margin")
    sent = _ends(source)
    received = _ends(observer)
    if sent[-1] != received[-1]:
        raise ValueError("unmatched stream length; end the sample after the console is idle")
    pairs = []
    for end, (recv, size) in zip(received, observer):
        start = source[bisect_left(sent, end)][0]
        if recv < start - uncertainty:
            raise ValueError("clock mismatch exceeds the allowed uncertainty")
        pairs.append((start, recv, recv - start, size))
    return pairs


def window(pairs, begin, end):
    """Include transfers which overlap [begin, end), including a delayed first image."""
    if end <= begin:
        raise ValueError("empty timing window")
    return [p for p in pairs if (min(p[:2]) < end and max(p[:2]) > begin)
            or p[0] == p[1] == begin]


def summarize(pairs, uncertainty):
    elapsed = sorted(t[2] for t in pairs)
    n = len(elapsed)
    # A negative estimate near zero is within the clock uncertainty. Keep
    # signed values in match(), never present them as negative link delays.
    def lower(order):
        if not n:
            return None
        return max(0, elapsed[math.ceil(n * order / 100) - 1] - uncertainty) / 1000
    return dict(chunks=n, bytes=sum(t[3] for t in pairs),
                within_uncertainty=sum(abs(v) <= uncertainty for v in elapsed),
                over_100ms=sum(v - uncertainty > 100_000 for v in elapsed),
                peak_lower_bound_ms=lower(100), p95_lower_bound_ms=lower(95))


def clock_rate(probes, first, last):
    """Independent echo observations (viewer send, host, viewer return, RTT).

    Estimate *only* the relative rate. The page's midpoint sample remains
    the offset anchor. No display events are used to choose the correction.
    """
    bins = {}
    previous = server_time = returned = -1
    for send, host, recv, rtt in probes:
        if (send <= previous or host < server_time or recv < returned
                or rtt != recv - send or rtt < 0):
            raise ValueError("invalid independent echo sequence")
        previous, server_time, returned = send, host, recv
        if rtt <= 20000:
            stamp = (send + recv) / 2
            index = (send - probes[0][0]) // 10_000_000
            bins.setdefault(index, []).append((rtt, stamp, host - stamp))
    points = []
    for samples in bins.values():
        if len(samples) >= 6:
            head = sorted(samples)[:10]
            points.append((median(q[1] for q in head), median(q[2] for q in head)))
    if len(points) < 4 or probes[0][1] > first or probes[-1][1] < last:
        raise ValueError("independent echo does not cover the full session")
    if (points[-1][0] - points[0][0] < 25_000_000 or
            any(b[0] - a[0] > 23_000_000 for a, b in zip(points, points[1:]))):
        raise ValueError("insufficient echo density")
    x0 = mean(x for x, y in points)
    y0 = mean(y for x, y in points)
    slope = sum((x-x0)*(y-y0) for x, y in points) / sum((x-x0)**2 for x, y in points)
    residual = max(abs(y-y0-(x-x0)*slope) for x, y in points)
    if abs(slope) > .0005 or residual > 2000:
        raise ValueError("unstable independent clock")
    return dict(rate_ppm=round(slope * 1e6, 4), peak_residual_us=math.ceil(residual),
                bins=len(points))


def adjust(ts, anchor, fit):
    return ts + round((ts - anchor) * fit['rate_ppm'] * 1e-6)


def analyze(root, echo=None):
    client = root / "client"
    ready = (client / "ready").read_text(encoding="utf-8")
    if not ready.startswith("connected "):
        raise ValueError("no viewer")
    rtt = float(json.loads(ready[10:])["rtt_ms"])
    if not math.isfinite(rtt) or rtt < 0:
        raise ValueError("invalid clock probe")
    # Allow the entire best setup round trip plus 2 ms for timestamp precision
    # and drift. This is a chosen error budget, not a synchronization proof.
    budget = math.ceil(rtt * 1000) + 2000
    data = json.loads((client / "received.json").read_bytes())
    if data.get("overflow"):
        raise ValueError("viewer events were truncated")
    with (client / "wire.csv").open(newline="") as f:
        tx = [(int(r["start_us"]), int(r["bytes"])) for r in csv.DictReader(f)]
    with (client / "request.csv").open(newline="") as f:
        rx = [(int(t), int(n)) for t, n in csv.reader(f)]
    if not tx or not rx:
        raise ValueError("empty byte stream")
    anchor = tx[0][0]
    fit = None
    if echo:
        with Path(echo).open(newline="") as inp:
            probes = [tuple(int(r[k]) for k in ("send_us", "host_us", "return_us", "rtt_us"))
                      for r in csv.DictReader(inp)]
        fit = clock_rate(probes, anchor, max(tx[-1][0], rx[-1][0]))
        budget += fit["peak_residual_us"]
        for channel in ("sent", "received", "busy"):
            data[channel] = [(adjust(ts, anchor, fit), size) for ts, size in data[channel]]
    down = match(tx, data["received"], budget)
    up = match(data["sent"], rx, budget)
    result = dict(clock_fit=fit, clock_budget_us=budget, batched=data["batched"],
                  down=summarize(down, budget), up=summarize(up, budget))
    if (root / "content.json").is_file():
        with (root / "canvas.csv").open(newline="") as f:
            if sum(1 for _ in csv.DictReader(f)) != data["shown"]:
                raise ValueError("missing samples")
        reports = []
        for play in json.loads((root / "content.json").read_bytes())["canvas"]:
            start, stop = play["start"], play["end"]
            if fit:
                start, stop = adjust(start, anchor, fit), adjust(stop, anchor, fit)
            if start >= stop:
                raise ValueError("expected two or more samples")
            reports.append(dict(start_us=start, end_us=stop,
                                unique=play["unique"], unknown=play["unknown"],
                                down=summarize(window(down, start, stop), budget),
                                up=summarize(window(up, start, stop), budget),
                                client_long_tasks=(None if data.get("longTasks") is False else
                                                   sum(t < stop and t + dt > start
                                                       for t, dt in data["busy"]))))
        result["plays"] = reports
    return result


if __name__ == "__main__":
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("run", type=Path, help="trial directory containing client/")
    p.add_argument("--echo", type=Path, help="independent concurrent echo CSV for rate correction")
    args = p.parse_args()
    print(json.dumps(analyze(args.run, args.echo), indent=2, allow_nan=False))

