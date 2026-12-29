"""Offline envelope/texture experiment. Python 3.10+ standard library only.
No waveform prediction, playback, audio export, external services or runtime changes.
"""
from __future__ import annotations
import argparse
from array import array
from dataclasses import dataclass
import json
import math
from pathlib import Path
import statistics
import struct
import sys
import time

BLOCK_MS=20
AUDIO_RATE=48000
NATIVE_RATE=2000
AUDIO_N=AUDIO_RATE*BLOCK_MS//1000
NATIVE_N=NATIVE_RATE*BLOCK_MS//1000
HISTORY=(1,3,10) # only past/current blocks (20,60,200 ms)
BASE_NAMES=("log_rms_l","log_rms_r","log_rms_mid","log_rms_side","log_coarse_l","log_coarse_r","rough_l","rough_r")
FEATURE_NAMES=tuple(f"{name}_{t*BLOCK_MS}ms" for t in HISTORY for name in BASE_NAMES)
TARGET_NAMES=("rms_l","rms_r","texture_l","texture_r")
ACTIVE=.002 # 0.2% full-scale native RMS; descriptive, not calibrated motor threshold
RIDGE=0.1
MIN_COVERAGE=.99

def rms(values):
    return math.sqrt(sum(x*x for x in values)/len(values)) if values else 0.

def texture(values,r):
    # bounded RMS of temporal differences / (2*RMS), frequency/texture proxy only
    return min(1.,rms([b-a for a,b in zip(values,values[1:])])/(2*r)) if r>1e-10 else 0.

def audio_features(l,r):
    mid=[(a+b)*.5 for a,b in zip(l,r)]
    side=[(a-b)*.5 for a,b in zip(l,r)]
    a,b=rms(l),rms(r)
    # 1-ms means capture coarse low-frequency energy without retaining a waveform.
    coarse_l=[sum(l[j:j+48])/48 for j in range(0,len(l),48)]
    coarse_r=[sum(r[j:j+48])/48 for j in range(0,len(r),48)]
    return [math.log1p(100*x) for x in (a,b,rms(mid),rms(side),rms(coarse_l),rms(coarse_r))]+[texture(l,a),texture(r,b)]

def native_target(l,r):
    a,b=rms(l),rms(r)
    return (min(1.,a),min(1.,b),texture(l,a),texture(r,b))

def wave_read(path,code,rate,fmt):
    with path.open("rb") as f:
        header=f.read(12)
        if header[:4]!=b"RIFF" or header[8:]!=b"WAVE": raise ValueError(f"{path}: not RIFF/WAVE")
        payload=None; observed=None
        while True:
            chunk=f.read(8)
            if not chunk: break
            if len(chunk)!=8: raise ValueError("truncated WAV chunk")
            kind,size=struct.unpack("<4sI",chunk)
            if kind==b"fmt ":
                content=f.read(size)
                observed=struct.unpack("<HHIIHH",content[:16])
            elif kind==b"data":
                payload=f.read(size)
                if len(payload)!=size: raise ValueError("truncated data")
            else: f.seek(size,1)
            if size%2: f.seek(1,1)
    if observed is None or observed[:3]!=(fmt,2,rate) or observed[4:]!=(2*array(code).itemsize,8*array(code).itemsize):
        raise ValueError(f"unexpected audio format {observed}")
    if payload is None: raise ValueError("no data")
    samples=array(code); samples.frombytes(payload)
    if sys.byteorder!="little": samples.byteswap()
    if len(samples)%2: raise ValueError("not stereo pairs")
    return samples

@dataclass
class Clip:
    name:str
    label:str
    label_source:str
    duration:float
    audio_valid:float
    native_valid:float
    frames:list
    stats:dict

def get_label(folder):
    path=folder/"annotation.json"
    if not path.exists(): return ("Unannotated (no label file)","none")
    d=json.loads(path.read_text(encoding="utf-8-sig"))
    return (d.get("label") or d.get("description") or "Unannotated",d.get("source","unspecified"))

