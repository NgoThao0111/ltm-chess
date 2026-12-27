#!/usr/bin/env bash
# Chạy unit test cho client.c: build tests/client_test/test_client.c (file này
# #include "../../client.c"), chạy rồi in tổng kết. Test tự dựng server giả ở một
# cổng trống bất kỳ, nên không cần bật server và không đụng tới cổng 8080.
#
# Cách dùng:
#   tests/client_test/run_client_test.sh              # build với ASan + UBSan rồi chạy
#   SAN=thread tests/client_test/run_client_test.sh   # build với ThreadSanitizer
#   SAN=none tests/client_test/run_client_test.sh     # build thường, không sanitizer
#   COVERAGE=1 tests/client_test/run_client_test.sh   # đo độ phủ client.c, FAIL nếu dưới MIN_COV
#   MIN_COV=95 COVERAGE=1 tests/client_test/run_client_test.sh   # đổi ngưỡng (mặc định 90)

set -u
ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
DIR="$ROOT/tests/client_test"
SAN="${SAN:-address,undefined}"   # "address,undefined", "thread" hoặc "none"
COVERAGE="${COVERAGE:-0}"
MIN_COV="${MIN_COV:-90}"          # % tối thiểu, áp dụng cho cả độ phủ dòng và nhánh

BIN="$DIR/run_client_tests"
CFLAGS="-Wall -g"
if [ "$COVERAGE" = "1" ]; then
    # Coverage cần -O0 và không dùng sanitizer để số liệu chính xác
    WORK="$(mktemp -d /tmp/caro_client_cov_XXXXXX)"
    BIN="$WORK/run_client_tests"
    CFLAGS="$CFLAGS -O0 --coverage"
    SAN="none"
elif [ "$SAN" != "none" ]; then
    CFLAGS="$CFLAGS -O1 -fsanitize=$SAN"
fi

echo "== Build (test_client: $CFLAGS) =="
gcc $CFLAGS "$DIR/test_client.c" -o "$BIN" -pthread || exit 2

echo
echo "== Chạy unit test =="
ERR="$(mktemp /tmp/caro_client_stderr_XXXXXX)"
# Không dừng ở lỗi sanitizer đầu tiên
ASAN_OPTIONS="detect_leaks=1 halt_on_error=0" \
UBSAN_OPTIONS="print_stacktrace=1" \
TSAN_OPTIONS="halt_on_error=0" \
    "$BIN" 2> "$ERR"
RET=$?
cat "$ERR" >&2

FAILED=()
[ $RET -ne 0 ] && FAILED+=("test(exit=$RET)")
grep -q "Sanitizer\|runtime error" "$ERR" && FAILED+=("sanitizer")
rm -f "$ERR"

if [ "$COVERAGE" = "1" ]; then
    echo
    echo "================ Độ phủ client.c ================"
    # Khối thống kê của client.c (bỏ qua test_client.c và header hệ thống)
    STATS="$(cd "$WORK" && LC_ALL=C gcov -b -o "$WORK" "$WORK/run_client_tests-test_client.gcda" 2>&1 |
        awk '/^File .*client\.c'"'"'$/ && !/test_client/ {p=1; print; next}
             p && /^$/ {exit} p {print}')"
    echo "$STATS"
    echo "Chi tiết từng dòng: $WORK/client.c.gcov (dòng bắt đầu bằng '#####' là chưa chạy tới)"

    check_cov() {    # check_cov <nhãn trong gcov> <tên hiển thị>
        local pct
        pct="$(sed -n "s/^$1:\([0-9.]*\)%.*/\1/p" <<< "$STATS")"
        # Không đọc được số liệu cũng tính là không đạt
        awk -v p="${pct:-0}" -v m="$MIN_COV" 'BEGIN {exit !(p >= m)}' ||
            FAILED+=("độ phủ $2 ${pct:-?}% < $MIN_COV%")
    }
    check_cov "Lines executed" "dòng"
    check_cov "Taken at least once" "nhánh"
fi

echo
if [ ${#FAILED[@]} -eq 0 ]; then
    echo "TỔNG KẾT: PASS"
    exit 0
fi
echo "TỔNG KẾT: FAIL (${FAILED[*]})"
exit 1
