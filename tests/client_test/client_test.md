# Unit test cho client cờ caro

Gồm các file:

| File | Vai trò |
|---|---|
| `tests/client_test/test_client.c` | Chương trình test: `#include` thẳng `client.c`, gọi từng hàm của client và kiểm tra nội dung in ra, biến trạng thái, dữ liệu gửi đi |
| `tests/client_test/run_client_test.sh` | Script chạy tự động: build kèm sanitizer (hoặc coverage), chạy test, tổng kết PASS/FAIL |

Test **không cần bật server** và không dùng cổng 8080: phần nào cần server thì test tự dựng một server giả.

## 1. Cơ chế kiểm thử

### 1.1. Include thẳng `client.c`

```c
#define main client_main             // đổi tên main của client
#include "../../client.c"
#undef main
```

Giống `test_server.c`, file test và mã nguồn client nằm trong một đơn vị biên dịch. Test gọi được mọi hàm, đọc/ghi được mọi biến toàn cục (`board`, `my_turn`, `players_left`...) mà không phải sửa `client.c`. `main` của client thành `client_main` để test có `main` riêng.

### 1.2. Thay thế lời gọi hệ thống (hook)

Trước khi include `client.c`, các hàm `socket`, `connect`, `select`, `recv`, `read`, `send`, `tcflush` được `#define` thành phiên bản `hooked_...`. Bình thường hook gọi hàm thật; ngoài ra nó cho phép:

| Hook | Tác dụng |
|---|---|
| Biến `Fault` (`f_socket`, `f_select`, `f_recv`, `f_read`, `f_send`) | Bắt lời gọi trả lỗi với `errno` cho trước trong `times` lần, để chạy vào các nhánh lỗi khó gặp khi dùng thật |
| `send_limit` | Mỗi lần `send` chỉ gửi vài byte, để kiểm tra vòng lặp của `send_all` |
| `hooked_connect` | Ghi lại địa chỉ client yêu cầu (phải là `127.0.0.1:8080`), rồi chuyển hướng sang cổng của server giả |
| `hooked_tcflush` | Đếm số lần gọi và kiểm tra tham số |

### 1.3. Bắt nội dung in ra màn hình

Kết quả chính của client là chữ in ra, nên stdout được chuyển vào một file tạm.

- `out_line(dòng)`: đưa một dòng vào `handle_server_line`, trả về phần client in ra.
- `out_data(dữ_liệu)`: đưa dữ liệu thô vào `handle_server_data`, như vừa nhận từ `recv`.
- `reset_client()`: đưa mọi biến toàn cục và hook về ban đầu, để các test không phụ thuộc nhau.

### 1.4. Server giả và bàn phím giả

Để kiểm tra `main`, `start_client()` chạy `client_main()` trong một thread:

- **Server giả**: socket TCP ở một cổng trống do hệ điều hành cấp. `srv_line()` đọc lệnh client gửi, `reply()` gửi phản hồi.
- **Bàn phím giả**: một pipe thay cho stdin. `type("LIST\n")` tương đương người dùng gõ `LIST` rồi Enter; đóng pipe tương đương Ctrl+D.
- `wait_output(s)`: chờ (tối đa 2 giây) tới khi `s` xuất hiện trên màn hình.

Nếu client bị treo, `alarm(60)` kết thúc chương trình test với mã lỗi 3.

### 1.5. Kiểm tra kết quả

`CHECK(điều_kiện)` và `CHECK_STR(thực_tế, mong_đợi)` hoạt động như bên `test_server.c`: đếm đúng/sai, khi sai thì in vị trí và giá trị nhưng không dừng. Cuối cùng in `N passed, M failed`.

## 2. Các unit test

### 2.1. Nhóm A: hàm thuần và giao diện

| Test | Nội dung kiểm tra |
|---|---|
| `test_is_help_command` | Nhận `/help` kèm khoảng trắng, tab, `\r\n` ở cuối. Từ chối chuỗi rỗng, `/hel`, `/helpx`, `/HELP`, `/help me`, có khoảng trắng ở đầu. Chỉ xét đúng `length` byte |
| `test_print_help` | Bảng trợ giúp có đủ 11 lệnh trong `PROTOCOL.md` và `/help` |
| `test_board` | `reset_board` đưa cả 100 ô về `.`. `print_board` in đúng từng ký tự: số hàng, số cột, quân ở góc và giữa bàn, dòng `Your turn` / `Opponent turn` |

