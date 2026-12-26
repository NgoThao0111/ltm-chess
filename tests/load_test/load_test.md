# Kiểm thử chịu tải (Load Test) cho server cờ caro

Gồm hai file:

| File | Vai trò |
|---|---|
| `tests/load_test/load_test.c` | Chương trình sinh tải: tạo nhiều client ảo, gửi lệnh theo giao thức tới server thật, đo độ trễ và kiểm tra phản hồi |
| `tests/load_test/run_load_test.sh` | Script chạy tự động: build, khởi động server trong thư mục tạm, theo dõi tài nguyên, chạy các kịch bản, tổng kết PASS/FAIL |

Unit test (`tests/server_test/test_server.c`) kiểm tra từng hàm và đi qua từng nhánh logic. Load test thì coi server là hộp đen: chạy đúng file `./server`, kết nối qua TCP như client thật, và xem server có **đúng**, **nhanh** và **ổn định** không khi nhiều client cùng hoạt động.

## 1. Cơ chế kiểm thử

### 1.1. Client ảo

- Mỗi client ảo là **một thread** trong `load_test`, có **một socket TCP** riêng tới server. 100 client ảo tương ứng 100 kết nối đồng thời, giống 100 người chơi thật.
- Client ảo nói đúng giao thức trong `PROTOCOL.md`. Nó gửi lệnh kết thúc bằng `\n`, đọc phản hồi theo dòng qua một bộ đệm riêng (một lần `recv` có thể chứa nhiều dòng hoặc nửa dòng), và tách **phản hồi** (`1xx`/`2xx`) khỏi các **thông báo bất đồng bộ** (`3xx`) có thể chen vào giữa.
- Socket bật `TCP_NODELAY`, để độ trễ đo được là thời gian xử lý của server chứ không bị thuật toán Nagle cộng thêm.
- Mỗi lần chạy dùng username mới (`lt<số>0`, `lt<số>1`, ...), nên chạy lại nhiều lần không bị trùng tài khoản.

### 1.2. Tạo tải đồng thời bằng barrier

Các thread kết nối và đăng nhập trước, sau đó cùng dừng ở `pthread_barrier_wait`. Khi tất cả đã sẵn sàng, chúng **cùng lúc** bắt đầu gửi lệnh. Nhờ vậy N client thực sự gửi tải đồng thời, không có cảnh client đầu đã xong việc trước khi client cuối kịp kết nối.

### 1.3. Đo lường

Với mỗi request, client ảo ghi lại thời điểm gửi lệnh `t0`, chờ đến khi nhận đúng mã phản hồi mong đợi, rồi tính **độ trễ = now − t0** (đồng hồ `CLOCK_MONOTONIC`, đơn vị micro giây). Với `LIST`, độ trễ tính đến khi nhận đủ `n` dòng danh sách.

Mỗi thread lưu mẫu đo vào mảng riêng nên không phải tranh khoá. Khi chạy xong, các mảng được gộp và sắp xếp, rồi in ra cho từng loại lệnh:

| Cột | Ý nghĩa |
|---|---|
| Số lần | số request thành công |
| Lỗi | số request sai mã phản hồi, hết thời gian chờ (mặc định 10 s) hoặc bị ngắt kết nối |
| TB | độ trễ trung bình |
| p50 / p95 / p99 | phân vị: 50% / 95% / 99% số request nhanh hơn giá trị này |
| Max | request chậm nhất |
| Throughput | tổng request thành công / tổng thời gian chạy |

Phân vị cao (p95, p99) quan trọng hơn trung bình. Server có thể trả lời đa số request rất nhanh nhưng thỉnh thoảng bắt người chơi chờ cả giây, và chỉ p99 hay Max mới cho thấy điều đó.

### 1.4. Kiểm tra tính đúng dưới tải

Load test không chỉ đo tốc độ. Mọi phản hồi đều được đối chiếu với giao thức: sai mã, thiếu dòng hoặc hết thời gian chờ đều bị tính là **lỗi**. Kịch bản chỉ PASS khi số lỗi bằng 0 và các điều kiện riêng của kịch bản đều thoả.

### 1.5. Giám sát tài nguyên server

