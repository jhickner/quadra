#!/bin/sh
cd "$(dirname "$0")/../.." || exit 1
T=${FUZZ_TIME:-7200}
B=build-fuzz/bin
export ASAN_OPTIONS=${ASAN_OPTIONS:-abort_on_error=1:detect_leaks=0:symbolize=1}
[ -x /opt/homebrew/opt/llvm/bin/llvm-symbolizer ] && export ASAN_SYMBOLIZER_PATH=/opt/homebrew/opt/llvm/bin/llvm-symbolizer
export UBSAN_OPTIONS=${UBSAN_OPTIONS:-halt_on_error=1:abort_on_error=1:print_stacktrace=1}
mkdir -p var/fuzz/logs
date > var/fuzz/logs/start
for spec in http:2 json:1 yaml:2 sparql:3 nquads:2; do
  h=${spec%%:*}
  f=${spec##*:}
  mkdir -p var/fuzz/corpus/$h var/fuzz/crashes/$h
  $B/fuzz-$h -fork=$f -ignore_crashes=1 -ignore_timeouts=1 -ignore_ooms=1 -max_total_time=$T -timeout=10 -rss_limit_mb=2048 -max_len=65536 \
    -artifact_prefix=var/fuzz/crashes/$h/ var/fuzz/corpus/$h quadra/fuzz/seeds/$h > var/fuzz/logs/$h.log 2>&1 &
done
wait
date > var/fuzz/logs/end
