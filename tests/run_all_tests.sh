#!/usr/bin/env bash
# Chạy toàn bộ kiểm thử: unit test (server_test, client_test) rồi load test (load_test).
# Load test vẫn chạy kể cả khi unit test FAIL, để luôn có đủ kết quả của cả ba.
#
# Cách dùng:
#   tests/run_all_tests.sh                      # chạy cả ba với cấu hình mặc định
#   tests/run_all_tests.sh game churn           # tham số được chuyển cho load test (chọn kịch bản)
#   N=60 K=100 R=3 tests/run_all_tests.sh       # biến N, K, R được chuyển cho load test
#   UNIT_SAN=none tests/run_all_tests.sh        # sanitizer cho hai unit test (mặc định address,undefined)
#   LOAD_SAN=thread tests/run_all_tests.sh      # sanitizer cho server trong load test (mặc định không có)
#   COVERAGE=1 tests/run_all_tests.sh           # hai unit test đo thêm coverage
#
# Mỗi script con đọc biến SAN riêng, nên ở đây dùng UNIT_SAN / LOAD_SAN để không lẫn.

set -u
TESTS="$(cd "$(dirname "$0")" && pwd)"

declare -A RESULT
run() {    # run <tên> <lệnh...>
    local name=$1; shift
    echo
    echo "################################################################"
    echo "#  $name"
    echo "################################################################"
    "$@"
    RESULT[$name]=$?
}

run server_test env SAN="${UNIT_SAN:-address,undefined}" "$TESTS/server_test/run_server_test.sh"
run client_test env SAN="${UNIT_SAN:-address,undefined}" "$TESTS/client_test/run_client_test.sh"
run load_test   env SAN="${LOAD_SAN:-}"                  "$TESTS/load_test/run_load_test.sh" "$@"

echo
echo "################################################################"
echo "#  TỔNG KẾT CHUNG"
echo "################################################################"
STATUS=0
for name in server_test client_test load_test; do
    if [ "${RESULT[$name]}" -eq 0 ]; then
        printf '  %-12s PASS\n' "$name"
    else
        printf '  %-12s FAIL (exit %d)\n' "$name" "${RESULT[$name]}"
        STATUS=1
    fi
done
exit $STATUS