### 2.2. Nhóm B: `send_all`

`test_send_all` gồm các trường hợp:

| Trường hợp | Mong đợi |
|---|---|
| Gửi được hết trong một lần | Trả 0, gọi `send` đúng 1 lần |
| Mỗi lần chỉ gửi được 3 byte | Lặp 5 lần cho 14 byte, bên nhận thấy dữ liệu nguyên vẹn |
| `send` bị signal ngắt (`EINTR`) 2 lần | Gửi lại, không mất và không lặp dữ liệu |
| `send` trả 0 | Trả -1, không lặp vô hạn |
| Độ dài 0 | Trả 0, không gọi `send` |
| Đầu kia đã đóng | Trả -1 với `EPIPE`, tiến trình không bị `SIGPIPE` giết |

### 2.3. Nhóm C: `handle_server_data`

TCP không giữ ranh giới thông báo, nên client phải tự ghép dòng theo `\n`.

| Test | Nội dung kiểm tra |
|---|---|
| `test_handle_server_data` | Một lần nhận có nhiều dòng; một dòng chia thành nhiều lần nhận (chưa có `\n` thì chưa in gì); nhận từng byte; không đọc quá `length` byte |
| `test_handle_server_data_too_long` | Dòng 3000 ký tự bị cắt còn 1023, không tràn bộ đệm, dòng tiếp theo vẫn được xử lý đúng |

### 2.4. Nhóm D: thông báo 1xx và 3xx

| Test | Nội dung kiểm tra |
|---|---|
| `test_simple_messages` | Dạng bảng `{thông báo, nội dung in ra}` cho các mã 101, 103, 105, 106, 107, 108, 110, 111, 301, 302, 303, 304, 309. Thông báo lạ hoặc thiếu tham số được in nguyên văn. Không thông báo nào làm đổi bàn cờ hay lượt đi |
| `test_login_success` | 102: tên đã gõ trong lệnh `LOGIN` trở thành tên hiện tại, in điểm và hạng. Đăng nhập lỗi thì tên cũ giữ nguyên |
| `test_new_match` | 305: là người chơi 1 thì cầm X và đi trước, là người chơi 2 thì cầm O và đi sau; bàn cờ của trận cũ được xoá |
| `test_moves` | 109: đánh dấu quân của mình ở toạ độ đã lưu, chuyển lượt. 307: đánh dấu quân ngược lại, đến lượt mình. Cả hai trường hợp cầm X và cầm O. Toạ độ -1 hoặc 10 không được ghi ra ngoài mảng |

### 2.5. Nhóm E: `handle_error`

`test_handle_error` chạy qua toàn bộ mã lỗi trong `PROTOCOL.md` (200–223, 227, 999), mỗi mã in đúng một dòng `[Error]: ...`. Các mã sát biên (199, 300, 998, 1000) và dòng thiếu nội dung không được coi là lỗi.

### 2.6. Nhóm F: `handle_list`

`test_handle_list`:

- Danh sách rỗng và danh sách 2 người, in đúng tên, hạng, điểm.
- Nhận đủ số dòng thì dừng, dòng cùng dạng phía sau không bị coi là người chơi.
- Lời mời 301 chen giữa danh sách vẫn được xử lý và không bị tính là một người chơi.
- Người chơi tên `204` không bị nhầm thành mã lỗi 204.

### 2.7. Nhóm G: `handle_match_end` (308)

| Test | Nội dung kiểm tra |
|---|---|
| `test_match_end_win` | So sánh toàn bộ nội dung in ra của một trận thắng: thời gian, IP, điểm mới, từng nước đi. Sau đó cắt thông báo làm hai ở **mọi vị trí** và kiểm tra kết quả không đổi |
| `test_match_end_lose_draw` | Thua với 0 nước đi (không in tiêu đề `Moves:`), và hoà (server gửi `-` thay tên người thắng) |
| `test_match_end_malformed` | Dòng người chơi hoặc nước đi sai mẫu bị bỏ qua nhưng vẫn được đếm, nên thông báo sau 308 không bị hiểu nhầm. Dòng đầu thiếu trường thì không phải 308 |

