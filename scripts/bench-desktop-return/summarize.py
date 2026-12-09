#!/usr/bin/env python3
"""Join successful Vulkan frames to independently decoded desktop pixels."""
import argparse
import json
import math
import statistics
from pathlib import Path


def records(filename, tag):
    lines = Path(filename).read_text(errors="replace").splitlines()
    return [line.split()[1:] for line in lines if line.startswith(tag + " ")]


def percentile(xs, fraction):
    return sorted(xs)[math.ceil(len(xs) * fraction) - 1] if xs else None


def summarize(guest, observer):
    presents = [(int(i), int(s), float(t)) for i, s, t in records(guest, "PRESENT")]
    if [r[0] for r in presents] != list(range(1, 241)):
        raise ValueError("incomplete or duplicate source presents")
    visible = [(int(i), int(s), float(t)) for i, s, t in records(observer, "VISIBLE")]
    expected = {i: s for i, s, _ in presents}
    if any(expected.get(i) != state for i, state, _ in visible):
        raise ValueError("observed state differs from rendered state")
    if len(visible) < 2:
        raise ValueError("fewer than two source-validated observations")
    observed_ids = set()
    unique = []
    regressions = []
    for observation in visible:
        frame, state, when = observation
        if observed_ids and frame < max(observed_ids):
            regressions.append({"frame":frame,"previous_max":max(observed_ids),"time_ms":when})
        if frame not in observed_ids:
            observed_ids.add(frame)
            unique.append(observation)
    ids = [r[0] for r in unique]
    gaps = [b[2]-a[2] for a,b in zip(unique, unique[1:])]
    latency = []
    inputs = [(int(i),int(s),float(t)) for i,s,t in records(observer,"INPUT")]
    for idx, (_, state, start) in enumerate(inputs):
        until = inputs[idx+1][2] if idx+1 < len(inputs) else math.inf
        prior = max((i for i,_,t in visible if t <= start), default=0)
        response = next((t for i, shown, t in visible if start <= t < until and i>prior and shown == state), None)
        if response is not None:
            latency.append(response - start)
    keys = [(int(i),float(t)) for i,t in records(guest, "KEY")]
    if keys and [i for i,_ in keys] != list(range(1,len(keys)+1)):
        raise ValueError("out-of-order input delivery in the original HWND")
    cadence = records(observer, "SAMPLING")
    count,p95,maximum = cadence[-1] if cadence else (0,0,0)
    source_gaps = [b[2]-a[2] for a,b in zip(presents,presents[1:])]
    return {
        "submitted":len(presents), "source_present_fps":1000*len(source_gaps)/sum(source_gaps),
        "source_interval_p95_ms":percentile(source_gaps,.95), "polls":int(count),
        "poll_interval_p95_ms":float(p95), "poll_interval_max_ms":float(maximum), "visible_unique":len(ids), "transitions":len(visible),
        "replayed_observations":len(visible)-len(ids), "backward_observations":len(regressions), "backward_events":regressions,
        "unobserved":len(presents)-len(ids), "unobserved_ids":sorted(set(expected)-set(ids)),
        "observed_span_ms":round(sum(gaps),3), "unique_visible_fps":1000*len(gaps)/sum(gaps),
        "first_id":ids[0], "last_id":ids[-1],
        "visible_interval_p95_ms":percentile(gaps,.95), "inputs":len(inputs),
        "key_downs_at_hwnd":len(keys), "input_responses":len(latency), "input_latency_ms":latency,
        "input_to_visible_median_ms":statistics.median(latency) if latency else None,
        "input_to_visible_p95_ms":percentile(latency,.95)
    }


if __name__ == "__main__":
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("guest")
    ap.add_argument("observer")
    args = ap.parse_args()
    print(json.dumps(summarize(args.guest,args.observer),indent=2))
