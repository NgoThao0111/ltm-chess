#!/usr/bin/env bash
# Chạy unit test cho server.c: build tests/server_test/test_server.c (file này
# #include "../../server.c"), chạy rồi in tổng kết. Test tự tạo thư mục tạm
# /tmp/caro_test_XXXXXX nên không đụng tới users.txt / matches.log thật.
#
# Cách dùng:
#   tests/server_test/run_server_test.sh              # build với ASan + UBSan rồi chạy
#   SAN=thread tests/server_test/run_server_test.sh   # build với ThreadSanitizer
#   SAN=none tests/server_test/run_server_test.sh     # build thường, không sanitizer
#   COVERAGE=1 tests/server_test/run_server_test.sh   # đo độ phủ dòng/nhánh của server.c bằng gcov

set -u
ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
DIR="$ROOT/tests/server_test"
SAN="${SAN:-address,undefined}"   # "address,undefined", "thread" hoặc "none"
COVERAGE="${COVERAGE:-0}"
PORT=8080                         # test_server_main dùng cổng của server.c

BIN="$DIR/run_server_tests"
CFLAGS="-Wall -g"
if [ "$COVERAGE" = "1" ]; then
    # Coverage cần -O0 và không dùng sanitizer để số liệu chính xác
    WORK="$(mktemp -d /tmp/caro_cov_XXXXXX)"
    BIN="$WORK/run_server_tests"
    CFLAGS="$CFLAGS -O0 --coverage"
    SAN="none"
elif [ "$SAN" != "none" ]; then
    CFLAGS="$CFLAGS -O1 -fsanitize=$SAN"
fi

echo "== Build (test_server: $CFLAGS) =="
gcc $CFLAGS "$DIR/test_server.c" -o "$BIN" -pthread || exit 2

if ss -ltn 2>/dev/null | grep -q ":$PORT "; then
    echo "Lưu ý: cổng $PORT đang bị chiếm, test_server_main sẽ bị SKIP."
fi

echo
echo "== Chạy unit test =="
# Không dừng ở lỗi sanitizer đầu tiên; báo cáo in ra stderr
ASAN_OPTIONS="detect_leaks=1 halt_on_error=0" \
UBSAN_OPTIONS="print_stacktrace=1" \
TSAN_OPTIONS="halt_on_error=0" \
    "$BIN" 2> >(tee "${TMPDIR:-/tmp}/caro_test_stderr.$$" >&2)
RET=$?
sleep 0.1   # chờ tee ghi xong

FAILED=()
[ $RET -ne 0 ] && FAILED+=("test(exit=$RET)")
if grep -q "Sanitizer\|runtime error" "${TMPDIR:-/tmp}/caro_test_stderr.$$" 2>/dev/null; then
    FAILED+=("sanitizer")
fi
rm -f "${TMPDIR:-/tmp}/caro_test_stderr.$$"

if [ "$COVERAGE" = "1" ]; then
    echo
    echo "================ Độ phủ server.c ================"
    (
        cd "$WORK" || exit
        gcov -b -o "$WORK" "$WORK"/run_server_tests-test_server.gcda > gcov.txt 2>&1
        # In khối thống kê của server.c (bỏ qua test_server.c và header hệ thống)
        awk '/^File .*server\.c'"'"'$/ && !/test_server/ {p=1; print; next}
             p && /^$/ {exit} p {print}' gcov.txt
    )
    echo "Chi tiết từng dòng: $WORK/server.c.gcov (dòng bắt đầu bằng '#####' là chưa chạy tới)"
fi

echo
if [ ${#FAILED[@]} -eq 0 ]; then
    echo "TỔNG KẾT: PASS"
    exit 0
fi
echo "TỔNG KẾT: FAIL (${FAILED[*]})"
exit 1
