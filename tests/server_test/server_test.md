# Unit test cho server cờ caro

Gồm các file:

| File | Vai trò |
|---|---|
| `tests/server_test/test_server.c` | Chương trình test: `#include` thẳng `server.c`, gọi từng hàm/handler của server và kiểm tra kết quả, trạng thái, thông báo gửi đi |
| `tests/server_test/run_server_test.sh` | Script chạy tự động: build kèm sanitizer (hoặc coverage), chạy test, tổng kết PASS/FAIL |
| `tests/server_test/test_plan.md` | Kế hoạch ban đầu: khung file test và danh sách nhóm test case cần viết |

Load test (`tests/load_test/load_test.c`) coi server là hộp đen và đo server có chịu được nhiều client không. Unit test thì nhìn vào bên trong: gọi trực tiếp từng hàm, đưa server vào từng trạng thái cụ thể, và kiểm tra **từng nhánh logic** của `server.c`, kể cả các nhánh lỗi khó gặp khi chạy thật (hết file descriptor, cổng bị chiếm, `send` lỗi...).

## 1. Cơ chế kiểm thử

### 1.1. Include thẳng `server.c`

```c
#define main server_main      // đổi tên main của server
#include "../../server.c"
#undef main
```

File test được biên dịch cùng với toàn bộ mã nguồn server trong **một đơn vị biên dịch**. Nhờ vậy test truy cập được mọi hàm và biến `static` (`clients[]`, `invites[]`, `matches[]`, `lock`, `handle_command`, `has_five`...) mà không cần sửa `server.c` hay tách header. Hàm `main` của server được đổi tên thành `server_main` để test có `main` riêng, và vẫn có thể gọi `server_main()` khi cần kiểm thử toàn hệ thống.

### 1.2. Client giả bằng cặp socket TCP thật

`new_session()` tạo một cặp socket TCP thật trên loopback (`tcp_pair`): một đầu gắn vào `ClientSession` của server, đầu kia (`peer[i]`) đóng vai client. Dùng TCP thật (không phải `socketpair`) để `getpeername`/`inet_ntop` trong server hoạt động và in đúng IP `127.0.0.1` trong thông báo 308.

Test gọi `handle_command(i, "LOGIN u1 1")` như thể server vừa đọc được dòng đó từ client `i`, rồi đọc phản hồi từ `peer[i]` bằng `recv_line(i)`. Socket client có thời gian chờ 1 s, nên nếu server quên gửi phản hồi thì test chỉ nhận chuỗi rỗng và báo FAIL, không bị treo.

### 1.3. Đưa server về trạng thái mong muốn

- `reset_world(users)`: đóng mọi session, xoá `invites[]`, `matches[]`, reset bộ đếm id, ghi lại `users.txt` với nội dung cho trước và xoá `matches.log`. Mỗi test case bắt đầu từ một trạng thái sạch, không phụ thuộc test chạy trước.
- `login(u, p)`: tạo session và đăng nhập, trả về index ở trạng thái `FREE`.
- `make_in_state(st, &other)`: đưa một client vào đúng trạng thái `CONNECTED` / `FREE` / `INVITING` / `INGAME`.
- `make_match(users, &a, &b)`: tạo sẵn một trận a (X) gặp b (O).
- `drain(i)` / `no_more_message(i)`: bỏ qua mọi thông báo đang chờ / xác nhận server **không** gửi thêm gì (chờ 50 ms bằng `poll`).

### 1.4. Kiểm tra kết quả

Hai macro `CHECK(điều_kiện)` và `CHECK_STR(thực_tế, mong_đợi)` đếm số lần đúng/sai. Khi sai, chúng in file, dòng và giá trị mong đợi/thực tế ra stderr nhưng **không dừng** chương trình, nên một lần chạy cho thấy toàn bộ các chỗ hỏng. Cuối cùng chương trình in `N passed, M failed` và trả mã thoát khác 0 nếu có test lỗi.

