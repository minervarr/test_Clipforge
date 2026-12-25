#!/usr/bin/env bash
# Cross-checks cf_analyze against ffmpeg's ebur128 (loudness, true peak) and
# astats (sample peak) on synthetic signals. Usage: ffmpeg_crosscheck.sh <cf_analyze> <workdir>
set -euo pipefail
BIN="$1"; WORK="$2"; mkdir -p "$WORK"
fail=0
check() { # name measured reference tolerance
  python3 -I - "$@" <<'PY' || fail=1
import sys
n,m,r,t=sys.argv[1],float(sys.argv[2]),float(sys.argv[3]),float(sys.argv[4])
ok=abs(m-r)<=t
print(("ok   " if ok else "FAIL ")+f"{n}: cf={m:.3f} ffmpeg={r:.3f} tol={t}")
sys.exit(0 if ok else 1)
PY
}
run_case() { # name rate channels bits lavfi
  local name="$1" rate="$2" ch="$3" bits="$4" lavfi="$5"
  local f="$WORK/$name.flac"
  local fmt=s32; [ "$bits" = 16 ] && fmt=s16
  ffmpeg -v error -y -f lavfi -i "$lavfi" -ac "$ch" -ar "$rate" -c:a flac -sample_fmt "$fmt" \
     ${bits:+$( [ "$bits" = 24 ] && echo "-bits_per_raw_sample 24")} "$f"
  local j; j="$("$BIN" "$f")"
  local cfI cfTP cfPk
  cfI=$(printf '%s' "$j" | python3 -I -c 'import sys,json;print(json.load(sys.stdin)["lufs_i"])')
  cfTP=$(printf '%s' "$j" | python3 -I -c 'import sys,json;print(json.load(sys.stdin)["true_peak_dbfs"])')
  cfPk=$(printf '%s' "$j" | python3 -I -c 'import sys,json;print(json.load(sys.stdin)["peak_dbfs"])')
  local eb; eb="$(ffmpeg -nostats -i "$f" -af ebur128=peak=true -f null - 2>&1)"
  local refI refTP
  refI=$(printf '%s' "$eb" | awk '/Integrated loudness:/{f=1} f&&/I:/{print $2; exit}')
  refTP=$(printf '%s' "$eb" | awk '/True peak:/{f=1} f&&/Peak:/{print $2; exit}')
  local st; st="$(ffmpeg -nostats -i "$f" -af astats=metadata=0 -f null - 2>&1)"
  local refPk
  refPk=$(printf '%s' "$st" | awk '/Overall/{f=1} f&&/Peak level dB/{print $NF; exit}')
  echo "== $name"
  check "$name integrated LUFS" "$cfI" "$refI" 0.1
  check "$name true peak dBTP" "$cfTP" "$refTP" 0.3
  check "$name sample peak dBFS" "$cfPk" "$refPk" 0.05
}
run_case sine_stereo_48k24 48000 2 24 "sine=f=1000:d=6,volume=-20dB"
run_case sine_mono_96k24   96000 1 24 "sine=f=440:d=5,volume=-14dB"
run_case noise_stereo_44k16 44100 2 16 "anoisesrc=d=8:c=pink:a=0.3:r=44100"
run_case hot_sine_48k24    48000 2 24 "sine=f=997:d=4,volume=-1dB"
exit $fail