### 2.8. Nhóm H: `main` của client

| Test | Nội dung kiểm tra |
|---|---|
| `test_main_startup_errors` | `socket` lỗi hoặc server chưa chạy: trả 1, socket được đóng, không in `Connected`. Địa chỉ kết nối đúng là `127.0.0.1:8080` |
| `test_main_session` | Một phiên hoàn chỉnh: `/help` xử lý tại chỗ, không gửi lên server; trong lúc chờ phản hồi, lệnh gõ tiếp **chưa** được gửi; `LOGIN`, vào trận, `MOVE`; `MOVE` ngoài bàn cờ không ghi đè nước đi đã lưu; nhận thông báo khi không gõ gì; server ngắt kết nối thì trả 0 |
| `test_main_long_username` | Tên 40 ký tự trong lệnh `LOGIN`: bản lưu bị cắt còn 31 ký tự, không tràn bộ đệm |
| `test_main_long_input` | Gõ dòng 1022, 1023 và 1500 ký tự: server phải nhận được trọn dòng kèm `\n`, sau đó gõ lệnh tiếp được. 
| `test_main_stdin_eof` | Ctrl+D: đóng chiều gửi nhưng vẫn nhận và in phản hồi, không in dấu nhắc `> ` nữa |
| `test_main_eintr` | `select`, `read`, `recv`, `send` đều bị ngắt 2 lần: client thử lại và chạy bình thường |
| `test_main_io_errors` | `select`, `read`, `send`, `recv` lần lượt lỗi: trả 1 và đóng socket |

## 3. Hướng dẫn chạy

### 3.1. Chạy script

```bash
# Từ thư mục gốc dự án
tests/client_test/run_client_test.sh              # build với ASan + UBSan rồi chạy
SAN=thread tests/client_test/run_client_test.sh   # build với ThreadSanitizer
SAN=none tests/client_test/run_client_test.sh     # build thường
COVERAGE=1 tests/client_test/run_client_test.sh   # đo độ phủ client.c bằng gcov
```

| Biến | Mặc định | Ý nghĩa |
|---|---|---|
| `SAN` | `address,undefined` | sanitizer truyền cho `-fsanitize=`; `none` để tắt |
| `COVERAGE` | 0 | `1`: build `-O0 --coverage` (tắt sanitizer) và in thống kê `gcov` của `client.c` |
| `MIN_COV` | 90 | Ngưỡng % khi `COVERAGE=1`; độ phủ dòng **hoặc** nhánh thấp hơn ngưỡng thì script báo FAIL |

Chạy chung với unit test của server và load test: `tests/run_all_tests.sh`.

Script trả mã thoát `0` nếu PASS, `1` nếu có test lỗi, sanitizer báo lỗi hoặc không đạt ngưỡng coverage, `2` nếu biên dịch lỗi.

### 3.2. Chạy thủ công

```bash
gcc -Wall -g -fsanitize=address,undefined tests/client_test/test_client.c -o tests/client_test/run_client_tests -pthread
./tests/client_test/run_client_tests        # in "N passed, M failed"
```

Chỉ biên dịch `test_client.c`, **không** thêm `client.c` vào lệnh, vì sẽ trùng định nghĩa.

## 4. Kết quả và nhận xét

Kết quả với `COVERAGE=1` :

```
================ Độ phủ client.c ================
Lines executed:100.00% of 226
Branches executed:100.00% of 170
Taken at least once:98.82% of 170
Calls executed:100.00% of 102
```

**Độ phủ của `client.c`: 100% dòng, 98,82% nhánh** (yêu cầu trên 90%). `Taken at least once` là số liệu độ phủ nhánh. Còn 2 trong 170 nhánh chưa chạy tới, đều ở điều kiện `if (keyboard_open && FD_ISSET(STDIN_FILENO, &read_fds))` khi điều kiện sai. Trong thực tế không xảy ra: nếu `select` trả về mà không phải do socket thì chỉ có thể là do bàn phím.

**Giới hạn:** bàn phím giả là pipe, không phải terminal thật, và `tcflush` đã bị thay thế. Vì vậy test chỉ xác nhận client có gọi `tcflush` đúng tham số, không kiểm tra việc terminal thực sự bỏ các phím gõ sớm.