Ngoài phản hồi gửi cho client, test còn kiểm tra trạng thái bên trong (`clients[i]->state`, slot trong `matches[]`, `invites[]`) và nội dung file (`users.txt`, `matches.log`) sau mỗi thao tác.

### 1.5. Chặn `send()` để tái hiện race condition

```c
#define send(fd, buf, len, flags) hooked_send(fd, buf, len, flags)
```

Mọi lời gọi `send()` bên trong `server.c` đi qua `hooked_send`. Hàm này gửi thật, rồi nếu được cài hook cho đúng fd đó **và** lúc đó server không giữ `lock` (kiểm tra bằng `pthread_mutex_trylock`), nó chạy một hàm chen ngang, ví dụ: client khác ngắt kết nối và fd của họ được cấp lại cho client mới. Nhờ vậy test tái hiện được một khoảng hở rất hẹp giữa hai thread một cách **tất định**, điều mà load test chỉ có thể gặp ngẫu nhiên.

### 1.6. Chạy kèm Sanitizer và đo coverage

Mặc định script build với `-fsanitize=address,undefined`: AddressSanitizer bắt tràn bộ đệm, use-after-free, rò bộ nhớ; UndefinedBehaviorSanitizer bắt tràn số nguyên, dịch bit sai, truy cập lệch... Với `COVERAGE=1`, script build `-O0 --coverage` rồi dùng `gcov` để báo bao nhiêu dòng và nhánh của `server.c` đã được chạy qua.

### 1.7. Cách ly dữ liệu

`main()` của test tạo thư mục tạm `/tmp/caro_test_XXXXXX` và `chdir` vào đó trước khi chạy, nên mọi `users.txt`, `matches.log` do test tạo ra đều nằm ở đây và bị xoá khi xong. Test **không làm thay đổi** dữ liệu trong thư mục dự án. Log `printf` của server bị chuyển sang `/dev/null` để không lẫn với kết quả test.

## 2. Các nhóm test case

### 2.1. Nhóm A: hàm thuần

Các hàm không cần socket: `valid_username`/`valid_password`, `is_command`, `parse_move` (toạ độ hợp lệ, ngoài bàn cờ, thiếu/thừa tham số), `has_five` (ngang, dọc, hai đường chéo, sát mép, đúng 5 và nhiều hơn 5), `get_rank`, tìm/thêm tài khoản, quản lý lời mời, `handle_wrong_state`, lưu điểm và các hàm phụ trợ khác.

### 2.2. Nhóm B: `read_message`

Đọc dòng từ socket: một lần `recv` chứa nhiều dòng hoặc nửa dòng, dòng quá dài (> 1024 ký tự) bị bỏ và trả 227, dòng chứa `\0`, client đóng kết nối giữa chừng. Kèm theo là nhánh `send_message` gặp lỗi.

### 2.3. Nhóm C: thứ tự ưu tiên lỗi

Khi một lệnh vừa sai cú pháp vừa sai trạng thái, server phải trả mã lỗi theo đúng thứ tự ưu tiên trong `PROTOCOL.md`. Nhóm này cũng gọi thẳng các handler để phủ nhánh kiểm tra cú pháp dự phòng bên trong từng handler.

### 2.4. Nhóm D: ma trận lệnh × trạng thái

Viết dạng bảng: mỗi lệnh được gửi ở cả 4 trạng thái `CONNECTED`, `FREE`, `INVITING`, `INGAME`, và kiểm tra mã phản hồi. Bảng này đảm bảo không có tổ hợp lệnh/trạng thái nào bị bỏ sót.

### 2.5. Nhóm E + F: nghiệp vụ từng lệnh và thông báo 308