Trong lúc chạy, `run_load_test.sh` đọc `/proc/<pid>` của server mỗi 0,2 s để ghi lại **RSS** (bộ nhớ thực), **số thread** và **số file descriptor**. Cuối cùng script in giá trị lớn nhất và giá trị sau khi mọi client đã thoát. Nếu sau khi chạy xong server vẫn còn nhiều thread hoặc FD, nghĩa là server bị **rò tài nguyên**: không đóng socket hoặc thread không kết thúc.

Script cũng kiểm tra server còn sống sau mỗi kịch bản. Nếu server bị crash, script in phần cuối của `server.log`.

### 1.6. Chạy kèm Sanitizer

Với `SAN=thread`, server được build bằng `-fsanitize=thread` (ThreadSanitizer). Khi có tải, nhiều thread truy cập `clients[]`, `invites[]`, `matches[]` cùng lúc. Nếu chỗ nào đọc/ghi mà không giữ `lock`, TSan sẽ báo **data race**, kể cả khi lần chạy đó chưa gây ra lỗi nhìn thấy được. `SAN=address` dùng AddressSanitizer để bắt tràn bộ đệm và use-after-free (ví dụ gửi tới session đã bị `free`).

### 1.7. Cách ly dữ liệu

Server được chạy trong thư mục tạm `/tmp/caro_load_XXXXXX` với `users.txt` rỗng. Load test tạo hàng trăm tài khoản và ghi `matches.log`, nhưng **không làm thay đổi** `users.txt` hay `matches.log` trong thư mục dự án.

## 2. Các kịch bản

### 2.1. `capacity`: giới hạn số kết nối

**Mục tiêu:** server phục vụ đúng `MAX_CLIENTS` (100) kết nối, và từ chối phần còn lại một cách đúng giao thức thay vì treo hay crash.

**Cách làm:**
1. Mở N kết nối cùng lúc. Script dùng N = 150, tức là vượt giới hạn 50 kết nối.
2. Client bị từ chối phải nhận `309 SERVER_FULL` rồi bị đóng kết nối.
3. Client được nhận gửi `LIST` khi chưa đăng nhập, và phải nhận `209 NOT_AUTHENTICATED`. Như vậy là có một thread thật đang phục vụ client đó.
4. Giữ đủ N kết nối trong 1 s, sau đó gửi `QUIT`.

**PASS khi:** đúng `min(N, 100)` client được phục vụ và đúng `N − 100` client nhận 309.

### 2.2. `list`: nhiều request nhỏ liên tục

**Mục tiêu:** đo độ trễ và throughput của chu trình request/response khi mọi người chơi đều đang online.

**Cách làm:** mỗi client `REGISTER`, `LOGIN`, đợi barrier, gửi `LIST` K lần liên tiếp (đọc đủ `n` dòng mỗi lần), rồi `LOGOUT` và `QUIT`.

Kịch bản này kiểm tra phần nặng nhất của server: `LIST` duyệt toàn bộ `clients[]` khi đang giữ `lock` toàn cục.

### 2.3. `game`: nhiều ván đấu chạy song song

**Mục tiêu:** kiểm tra toàn bộ luồng chơi khi có nhiều trận cùng lúc: thách đấu, nhận lời, chuyển nước đi, kết thúc ván, ghi điểm và ghi log.

**Cách làm:** ghép client thành từng cặp (0, 1), (2, 3), ... Mỗi cặp chơi R ván liên tiếp:
1. Người thách đấu gửi `CHALLENGE` → `105`. Người nhận chờ `301`, gửi `ACCEPT <id>` → `106`. Người thách đấu nhận `304`, cả hai nhận `305`.
2. Hai bên đánh luân phiên: người đến lượt gửi `MOVE` và chờ `109`, người kia chờ `307 OPPONENT_MOVED`.
3. Đánh kín 100 ô của bàn 10×10, cả hai nhận `308 MATCH_END ... 100 - DRAW` kèm 2 dòng người chơi và **đủ 100 dòng nước đi**.
4. Sang ván sau thì đổi người thách đấu (người cầm X).

