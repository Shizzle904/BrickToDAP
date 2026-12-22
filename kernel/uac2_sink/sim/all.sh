cd /w; for t in "$@"; do timeout 100 bash /w/sim/run.sh $t 85 >/dev/null & sleep 0.3; done; wait
for t in "$@"; do echo "######## $t"; tail -60 /w/$t.out; done