| Lệnh | Nội dung kiểm tra chính |
|---|---|
| `REGISTER`, `LOGIN`, `LOGOUT` | đăng ký trùng tên, sai mật khẩu, tài khoản đang được dùng, dữ liệu ghi vào `users.txt` |
| `LIST` | số dòng, điểm, hạng, trạng thái của từng người chơi |
| `CHALLENGE`, `ACCEPT`, `DENY`, `CANCEL` | thông báo 301/302/303/304 tới đúng người, lời mời hết hạn, chấp nhận khi đối phương đã bận, hết slot trận |
| `MOVE` | sai lượt, ô đã có quân, thắng 5 quân, hoà khi đầy bàn |
| `SURRENDER`, `QUIT`, ngắt kết nối | đối thủ thắng, điểm và `matches.log` được cập nhật, lời mời bị huỷ |

Thông báo `308 MATCH_END` được parse lại từng dòng (hàm `check_match_end`): số nước đi khớp số dòng move, IP là `127.0.0.1`, điểm in ra là điểm **sau** khi cập nhật, `move_id` bắt đầu từ 1 và luân phiên tên X/O.

### 2.6. Nhóm G + H: `handle_client` trong thread

Chạy `handle_client` thật bằng `pthread_create`, ghi các dòng thô từ `peer` (lệnh 1100 ký tự, `QUIT\n`...), đọc phản hồi rồi `pthread_join`. Sau đó kiểm tra session đã được giải phóng (`clients[i] == NULL`), socket đã đóng (client đọc được EOF), trận đang chơi được xử thua và lời mời đang chờ bị huỷ.

### 2.7. Nhóm I: socket của client đã ngắt kết nối bị tái sử dụng

Một handler lấy `client_socket` của **người khác** khi đang giữ lock, mở lock, rồi mới gửi thông báo. Trong khoảng hở đó, người kia có thể ngắt kết nối (fd bị `close`), và `accept()` cấp ngay số fd vừa trống cho một client mới. Thông báo khi đó bị gửi **nhầm** sang client mới.

Test dùng `hooked_send` (mục 1.5) để chen đúng chuỗi sự kiện này vào 4 lệnh `CANCEL`, `DENY`, `LOGOUT`, `CHALLENGE`. **PASS khi** client mới không nhận được gì. Nếu bị lộ, test in ra dòng bị gửi nhầm, ví dụ:

```text
  [stale fd] CANCEL: client mới nhận nhầm "302 INVITE_CANCELLED 1"
```

### 2.8. Kiểm thử toàn hệ thống qua `server_main`

- Cổng 8080 bị chiếm → `bind` lỗi, `server_main` trả 1.
- Hết file descriptor (hạ `RLIMIT_NOFILE`) → `socket()` lỗi, `server_main` trả 1.
- Chạy server thật trong một thread, kết nối qua TCP, đi một vòng `LIST` → `REGISTER` → `LOGIN` → `QUIT`.
- `clients[]` đầy → client mới nhận `309 SERVER_FULL`.
- `shutdown` socket lắng nghe → `accept()` lỗi, server thoát vòng lặp.

Nếu cổng 8080 đang được dùng bởi một server khác, phần này bị **SKIP** (in ra stderr) thay vì báo lỗi.

## 3. Hướng dẫn chạy

### 3.1. Cách nhanh nhất: chạy script

```bash
# Từ thư mục gốc dự án. Nên tắt server đang chạy ở cổng 8080 để không bị SKIP phần server_main.
tests/server_test/run_server_test.sh              # build với ASan + UBSan rồi chạy
SAN=thread tests/server_test/run_server_test.sh   # build với ThreadSanitizer
SAN=none tests/server_test/run_server_test.sh     # build thường, chạy nhanh nhất
COVERAGE=1 tests/server_test/run_server_test.sh   # đo độ phủ server.c bằng gcov
```

| Biến | Mặc định | Ý nghĩa |
|---|---|---|
| `SAN` | `address,undefined` | sanitizer truyền cho `-fsanitize=`; `none` để tắt |
| `COVERAGE` | 0 | `1`: build `-O0 --coverage` (tắt sanitizer), chạy xong in thống kê `gcov` của `server.c` |