def build_frames(audio,native,am,nm):
    if len(am)*2!=len(audio) or len(nm)*2!=len(native): raise ValueError("mask frame count mismatch")
    if set(am)-{0,1} or set(nm)-{0,1}: raise ValueError("invalid mask byte")
    count=min(len(am)//AUDIO_N,len(nm)//NATIVE_N)
    features=[]; targets=[]
    for i in range(count):
        a0=i*AUDIO_N; h0=i*NATIVE_N
        # Reject any missing sample in a block; history is rejected if its blocks contain gaps.
        if am[a0:a0+AUDIO_N].count(1)!=AUDIO_N: features.append(None)
        else:
            left=audio[2*a0:2*(a0+AUDIO_N):2]; right=audio[2*a0+1:2*(a0+AUDIO_N):2]
            features.append(audio_features(left,right) if all(map(math.isfinite,left)) and all(map(math.isfinite,right)) else None)
        if nm[h0:h0+NATIVE_N].count(1)!=NATIVE_N: targets.append(None)
        else:
            left=[x/32768 for x in native[2*h0:2*(h0+NATIVE_N):2]]
            right=[x/32768 for x in native[2*h0+1:2*(h0+NATIVE_N):2]]
            targets.append(native_target(left,right))
    frames=[]
    for i,f in enumerate(features):
        if i+1<max(HISTORY) or any(t is None for t in features[i-max(HISTORY)+1:i+1]): continue
        if targets[i] is None: continue
        x=[sum(features[j][k] for j in range(i-t+1,i+1))/t for t in HISTORY for k in range(len(BASE_NAMES))]
        # Simple energy/moving-average benchmark uses same 60 ms current/past window.
        e=sum((features[j][0]+features[j][1])*.5 for j in range(i-2,i+1))/3
        frames.append((i,x,targets[i],e))
    return frames, count

def read_clip(folder):
    m=json.loads((folder/"manifest.json").read_text(encoding="utf-8-sig"))
    if m.get("format")!="ASB_DUALSENSE_REFERENCE_1" or not m.get("has_paired_coverage"): raise ValueError("not a valid paired clip")
    tracks={x["name"]:x for x in m["tracks"]}; a=tracks["game"]; h=tracks["dualsense-2000"]
    audio=wave_read(folder/"game.wav","f",AUDIO_RATE,3)
    native=wave_read(folder/"dualsense-2000.wav","h",NATIVE_RATE,1)
    am=(folder/"game.mask").read_bytes(); nm=(folder/"dualsense-2000.mask").read_bytes()
    av=am.count(1)/len(am); nv=nm.count(1)/len(nm)
    for mask,track in ((am,a),(nm,h)):
        if len(mask)!=track["frames"] or mask.count(1)!=track["valid_frames"]: raise ValueError("manifest/mask mismatch")
    if min(av,nv)<MIN_COVERAGE: raise ValueError("coverage below 99%")
    frames,total=build_frames(audio,native,am,nm)
    if not frames: raise ValueError("no valid aligned frames")
    label,source=get_label(folder)
    return Clip(folder.name,label,source,m["duration_100ns"]/1e7,av,nv,frames,
        {"total_blocks":total,"valid_blocks":len(frames),"native_sequence_reanchors":h.get("sequence_reanchors"),"stop_reason":m.get("stop_reason")})

def solve(A,b):
    # Gauss-Jordan with partial pivoting, ridge regularization assures non-singularity.
    t=[list(row)+[rhs] for row,rhs in zip(A,b)]; n=len(t)
    for j in range(n):
        best=max(range(j,n),key=lambda i:abs(t[i][j]))
        t[j],t[best]=t[best],t[j]
        div=t[j][j]
        if abs(div)<1e-15: raise ValueError("singular ridge system")
        t[j]=[v/div for v in t[j]]
        for k in range(n):
            if k!=j:
                factor=t[k][j]
                t[k]=[u-factor*v for u,v in zip(t[k],t[j])]
    return [row[-1] for row in t]

def amp_encode(value): return math.log1p(100*value)
def amp_decode(value): return max(0.,min(1.,math.expm1(max(-10.,min(math.log(101.),value)))/100))
def target_encode(y,k): return amp_encode(y[k]) if k<2 else y[k]
def decode(p,k): return amp_decode(p) if k<2 else max(0.,min(1.,p))

def fit(clips,baseline=False):
    # Every training clip receives equal total weight (rather than long clips dominating).
    rows=[(x if not baseline else [e],y,1/len(c.frames)) for c in clips for _,x,y,e in c.frames]
    d=len(rows[0][0]); sum_w=sum(w for _,_,w in rows)
    means=[sum(x[j]*w for x,_,w in rows)/sum_w for j in range(d)]
    scales=[max(1e-6,math.sqrt(sum(w*(x[j]-means[j])**2 for x,_,w in rows)/sum_w)) for j in range(d)]
    z=[([1.]+[(x[j]-means[j])/scales[j] for j in range(d)],y,w) for x,y,w in rows]
    coefs=[]
    for k in range(4):
        # Texture is defined only for channels with perceptible activity.
        train=[(x,target_encode(y,k),w) for x,y,w in z if k<2 or y[k-2]>=ACTIVE]
        if not train:
            coefs.append([0.]*(d+1)); continue
        if baseline and k>=2:
            coefs.append([sum(y*w for _,y,w in train)/sum(w for _,_,w in train)]+[0.]*d); continue
        A=[[0.]*(d+1) for _ in range(d+1)]; b=[0.]*(d+1)
        for x,y,w in train:
            for i,xi in enumerate(x):
                wx=xi*w; b[i]+=wx*y
                for j in range(i+1): A[i][j]+=wx*x[j]
        for i in range(d+1):
            for j in range(i): A[j][i]=A[i][j]
            if i: A[i][i]+=RIDGE*sum(w for _,_,w in train)
        coefs.append(solve(A,b))
    return {"mean":means,"scale":scales,"coefficients":coefs}

def predict(model,x):
    z=[1.]+[(v-m)/s for v,m,s in zip(x,model["mean"],model["scale"])]
    return tuple(decode(sum(a*b for a,b in zip(z,c)),k) for k,c in enumerate(model["coefficients"]))

def corr(x,y):
    if len(x)<2:return None
    ax=statistics.fmean(x); ay=statistics.fmean(y)
    denom=math.sqrt(sum((a-ax)**2 for a in x)*sum((b-ay)**2 for b in y))
    return sum((a-ax)*(b-ay) for a,b in zip(x,y))/denom if denom>1e-16 else None

def metrics(rows):
    if not rows:return None
    out=[]
    for k in range(4):
        filtered=[(y[k],p[k]) for y,p in rows if k<2 or y[k-2]>=ACTIVE]
        if not filtered:
            out.append(None); continue
        y,p=zip(*filtered); errors=[b-a for a,b in filtered]
        item={"n":len(filtered),"mae":statistics.fmean(abs(v) for v in errors),"rmse":rms(errors),"mean_target":statistics.fmean(y),"mean_pred":statistics.fmean(p),"pearson":corr(y,p)}
        if k<2:
            inactive=[b for a,b in filtered if a<ACTIVE]; active=[b for a,b in filtered if a>=ACTIVE]
            item.update({"inactive_false_positive_rate":statistics.fmean(b>=ACTIVE for b in inactive) if inactive else None,
                         "active_recall":statistics.fmean(b>=ACTIVE for b in active) if active else None,
                         "active_fraction":len(active)/len(filtered)})
        out.append(item)
    return dict(zip(TARGET_NAMES,out))

def evaluate(clips):
    all_rows={"ridge":[],"energy":[]}; fold_results=[]
    shifts=(-2,-1,0,1,2); sensitivity={str(k*BLOCK_MS):[] for k in shifts}
    for hold in clips:
        train=[c for c in clips if c is not hold]
        model=fit(train); base=fit(train,True)
        rows=[(i,y,predict(model,x),predict(base,[e])) for i,x,y,e in hold.frames]
        r=[(y,p) for _,y,p,_ in rows]; b=[(y,p) for _,y,_,p in rows]
        all_rows["ridge"]+=r; all_rows["energy"]+=b
        fold_results.append({"held_out":hold.name,"label":hold.label,"ridge":metrics(r),"energy":metrics(b)})
        truth={i:y for i,y,_,_ in rows}
        # Sensitivity only, never choose best shift or tune the model on the holdout.
        for shift in shifts:
            sensitivity[str(shift*BLOCK_MS)]+=[(truth[i+shift],p) for i,_,p,_ in rows if i+shift in truth]
    return {"method":"leave-one-entire-clip-out; fixed ridge penalty and zero alignment; no hyperparameter search","folds":fold_results,
        "pooled":{name:metrics(rows) for name,rows in all_rows.items()},
        "alignment_sensitivity_pred_at_t_vs_target_at_t_plus_ms":{k:metrics(rows) for k,rows in sensitivity.items()}}

def self_test():
    assert abs(rms([1,-1])-1)<1e-12
    assert texture([1,-1,1,-1],1)==1
    assert texture([1,1,1],1)==0
    assert max(abs(a-b) for a,b in zip(solve([[2.,1.],[1.,3.]],[1.,2.]),[.2,.6]))<1e-9
    for v in (0,.001,.1,1):assert abs(amp_decode(amp_encode(v))-v)<1e-10
    count=20; au=array("f",[.1,-.1])*(AUDIO_N*count); ha=array("h",[3276,0])*(NATIVE_N*count)
    am=bytearray([1])*(AUDIO_N*count); nm=bytearray([1])*(NATIVE_N*count)
    frames,n=build_frames(au,ha,am,nm)
    assert n==count and len(frames)==count-max(HISTORY)+1 and frames[0][0]==9
    assert abs(frames[0][2][0]-.1)<.001 and frames[0][2][1]==0
    am[AUDIO_N*10]=0; nm[NATIVE_N*9]=0
    frames,_=build_frames(au,ha,am,nm)
    assert not frames # history at 10..19 invalid; frame 9 has missing target
    c=[]
    for i in range(3):
        data=[(j,[float(j)/20]*len(FEATURE_NAMES),(.001+j/100,.001+j/100,.3,.2),float(j)/20) for j in range(20)]
        c.append(Clip(str(i),"synthetic","synthetic",.4,1,1,data,{}))
    result=evaluate(c)
    assert len(result["folds"])==3 and result["pooled"]["ridge"]["rms_l"]["mae"]<.07
    print("Synthetic self-test passed: masks/history, analytic solver, texture, bounded outputs, whole-clip validation.")

def main():
    parser=argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--root",type=Path,action="append",default=[],help="Folder containing capture folders")
    parser.add_argument("--clip",type=Path,action="append",default=[],help="Explicit capture folder")
    parser.add_argument("--out",type=Path,help="New output directory (must not exist)")
    parser.add_argument("--self-test",action="store_true")
    args=parser.parse_args()
    if args.self_test:self_test()
    if not args.root and not args.clip:return
    if args.out is None:parser.error("--out required")
    if args.out.exists():parser.error("output already exists, refusing overwrite")
    folders=sorted(set(p.resolve() for p in args.clip+[x for root in args.root for x in root.iterdir() if x.is_dir() and (x/"manifest.json").is_file()]))
    clips=[]; rejected=[]
    for folder in folders:
        try:
            print("Reading",folder.name,flush=True)
            clip=read_clip(folder); clips.append(clip)
            print("  valid",len(clip.frames),"blocks, duration",round(clip.duration,2),flush=True)
        except Exception as e:rejected.append({"folder":str(folder),"reason":str(e)})
    if len(clips)<3:raise SystemExit("Need at least three independent whole clips; no model written. "+repr(rejected))
    cv=evaluate(clips)
    model=fit(clips)
    metadata={"format":"ASB_REFERENCE_ENVELOPE_CANDIDATE_1","status":"experimental_offline_not_runtime_compatible",
        "block_ms":BLOCK_MS,"audio_rate":AUDIO_RATE,"native_rate":NATIVE_RATE,"causal_history_blocks":HISTORY,
        "feature_names":FEATURE_NAMES,"target_names":TARGET_NAMES,"target_encoding":["log1p(100*rms)","log1p(100*rms)","linear 0..1","linear 0..1"],
        "active_threshold_full_scale":ACTIVE,"max_lookahead_ms":0,"minimum_audio_observation_ms":BLOCK_MS,"ridge":RIDGE,
        "candidate":model,"training_clips":[c.name for c in clips],
        "limitations":["Only coarse non-musical envelope/texture outputs; no audio or haptic waveform reconstruction.",
           "Output is not calibrated actuator intensity or frequency in Hz. No runtime integration; clamp/validate in a future integration.",
           "Native timestamp estimated from delivery; true alignment may differ. Strict mask validation excludes gaps; 200 ms history warm-up.",
           "Same game and session, few independent clips; held-out metrics approximate within-session generalization, not across games. Labels not frame-aligned and are not used as features.",
           "No future audio: predicts the just-finished 20 ms window; buffering and inference add latency."]}
    report={"dataset":[{"clip":c.name,"label":c.label,"label_source":c.label_source,"duration_s":c.duration,"audio_coverage":c.audio_valid,
             "native_coverage":c.native_valid,**c.stats} for c in clips],"rejected":rejected,"cv":cv,"limitations":metadata["limitations"]}
    # Create output only after successful computation; never alter captures or existing production model.
    args.out.mkdir(parents=False,exist_ok=False)
    for name,obj in (("candidate.json",metadata),("report.json",report)):
        with (args.out/name).open("x",encoding="utf-8") as f:json.dump(obj,f,ensure_ascii=False,indent=2,allow_nan=False)
    print("Output:",args.out)
    for k in ("rms_l","rms_r","texture_l","texture_r"):
        a=cv["pooled"]["ridge"][k]; b=cv["pooled"]["energy"][k]
        if a and b:print(k,"ridge MAE",round(a["mae"],6),"energy MAE",round(b["mae"],6),"ridge r",a["pearson"])
    print("Done; current model and runtime were not touched.")

if __name__=="__main__":main()
