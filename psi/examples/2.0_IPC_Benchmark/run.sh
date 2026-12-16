#!/usr/bin/env bash
# Runs the benchmark set against one benchmark executable (Linux, or Git Bash on Windows).
#   run.sh <path-to-benchmark-exe> [full]
# "full" adds the scaling runs: 4/8/16 event subscribers, then 1/2/4/8 clients against
# 1, 2 and 4 server processes of the same service.
B=$1
if [ -z "$B" ] || [ ! -x "$B" ]; then
  echo "usage: $0 <path-to-benchmark-exe> [full]"; exit 2
fi
SVC=Bench$$
run() { "$B" "$@" 2>/dev/null | grep -v -E 'IClientIPC|IServerIPC'; }

SERVERS=""
start_server() { "$B" server $SVC > /dev/null 2>&1 & SERVERS="$SERVERS $!"; }
trap 'kill $SERVERS 2>/dev/null' EXIT
start_server
sleep 1

"$B" sizes
"$B" micro
run sync $SVC 20000
for w in 1 64 0; do run async $SVC 200000 $w; done
for p in 16 400 0; do run str $SVC 100000 64 $p; done
run oneway $SVC 1000000 2000
run events $SVC 300000 0

if [ "$2" = full ]; then
  for k in 3 7 15; do
    pids=""
    for i in $(seq 1 $k); do "$B" evsub $SVC 8 > /dev/null 2>&1 & pids="$pids $!"; done
    sleep 1
    echo -n "subscribers=$((k+1)): "; run events $SVC 300000 0
    kill $pids 2>/dev/null; wait $pids 2>/dev/null; sleep 0.5
  done

  running=1
  for s in 1 2 4; do
    while [ $running -lt $s ]; do start_server; running=$((running+1)); done
    sleep 1.5 # clients look for new servers once a second
    for k in 1 2 4 8; do
      start=$(( $(date +%s%3N) + 2000 )); pids=""; out=$(mktemp -d)
      for i in $(seq 1 $k); do
        "$B" async $SVC 200000 64 $start 2>/dev/null | grep '^async' > $out/$i.txt & pids="$pids $!"
      done
      wait $pids
      rates=$(sed 's/.*: \([0-9]*\) calls.*/\1/' $out/*.txt | tr '\n' ' ')
      echo "servers=$s clients=$k: total $(echo $rates | tr ' ' '\n' | awk '{s+=$1} END {print s}') calls/s (each: $rates)"
      rm -rf $out
    done
  done
fi

# Handlers that cost 20 us of CPU per call: one server thread can then do at most 50 000 calls/s,
# and the service gets faster only with more servers.
if [ "$2" = full ]; then
  kill $SERVERS 2>/dev/null; wait $SERVERS 2>/dev/null; SERVERS=""
  SVC=${SVC}W
  export PSI_BENCH_WORK_US=20
  running=0
  for s in 1 2 4 8; do
    while [ $running -lt $s ]; do start_server; running=$((running+1)); done
    sleep 1.5
    start=$(( $(date +%s%3N) + 2000 )); pids=""; out=$(mktemp -d)
    for i in 1 2 3 4; do
      "$B" async $SVC 50000 64 $start 2>/dev/null | grep '^async' > $out/$i.txt & pids="$pids $!"
    done
    wait $pids
    rates=$(sed 's/.*: \([0-9]*\) calls.*/\1/' $out/*.txt | tr '\n' ' ')
    echo "20 us handlers, servers=$s clients=4: total $(echo $rates | tr ' ' '\n' | awk '{s+=$1} END {print s}') calls/s (each: $rates)"
    rm -rf $out
  done
fi
