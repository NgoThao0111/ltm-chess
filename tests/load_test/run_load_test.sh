#!/usr/bin/env bash
# Chạy toàn bộ load test: build server + load_test, khởi động server trong thư mục
# tạm (không đụng tới users.txt / matches.log thật), theo dõi tài nguyên của server,
# chạy lần lượt các kịch bản rồi in tổng kết.
#
# Cách dùng:
#   tests/load_test/run_load_test.sh                 # chạy tất cả kịch bản với cấu hình mặc định
#   tests/load_test/run_load_test.sh game list       # chỉ chạy một số kịch bản
#   SAN=thread tests/load_test/run_load_test.sh      # build server với ThreadSanitizer để bắt data race
#   SAN=address tests/load_test/run_load_test.sh     # build server với AddressSanitizer để bắt lỗi bộ nhớ
#   N=60 K=100 R=3 tests/load_test/run_load_test.sh  # đổi số client / số lệnh / số ván

set -u
ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
DIR="$ROOT/tests/load_test"
N="${N:-100}"        # số client đồng thời
K="${K:-50}"         # list: số LIST mỗi client; churn: số lần kết nối lại
R="${R:-2}"          # game: số ván mỗi cặp
SAN="${SAN:-}"       # "", "thread" hoặc "address"
PORT=8080            # server.c đang cố định cổng 8080

SCENARIOS=("$@")
[ ${#SCENARIOS[@]} -eq 0 ] && SCENARIOS=(capacity list game churn)

WORK="$(mktemp -d /tmp/caro_load_XXXXXX)"
CFLAGS="-Wall -O2 -g"
[ -n "$SAN" ] && CFLAGS="-Wall -O1 -g -fsanitize=$SAN"

echo "== Build (server: $CFLAGS) =="
gcc $CFLAGS "$ROOT/server.c" -o "$WORK/server" -pthread || exit 2
gcc -Wall -O2 "$DIR/load_test.c" -o "$DIR/load_test" -pthread || exit 2

if ss -ltn 2>/dev/null | grep -q ":$PORT "; then
    echo "Cổng $PORT đang bị chiếm (có server khác đang chạy?). Hãy tắt nó trước."
    exit 2
fi

ulimit -n 4096 2>/dev/null

echo "== Khởi động server trong $WORK =="
cd "$WORK" || exit 2
: > users.txt
# ThreadSanitizer: ghi báo cáo ra file, không dừng ở lỗi đầu tiên
TSAN_OPTIONS="log_path=$WORK/sanitizer halt_on_error=0" \
ASAN_OPTIONS="log_path=$WORK/sanitizer detect_leaks=0" \
    ./server > server.log 2>&1 &
SERVER_PID=$!

cleanup() {
    kill "$MON_PID" 2>/dev/null
    kill "$SERVER_PID" 2>/dev/null
    wait "$SERVER_PID" 2>/dev/null
}
trap cleanup EXIT

for _ in $(seq 50); do
    grep -q "listening" server.log 2>/dev/null && break
    sleep 0.1
done
if ! kill -0 "$SERVER_PID" 2>/dev/null; then
    echo "Server không khởi động được:"; cat server.log; exit 2
fi

# Giám sát: mỗi 0.2 s ghi lại RSS (KB), số thread và số file descriptor của server
(
    while kill -0 "$SERVER_PID" 2>/dev/null; do
        rss=$(awk '/VmRSS/ {print $2}' /proc/$SERVER_PID/status 2>/dev/null)
        thr=$(awk '/Threads/ {print $2}' /proc/$SERVER_PID/status 2>/dev/null)
        fds=$(ls /proc/$SERVER_PID/fd 2>/dev/null | wc -l)
        echo "${rss:-0} ${thr:-0} ${fds:-0}"
        sleep 0.2
    done
) > monitor.log &
MON_PID=$!

FAILED=()
for s in "${SCENARIOS[@]}"; do
    echo
    echo "================ Kịch bản: $s ================"
    case "$s" in
        capacity) args=(-s capacity -n $((N + 50))) ;;
        list)     args=(-s list -n "$N" -k "$K") ;;
        game)     args=(-s game -n "$N" -r "$R") ;;
        churn)    args=(-s churn -n $((N / 2)) -k "$K") ;;
        *) echo "Kịch bản lạ: $s"; FAILED+=("$s"); continue ;;
    esac
    "$DIR/load_test" "${args[@]}" || FAILED+=("$s")

    if ! kill -0 "$SERVER_PID" 2>/dev/null; then
        echo "!! Server đã CHẾT trong kịch bản $s. 20 dòng cuối server.log:"
        tail -20 server.log
        FAILED+=("server-crash")
        break
    fi
    sleep 0.5          # cho server dọn dẹp các kết nối cũ
done

sleep 0.5
echo
echo "================ Tài nguyên server ================"
awk 'NF==3 { if ($1>rss) rss=$1; if ($2>thr) thr=$2; if ($3>fd) fd=$3; last=$0 }
     END { printf "RSS lớn nhất: %.1f MB | Thread lớn nhất: %d | FD lớn nhất: %d\n", rss/1024, thr, fd;
           split(last, a, " ");
           printf "Sau khi chạy xong: RSS %.1f MB | %d thread | %d FD\n", a[1]/1024, a[2], a[3] }' monitor.log
echo "(Sau khi mọi client thoát, server nên còn 1 thread và khoảng 4 FD: stdin/out/err + socket lắng nghe.)"

if ls "$WORK"/sanitizer* >/dev/null 2>&1; then
    echo
    echo "!! Sanitizer phát hiện vấn đề. Tóm tắt:"
    grep -h "SUMMARY" "$WORK"/sanitizer* | sort | uniq -c | sort -rn | head -20
    echo "Báo cáo đầy đủ: $WORK/sanitizer.*"
    FAILED+=("sanitizer")
fi

echo
echo "Log server: $WORK/server.log  |  Số liệu giám sát: $WORK/monitor.log"
if [ ${#FAILED[@]} -eq 0 ]; then
    echo "TỔNG KẾT: PASS"
    exit 0
fi
echo "TỔNG KẾT: FAIL (${FAILED[*]})"
exit 1