**Vì sao chọn ván hoà?** Bàn cờ được dựng theo mẫu `board[r][c] = ((c/2 + r) % 2) ? 'O' : 'X'`: 50 ô X, 50 ô O trên bàn 10×10, không hướng nào có 5 quân liên tiếp. Chọn ván hoà vì hai lý do:
- Điểm của mọi người giữ nguyên bằng 0, nên ván sau không bị chặn bởi luật chênh hạng ±10 (`213 RANK_INVALID`). Nếu một bên luôn thắng, thứ hạng giữa nhóm 50 người thắng và nhóm 50 người thua có thể chênh nhau 50 bậc.
- Mỗi ván đánh kín bàn tạo **100 nước đi**. Thông báo `308` có **103 dòng**: 1 dòng tiêu đề, 2 dòng người chơi và 100 dòng nước đi. Cùng nội dung được gửi cho cả hai người và ghi vào `matches.log`.

Ngoài độ trễ `MOVE`, kịch bản còn đo `MATCH(ván)`: thời gian từ lúc gửi `CHALLENGE` đến khi nhận xong `308`.

### 2.4. `churn`: kết nối và ngắt liên tục

**Mục tiêu:** kiểm tra server dọn dẹp đúng khi client ngắt kết nối đột ngột (mất mạng, tắt cửa sổ), không qua `QUIT`.

**Cách làm:** mỗi client lặp K lần: kết nối, `LOGIN`, có khi gửi thêm `LIST`, rồi `close()` ngay lập tức. Ở vòng sau, client đăng nhập lại cùng tài khoản. Nếu server chưa dọn phiên cũ, nó sẽ trả `207 ACCOUNT_IN_USE` mãi và client ghi lỗi.

Sau cùng, load test mở lại 100 kết nối mới. **PASS khi** cả 100 kết nối đều được phục vụ, tức là không có slot nào trong `clients[]` bị rò.

## 3. Hướng dẫn chạy

### 3.1. Cách nhanh nhất: chạy script

```bash
# Từ thư mục gốc dự án. Cần tắt server đang chạy ở cổng 8080 trước.
tests/load_test/run_load_test.sh                    # chạy cả 4 kịch bản: capacity, list, game, churn
tests/load_test/run_load_test.sh game churn         # chỉ chạy một số kịch bản
N=60 K=100 R=3 tests/load_test/run_load_test.sh     # 60 client, 100 LIST/client, 3 ván/cặp
SAN=thread tests/load_test/run_load_test.sh         # build server với ThreadSanitizer (chậm hơn 5–15 lần)
SAN=address tests/load_test/run_load_test.sh        # build server với AddressSanitizer
```

| Biến | Mặc định | Ý nghĩa |
|---|---|---|
| `N` | 100 | số client đồng thời (`capacity` dùng N+50, `churn` dùng N/2) |
| `K` | 50 | `list`: số lệnh LIST mỗi client; `churn`: số lần kết nối lại |
| `R` | 2 | `game`: số ván mỗi cặp |
| `SAN` | (trống) | `thread` hoặc `address` |

Muốn chạy cả unit test lẫn load test một lần: `tests/run_all_tests.sh` (xem phần đầu file script để biết các biến `UNIT_SAN`, `LOAD_SAN`, `COVERAGE`, `N`, `K`, `R`).

Script trả mã thoát `0` nếu mọi kịch bản PASS, server không crash và sanitizer không báo lỗi; ngược lại trả `1`. Log server và số liệu giám sát nằm trong thư mục tạm mà script in ra ở cuối.

### 3.2. Chạy thủ công với server tự bật

```bash
# Terminal 1: chạy server trong thư mục riêng để không đụng users.txt thật
mkdir -p /tmp/caro && cd /tmp/caro && : > users.txt
gcc -Wall -O2 /đường/dẫn/ltm-chess/server.c -o server -pthread
./server > server.log

# Terminal 2: build và chạy load test
gcc -Wall -O2 tests/load_test/load_test.c -o tests/load_test/load_test -pthread
./tests/load_test/load_test -s capacity -n 150
./tests/load_test/load_test -s list  -n 100 -k 50
./tests/load_test/load_test -s game  -n 100 -r 2
./tests/load_test/load_test -s churn -n 50  -k 50
./tests/load_test/load_test -h       # xem tất cả tuỳ chọn
```

