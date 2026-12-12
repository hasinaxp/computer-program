#!/bin/sh
# benchmarks cpc against gcc on equivalent programs.
#   sh bench/run.sh              all benchmarks, cpc default optimization
#   sh bench/run.sh -O0 fib      extra cpc flags first, then benchmark names
# prints best of 3 wall times (seconds) and peak memory (KiB), and checks that
# every binary prints the same result.
set -e
cd "$(dirname "$0")/.."
sh scripts/compile.sh > /dev/null

flags=""
while [ $# -gt 0 ] && [ "${1#-}" != "$1" ]; do flags="$flags $1"; shift; done
names="$*"
[ -z "$names" ] && names="loop fib sieve qsort mandel vec strings tak binary_trees nbody matmul vm hashmap raytrace dijkstra wordfreq sha256 lz life nqueens expr kmeans"

out=build/bench
mkdir -p $out

# best of 3: "<seconds> <max rss kib>"
measure()
{
    best=""
    rss=0
    for k in 1 2 3; do
        t0=$(date +%s%N)
        /usr/bin/time -f "%M" -o $out/rss.txt "$1" > $out/result.txt
        t1=$(date +%s%N)
        t=$(( (t1 - t0) / 1000000 ))
        [ $t -lt 0 ] && continue  # the clock stepped back (wsl): drop the sample
        [ -z "$best" ] || [ $t -lt $best ] && best=$t
        rss=$(cat $out/rss.txt)
    done
    [ -z "$best" ] && best=0
    printf "%d.%03d %s" $((best / 1000)) $((best % 1000)) "$rss"
}

printf "%-12s %16s %16s %16s %16s %8s\n" bench "cpc$flags" "gcc -O0" "gcc -O1" "gcc -O2" "vs -O2"
for n in $names; do
    ./cpc bench/$n.cp $flags -o $out/$n.cpc
    for o in 0 1 2; do gcc -O$o -o $out/$n.O$o bench/$n.c -lm; done

    expect=$($out/$n.O2)
    for b in cpc O0 O1; do
        got=$($out/$n.$b)
        if [ "$got" != "$expect" ]; then
            echo "MISMATCH $n.$b: got '$got', expected '$expect'"
            exit 1
        fi
    done

    set -- $(measure $out/$n.cpc); tc=$1; mc=$2
    set -- $(measure $out/$n.O0);  t0=$1; m0=$2
    set -- $(measure $out/$n.O1);  t1=$1; m1=$2
    set -- $(measure $out/$n.O2);  t2=$1; m2=$2
    ratio=$(awk "BEGIN { printf \"%.2fx\", $tc / ($t2 > 0 ? $t2 : 0.001) }")
    printf "%-12s %8ss %6sK %8ss %6sK %8ss %6sK %8ss %6sK %8s\n" \
        $n $tc $mc $t0 $m0 $t1 $m1 $t2 $m2 $ratio
done
