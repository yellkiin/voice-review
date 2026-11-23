"""Compare independently observed host/panel edges at each physical desktop sample."""
import csv
import itertools
import json
import math
from pathlib import Path
import sys


def distribution(values):
    values=sorted(values)
    if not values: return {"n":0}
    def q(p): return round(values[math.ceil(len(values)*p)-1],3)
    return {"n":len(values),"p50":q(.5),"p95":q(.95),"p99":q(.99),"max":q(1)}


def analyze(folder):
    display=json.loads((folder/"display.json").read_text())
    with (folder/"frames.csv").open() as f: raw=list(csv.DictReader(f))
    period=1000/display["refresh_hz"]
    scenes={}
    invalid=0
    for key,items in itertools.groupby(raw,key=lambda r:r["sweep"]):
        steps=list(items)
        axis="vertical" if int(steps[0]["axis"]) else "horizontal"
        stride="fast" if int(key)%4>=2 else "steady"
        name=axis+"_"+stride
        scene=scenes.setdefault(name,{"visible":[],"final_errors":[],"pixel_missing":0,"unseen_targets":0,"capture_interval":[],"unmatched":0,"accumulated_extra":0})
        step=5 if stride=="fast" else 2
        way=int(steps[0]["direction"])
        frames=[(float(row["sample_ms"]),int(row["host"]),int(row["panel"])) for row in steps]
        scene["accumulated_extra"]+=sum(int(r["accumulated_extra"]) for r in steps[1:])
        scene["capture_interval"].extend(b[0]-a[0] for a,b in zip(frames,frames[1:]))
        scene["pixel_missing"]+=sum(h<0 or p<0 for _,h,p in frames)
        valid=[x for x in frames if x[1]>=0 and x[2]>=0]
        if len(valid)<2:
            invalid+=1
            continue
        scene["final_errors"].append(abs(valid[-1][2]-valid[-1][1]))
        prev=valid[0][1]
        seen=0
        for i,(t,h,p) in enumerate(valid[1:],1):
            if (h-prev)*way<=0: continue
            seen+=1
            prev=h
            for t2,_,p2 in valid[i:]:
                if (p2-h)*way>=0:
                    scene["visible"].append(t2-t)
                    break
            else: scene["unmatched"]+=1
        scene["unseen_targets"]+=max(0,display["span_px"]//step-seen)
    for scene in scenes.values():
        scene["visible"]=distribution(scene["visible"])
        intervals=scene.pop("capture_interval")
        scene["interval_ms"]=distribution(intervals)
        scene["intervals_over_1_5_period"]=sum(x>1.5*period for x in intervals)
    with (folder/"events.csv").open() as f: events=list(csv.DictReader(f))
    aligned=[float(r["aligned_ms"])-float(r["requested_ms"]) for r in events if float(r["aligned_ms"])>=0]
    result={"display":display,"frame_samples":len(raw),"invalid_sweeps":invalid,"scenarios":scenes,
            "request_to_panel_window_ms":distribution(aligned),"unmatched_requests":len(events)-len(aligned)}
    (folder/"follow.json").write_text(json.dumps(result,indent=2),encoding="utf-8")
    print(json.dumps(result,indent=2))
    if invalid: raise SystemExit("No colored edges visible in one or more sweeps")


if __name__=="__main__": analyze(Path(sys.argv[1]))