Tuỳ chọn của `load_test`: `-s` kịch bản, `-n` số client, `-k` số lệnh/số vòng, `-r` số ván, `-H` host, `-p` cổng, `-t` thời gian chờ tối đa một phản hồi (ms), `-w` thời gian giữ kết nối ở `capacity` (ms).

Server có thể chạy trên một máy khác trong mạng LAN: `./tests/load_test/load_test -H 192.168.1.10 -s game`. Khi đó độ trễ đo được bao gồm cả độ trễ mạng.

**Lưu ý:**
- Nên chuyển log của server ra file (`> server.log`). Server in một dòng cho mỗi lệnh, nên in ra terminal sẽ làm chậm server và kết quả đo bị sai.
- Nếu `-n` lớn hơn khoảng 1000, cần tăng giới hạn file descriptor bằng `ulimit -n 4096`.
- `-n` lớn hơn 100 ở các kịch bản `list`, `game`, `churn` sẽ có client nhận 309 và bị tính là lỗi. Đây là hành vi đúng của server, không phải bug.

## 4. Kết quả tham khảo và cách đọc

Chạy `tests/load_test/run_load_test.sh` với cấu hình mặc định (`N=100`, `K=50`, `R=2`) trên WSL2, server build `-O2`:

```text
capacity (150 client):  Được phục vụ 100 | 309 SERVER_FULL: 50       PASS
  CONNECT  p50 0.08 ms | p95 1004.12 ms | p99 1005.44 ms

list (100 client × 50 LIST = 5000 LIST):                            PASS
  LIST     p50 435.89 ms | p95 1507.89 ms | p99 2251.79 ms | max 5444.09 ms
  Toàn kịch bản: 32.01 s | 5400 request thành công | 169 request/s

game (50 cặp × 2 ván × 100 nước = 10000 MOVE):                       PASS
  MOVE     p50 0.76 ms | p95 3.27 ms | p99 5.60 ms | max 18.70 ms
  MATCH    trung bình 2.32 s/ván | 100/100 ván hoàn thành
  Toàn kịch bản: 4.79 s | 10500 request thành công | 2191 request/s

churn (50 client × 50 lần ngắt đột ngột = 2500 lượt kết nối):        PASS
  LOGIN    p50 51.42 ms | p95 128.42 ms | p99 169.69 ms
  Kiểm tra rò slot: 100/100 kết nối mới được phục vụ

Tài nguyên: RSS lớn nhất 5.0 MB | 101 thread | 105 FD
            Sau khi chạy xong: RSS 3.4 MB | 1 thread | 4 FD
TỔNG KẾT: PASS
```

Throughput được tính cho tất cả các lệnh trong từng kịch bản, gồm cả đăng ký, đăng nhập và thoát.

**Nhận xét rút ra từ kết quả:**

1. **Cả 4 kịch bản đều PASS, không có lỗi.** Kịch bản game có 100 client, ghép thành 50 cặp; mỗi cặp chơi 2 ván, tổng cộng 100 ván và 10 000 nước đi. Sau khi các client thoát, server còn 1 thread và 4 FD.

2. **`LIST` là điểm nghẽn rõ nhất.** p50 là 435,89 ms và Max khoảng 5,44 s. `handle_list` gọi `get_rank()` nhiều lần; mỗi lần lại mở và đọc `users.txt` trong khi đang giữ mutex. Có thể cải thiện bằng cách tính hạng ít lần hơn hoặc lưu bảng điểm trong RAM.

3. **CONNECT có p95 khoảng 1 s** khi 150 client cùng kết nối. Server phục vụ đúng 100 client và trả `309 SERVER_FULL` cho 50 client còn lại.

4. **Một ván 100 nước mất trung bình khoảng 2,32 s**, tính từ lúc gửi `CHALLENGE` đến khi nhận đủ kết quả và log `308`.

Kết quả có thể thay đổi theo máy và tải lúc chạy. Có thể tăng `K` hoặc `R` để kiểm tra thêm; số kết nối được phục vụ đồng thời vẫn giới hạn ở 100 theo `MAX_CLIENTS`.
