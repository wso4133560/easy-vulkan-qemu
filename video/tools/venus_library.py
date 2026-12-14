"""Read the opt-in DXVK library events in one 32x32 startup transfer."""
import argparse
import json
from pathlib import Path

import venus_timeline as vt


def only(rows, kind):
    found = list(rows)
    if len(found) != 1:
        raise ValueError(f"expected one {kind}, found {len(found)}")
    return found[0]


def snapshot(events, submit, wait):
    """Restrict retrospective records to this transfer and its real copy thread."""
    start, end = wait["start"], wait["end"]
    history = [x for x in events if 57 <= x["kind"] <= 76
               and all(x[t] == wait[t] for t in ("pid", "seq", "view"))]
    if not 0 < len(history) < 64:
        raise ValueError("missing or potentially truncated snapshot")
    copy = only((e for e in history if e["stage"] == "cs-copy"
                 and submit <= e["start"] <= e["end"] <= end), "copy")
    cs = copy["thread"]

    def matches(key, tid):
        return [e for e in history if e["stage"] == key and e["thread"] == tid
                and e["end"] >= submit and e["start"] <= end]

    def overlap(key, tid):
        return vt.union_us([(max(x["start"], start), min(x["end"], end))
                            for x in matches(key, tid) if x["end"] > start])

    def hits(key):
        return sum(submit <= e["start"] <= e["end"] <= copy["start"]
                   for e in matches(key, cs))

    return dict(map_us=end-start, copy_at_us=copy["start"]-start,
                vs=hits("cs-ready-vs"), fs=hits("cs-ready-fs"),
                lock_us=overlap("cs-library-lock", cs), pipeline_us=overlap("cs-pipeline", cs),
                command_us=overlap("map-sync-cs", wait["thread"]),
                resource_us=overlap("map-wait-gpu", wait["thread"]))


def analyze(events, play):
    stage = vt.startup(play, events)
    info = only(stage["transfers"]["by_size"]["32x32"], "32x32 transfer")
    wait = only((x for x in events if x["stage"] == "blt-wait" and
                 (x["info"], x["aux"]) == (32, 32)), "32x32 Map")
    result = snapshot(events, info["start_us"], wait)
    if wait["us"] != info["map_us"]:
        raise ValueError("mismatched Map duration")
    result.update(present_p95_us=stage["present"]["p95_us"],
                  hints=stage["pipeline_hints"], first=play["dropped"])
    return result


if __name__ == "__main__":
    cli = argparse.ArgumentParser(description=__doc__)
    cli.add_argument("trace", type=Path)
    cli.add_argument("page", type=Path)
    args = cli.parse_args()
    raw = vt.events(args.trace.read_bytes())
    run = json.loads(args.page.read_text(encoding="utf-8-sig"))["runs"][0]
    print(json.dumps(analyze(raw, run), indent=2))
