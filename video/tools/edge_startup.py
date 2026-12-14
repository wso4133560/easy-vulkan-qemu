"""First-play gates for the ordinary Edge AV1 page, independent of DDI tracing."""
import argparse
import json
import math
import statistics
from pathlib import Path


def inspect_play(run):
    """Use rVFC's now/mediaTime for cadence, currentTime for quality snapshots.

    Include intervals straddling the end of the first second. Neither the
    play-to-first latency nor the final onended snapshot is a frame interval.
    """
    frames = run["frames"]
    clock = run["mediaClock"]
    # A final requestVideoFrameCallback may be delivered just after onended.
    # Keep that frame. Skip only the independently identifiable terminal
    # quality snapshot for pairing, and require identical final counters.
    callbacks = clock
    if (len(clock) >= 2 and len(frames) >= 2 and clock[-2][5] is None
            and clock[-1][5] is not None and frames[-1][1] > 1
            and clock[-2][1] == clock[-1][1] == run.get("duration")
            and clock[-2][3:5] == clock[-1][3:5] == [run["total"], run["dropped"]]):
        callbacks = clock[:-2] + clock[-1:]
    elif not clock or clock[-1][5] is not None:
        raise ValueError("missing end-of-playback quality sample")
    if (not run["ended"] or len(frames) < 2 or len(clock) != len(frames) + 1
            or clock[-1][4] != run["dropped"]
            or not 0 <= run["dropped"] <= run["total"] or run["total"] <= 0):
        raise ValueError("incomplete playback or mismatched quality samples")
    for frame, sample in zip(frames, callbacks):
        if (frame[1] != sample[5] or not all(math.isfinite(x) for x in
                (frame[0], frame[1], sample[0], sample[1], sample[4]))):
            raise ValueError("missing or invalid callback sample")
    if (frames[0][1] >= 1 or frames[-1][1] < 1 or clock[0][1] > 1
            or clock[0][4] < 0 or any(y[4] < x[4] or y[1] < x[1] or y[0] < x[0]
                                     for x, y in zip(clock, clock[1:]))):
        raise ValueError("first second missing or playback clock reset")
    gaps = []
    for a, b in zip(frames, frames[1:]):
        if b[0] < a[0] or b[1] < a[1]:
            raise ValueError("out-of-order frames")
        if a[1] < 1:
            gaps.append(b[0] - a[0])
    return dict(total=run["total"], dropped=run["dropped"],
                by1=next(x[4] for x in reversed(clock) if x[1] <= 1),
                first_ms=frames[0][0] - run["playMs"], gap_ms=max(gaps))


def evaluate(plays):
    if not plays:
        raise ValueError("no first plays")
    total = sum(p["total"] for p in plays)
    dropped = sum(p["dropped"] for p in plays)
    gaps = [p["gap_ms"] for p in plays]
    over = sum(g > 80 for g in gaps)
    enough = len(plays) >= 10
    return dict(count=len(plays), total=total, dropped=dropped,
                by1=sum(p["by1"] for p in plays), percent=100*dropped/total,
                median_gap_ms=statistics.median(gaps), peak_gap_ms=max(gaps),
                over_80ms=over, enough_runs=enough,
                cadence_pass=enough and dropped*100 < total and not over)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("pages", type=Path, nargs="+")
    args = parser.parse_args()
    plays = {}
    for path in args.pages:
        page = json.loads(path.read_text(encoding="utf-8-sig"))
        if (page["round"] in plays or page.get("error") or page.get("forcePaint")
                or not page.get("visibility") or not all(v[2] == "visible" and
                    (v[0] == "script" or v[3]) for v in page["visibility"])):
            parser.error(f"{path}: duplicate, failed or background playback")
        run = page["runs"][0]
        if (run["index"] != 1 or run.get("anchors") or run["total"] != 150
                or (run["width"], run["height"], run["duration"]) != (1280, 720, 6)):
            parser.error(f"{path}: expected uninstrumented 720p first play")
        plays[page["round"]] = inspect_play(run)
    print(json.dumps(dict(plays=plays, summary=evaluate(list(plays.values()))), indent=2))


if __name__ == "__main__":
    main()