Muốn chạy cả unit test lẫn load test một lần: `tests/run_all_tests.sh` (xem phần đầu file script để biết các biến `UNIT_SAN`, `LOAD_SAN`, `COVERAGE`, `N`, `K`, `R`).

Script trả mã thoát `0` nếu mọi test PASS và sanitizer không báo lỗi; ngược lại trả `1`. Với `COVERAGE=1`, file build và báo cáo `server.c.gcov` nằm trong thư mục tạm mà script in ra ở cuối.

### 3.2. Chạy thủ công

```bash
gcc -Wall -g -fsanitize=address,undefined tests/server_test/test_server.c -o tests/server_test/run_server_tests -pthread
./tests/server_test/run_server_tests        # in "N passed, M failed"

# Đo coverage
gcc -Wall -g -O0 --coverage tests/server_test/test_server.c -o tests/server_test/run_server_tests -pthread
./tests/server_test/run_server_tests
gcov -b -o tests/server_test tests/server_test/run_server_tests-test_server.gcda
```

**Lưu ý:**
- Chỉ có dòng tổng kết `N passed, M failed` in ra stdout; các dòng `FAIL ...`, `SKIP ...` và báo cáo sanitizer in ra stderr.
- Phải biên dịch file test, **không** biên dịch kèm `server.c` (vì `server.c` đã được `#include`, biên dịch thêm sẽ bị trùng định nghĩa).
- Lệnh `gcov` sinh các file `*.gcov` ở thư mục hiện tại; chúng đã được thêm vào `.gitignore`.

## 4. Kết quả tham khảo và cách đọc

Chạy `tests/server_test/run_server_test.sh` và `COVERAGE=1 tests/server_test/run_server_test.sh` trên WSL2 với `server.c` hiện tại:

```text
  [stale fd] CANCEL: client mới nhận nhầm "302 INVITE_CANCELLED 1"
FAIL .../tests/server_test/test_server.c:1202: !leaked
  [stale fd] DENY: client mới nhận nhầm "303 INVITE_DENIED"
FAIL .../tests/server_test/test_server.c:1202: !leaked
  [stale fd] LOGOUT: client mới nhận nhầm "302 INVITE_CANCELLED 1"
FAIL .../tests/server_test/test_server.c:1202: !leaked
  [stale fd] CHALLENGE: client mới nhận nhầm "301 NEW_INVITE 1 alice"
FAIL .../tests/server_test/test_server.c:1202: !leaked
886 passed, 4 failed

================ Độ phủ server.c ================
Lines executed:96.64% of 745
Branches executed:100.00% of 494
Taken at least once:93.72% of 494
Calls executed:94.59% of 259
```

**Nhận xét:**

1. **886 / 890 kiểm tra PASS**, sanitizer không báo lỗi bộ nhớ hay hành vi không xác định nào.

2. **4 FAIL đều thuộc Nhóm I** (mục 2.7). Đây là lỗi thật của server, không phải lỗi của test: các handler `CANCEL`, `DENY`, `LOGOUT`, `CHALLENGE` gửi thông báo cho người khác **sau khi đã mở lock**, nên có thể gửi nhầm vào socket đã được cấp lại cho client mới. Cách sửa là gửi thông báo khi còn giữ lock, hoặc kiểm tra lại session của người nhận (ví dụ so sánh một mã phiên) ngay trước khi gửi.

3. **Coverage 96,6% dòng, 93,7% nhánh.** Phần chưa chạy tới chủ yếu là các nhánh lỗi hệ thống khó tạo trong test trong `server_main` (`setsockopt`, `listen`, `malloc`, `pthread_create` thất bại). Xem file `server.c.gcov` (dòng bắt đầu bằng `#####`) để biết chính xác dòng nào còn thiếu.
