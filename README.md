# Game Cờ Caro qua mạng (IT4062)

Xây dựng ứng dụng chơi cờ caro trực tuyến

## Cách chạy

```bash
# Biên dịch
gcc -Wall server.c -o server -pthread
gcc -Wall client.c -o client

# Terminal 1
./server

# Terminal 2 
./client
```

Server lắng nghe ở cổng **8080**. Client kết nối tới `127.0.0.1:8080`.

## Hướng dẫn sử dụng client

Sau khi kết nối, client hiện dấu nhắc `>`. Gõ lệnh rồi nhấn Enter. Tên lệnh phải viết **HOA** (trừ `/help`), các tham số cách nhau bằng dấu cách.

### Danh sách lệnh

| Lệnh | Dùng khi | Chức năng |
|---|---|---|
| `REGISTER <username> <password>` | Chưa đăng nhập | Đăng ký tài khoản |
| `LOGIN <username> <password>` | Chưa đăng nhập | Đăng nhập |
| `LOGOUT` | Đang rảnh | Đăng xuất |
| `LIST` | Đang rảnh | Xem những người chơi có thể thách đấu |
| `CHALLENGE <username>` | Đang rảnh | Gửi lời thách đấu |
| `ACCEPT <invite_id>` | Đang rảnh | Nhận lời thách đấu |
| `DENY <invite_id>` | Đang rảnh | Từ chối lời thách đấu |
| `CANCEL` | Đang chờ đối thủ trả lời | Huỷ lời thách đấu đã gửi |
| `MOVE <row> <column>` | Đang trong ván | Đánh vào ô (hàng, cột), toạ độ từ 0 đến 9 |
| `SURRENDER` | Đang trong ván | Xin thua |
| `QUIT` | Mọi lúc | Thoát. Nếu đang trong ván thì bị xử thua |
| `/help` | Mọi lúc | Xem danh sách lệnh |

- `username` dài 1–30 ký tự, chỉ gồm chữ cái không dấu và chữ số. `password` dài 1–30 ký tự, không chứa khoảng trắng.
- Chỉ thách đấu được người đang rảnh và chênh không quá 10 bậc xếp hạng.
- `invite_id` là số ở dòng `Invite ID` khi nhận lời thách đấu.

### Ví dụ một ván đấu

Bật server và mở hai client ở hai terminal, rồi gõ lần lượt từ trên xuống:

| Bước | Client 1 (`an`) | Client 2 (`binh`) |
|---|---|---|
| 1. Đăng ký | `REGISTER an 123` | `REGISTER binh 123` |
| 2. Đăng nhập | `LOGIN an 123` | `LOGIN binh 123` |
| 3. Thách đấu | `CHALLENGE binh` | |
| 4. Nhận lời | | `ACCEPT 1` (thay `1` bằng `Invite ID` nhận được) |
| 5. Đánh cờ | `MOVE 4 4` | |
| 6. Đánh cờ | | `MOVE 5 5` |
| 7. Kết thúc | `SURRENDER` | |

Người gửi lời thách đấu cầm **X** và đi trước. Ai có từ 5 quân liên tiếp theo hàng ngang, dọc hoặc chéo thì thắng; đánh kín bàn 10×10 mà chưa ai thắng thì hoà. Hết ván, cả hai client đều hiện kết quả, điểm mới và toàn bộ nước đi.

### Một số lỗi thường gặp

Khi lệnh không thực hiện được, client in `[Error]: <tên lỗi>`:

| Lỗi | Nguyên nhân |
|---|---|
| `UNKNOWN_COMMAND` | Sai tên lệnh, hoặc gõ chữ thường |
| `SYNTAX_ERROR` | Thiếu, thừa hoặc sai kiểu tham số |
| `NOT_AUTHENTICATED` | Chưa đăng nhập |
| `ACCOUNT_IN_USE` | Tài khoản đang đăng nhập ở client khác |
| `PLAYER_NOT_FREE` | Đối thủ đang trong ván hoặc đang chờ lời thách đấu khác |
| `RANK_INVALID` | Chênh lệch quá 10 bậc xếp hạng |
| `NOT_IN_TURN` | Chưa đến lượt |
| `INVALID_MOVE` | Ô nằm ngoài bàn cờ hoặc đã có quân |

Danh sách đầy đủ lệnh và mã phản hồi: [PROTOCOL.md](PROTOCOL.md).

## Kiểm thử

Cần Linux hoặc WSL, có `bash` và `gcc`. Chạy từ thư mục gốc của dự án, và **tắt server đang chạy ở cổng 8080 trước**. Các script tự biên dịch và dùng dữ liệu tạm, không đụng tới `users.txt` và `matches.log` thật.

```bash
# Chạy tất cả
tests/run_all_tests.sh

# Hoặc chạy riêng từng phần
tests/server_test/run_server_test.sh    # unit test server
tests/client_test/run_client_test.sh    # unit test client (không cần cổng 8080)
tests/load_test/run_load_test.sh        # kiểm thử chịu tải
```

Mỗi script in `TỔNG KẾT: PASS` hoặc `FAIL` ở cuối (`run_all_tests.sh` in bảng kết quả của cả ba phần) và trả mã thoát 0 khi tất cả đều đạt. Không chạy unit test server và load test cùng lúc, vì cả hai đều dùng cổng 8080.

### Tuỳ chọn

```bash
# Đo độ phủ mã nguồn của unit test (cần gcov)
COVERAGE=1 tests/server_test/run_server_test.sh
COVERAGE=1 tests/client_test/run_client_test.sh

# Tìm data race bằng ThreadSanitizer
SAN=thread tests/server_test/run_server_test.sh
SAN=thread tests/load_test/run_load_test.sh

# Load test: chọn kịch bản (capacity, list, game, churn) và mức tải
tests/load_test/run_load_test.sh game churn
N=60 K=100 R=3 tests/load_test/run_load_test.sh
```

`N` là số client đồng thời (mặc định 100), `K` là số lệnh `LIST` hoặc số lần kết nối lại của mỗi client (mặc định 50), `R` là số ván mỗi cặp (mặc định 2).

Chi tiết từng phần: [unit test server](tests/server_test/server_test.md), [unit test client](tests/client_test/client_test.md), [load test](tests/load_test/load_test.md).

## Tiến độ

| # | Yêu cầu | Điểm | Trạng thái |
|---|---|---|---|
| 1 | Xử lý truyền dòng | 1 | Xong |
| 2 | Cơ chế vào/ra socket trên server | 2 | Xong |
| 3 | Đăng ký và quản lý tài khoản | 2 | Xong |
| 4 | Đăng nhập và quản lý phiên | 2 | Xong |
| 5 | Danh sách người chơi sẵn sàng | 2 | Xong |
| 6 | Thách đấu (chênh hạng ±10) | 2 | Xong |
| 7 | Nhận / từ chối thách đấu | 1 | Xong |
| 8 | Chuyển thông tin nước đi | 2 | Xong |
| 9 | Kiểm tra nước đi hợp lệ | 1 | Xong |
| 10 | Xác định kết quả thắng/thua/hoà | 1 | Xong |
| 11 | Ghi log ván đấu | 1 | Xong |
| 12 | Gửi kết quả và log cho 2 người chơi | 2 | Xong |
| 13 | Xin ngừng ván (người xin thua) | 1 | Xong |
| | **Đã xong** | **20 / 20** | |

Tính điểm xếp hạng: thắng **+3**, hoà **0**, thua **−3**.

