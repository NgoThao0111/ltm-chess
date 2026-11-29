# Đặc tả giao thức cờ caro trực tuyến

## Sơ đồ chuyển trạng thái

```mermaid
stateDiagram-v2
    CONNECTED --> AUTHENTICATED: LOGIN
    AUTHENTICATED --> CONNECTED: LOGOUT
    AUTHENTICATED --> INVITING: CHALLENGE
    INVITING --> AUTHENTICATED: CANCEL / Bị từ chối / Bị hủy
    AUTHENTICATED --> INGAME: ACCEPT
    INVITING --> INGAME: Đối phương chấp nhận
    INGAME --> AUTHENTICATED: SURRENDER / Kết thúc trận

    note right of CONNECTED: Chưa đăng nhập
    note right of AUTHENTICATED: Sẵn sàng
    note left of INVITING: Đang gửi lời mời
    note right of INGAME: Đang chơi
```

## Đặc tả các lệnh và response

### A. Trạng thái CONNECTED

Kết nối với server nhưng chưa đăng nhập.

Nếu gọi lệnh thuộc nhóm này ở trạng thái khác:

| Trạng thái hiện tại | Response |
|---|---|
| AUTHENTICATED | `206 ALREADY LOGGED IN` |
| INVITING | `214 ALREADY INVITING` |
| INGAME | `206 ALREADY LOGGED IN` |

#### 1. REGISTER

Request:

```text
REGISTER <username> <password>
```

| Response | Ý nghĩa |
|---|---|
| `100 OK` | Đăng ký thành công |
| `200 USERNAME IN USE` | Tên đăng nhập đã tồn tại |
| `201 INVALID USERNAME` | Tên đăng nhập không hợp lệ |
| `202 INVALID PASSWORD` | Mật khẩu không hợp lệ |

Trạng thái sau khi thành công: `CONNECTED`.

#### 2. LOGIN

Request:

```text
LOGIN <username> <password>
```

| Response | Ý nghĩa |
|---|---|
| `100 OK <score>` | Đăng nhập thành công |
| `205 WRONG USERNAME OR PASSWORD` | Tài khoản không tồn tại hoặc mật khẩu sai |
| `207 ACCOUNT IN USE` | Tài khoản đã đăng nhập trên socket khác |

Trạng thái sau khi thành công: `AUTHENTICATED`.

---

### B. Trạng thái AUTHENTICATED

Đã đăng nhập, chưa gửi lời mời và chưa tham gia trận đấu.

Nếu gọi lệnh thuộc nhóm này ở trạng thái khác:

| Trạng thái hiện tại | Response |
|---|---|
| CONNECTED | `209 NOT AUTHENTICATED` |
| INVITING | `214 ALREADY INVITING` |
| INGAME | `210 ALREADY IN GAME` |

#### 3. LOGOUT

Request:

```text
LOGOUT
```

| Response | Ý nghĩa |
|---|---|
| `100 OK` | Đăng xuất thành công |

Trạng thái sau khi thành công: `CONNECTED`.

Server đồng thời phải hủy tất cả lời mời đang chờ mà người chơi đã nhận được.

#### 4. LIST

Request:

```text
LIST
```

Success response:

```text
100 OK
Available players: <number_of_players>
<username> <rank> <score>
<username> <rank> <score>
...
```

Ví dụ:

```text
100 OK
Available players: 3
player1 3 30
player2 5 24
player3 7 18
```

Nếu không có người chơi phù hợp:

```text
100 OK
Available players: 0
```

Vì LIST liệt kê những người chơi **có thể khiêu chiến**, danh sách nên thỏa mãn các điều kiện:

- Đang ở trạng thái `AUTHENTICATED`.
- Không phải chính người gửi yêu cầu.
- Chênh lệch thứ hạng không quá 10 bậc.
- Không có lời mời đang chờ từ người đó gửi đến mình.

Server vẫn phải kiểm tra lại các điều kiện khi nhận `CHALLENGE`, vì danh sách có thể đã lỗi thời.

Trạng thái sau khi thành công: `AUTHENTICATED`.

#### 5. CHALLENGE

Request:

```text
CHALLENGE <username>
```

| Response | Ý nghĩa |
|---|---|
| `100 OK <challenge_id>` | Gửi lời mời thành công |
| `208 SELF CHALLENGE` | Thách đấu chính mình |
| `211 PLAYER OFFLINE` | Đối phương không online |
| `212 UNKNOWN USERNAME` | Tài khoản đối phương không tồn tại |
| `213 RANK INVALID` | Chênh lệch thứ hạng quá 10 bậc |
| `215 PLAYER INVITING` | Đối phương đang gửi lời mời |
| `217 PLAYER IN GAME` | Đối phương đang trong trận đấu |

Trạng thái sau khi thành công: `INVITING`.

Trạng thái của người nhận vẫn là `AUTHENTICATED`.

Điều này cho phép người nhận tiếp tục nhận lời mời từ các client khác.

#### 6. ACCEPT

Request:

```text
ACCEPT <challenge_id>
```

| Response | Ý nghĩa |
|---|---|
| `100 OK` | Chấp nhận lời mời thành công |
| `216 UNKNOWN CHALLENGE` | Lời mời không tồn tại hoặc không còn hiệu lực |
| `223 NOT CHALLENGE RECEIVER` | Client không phải người nhận lời mời |

Trạng thái sau khi thành công:

- Người nhận: `AUTHENTICATED` → `INGAME`.
- Người gửi: `INVITING` → `INGAME`.

Server đồng thời hủy tất cả lời mời đang chờ khác liên quan đến hai người chơi.

Không nhất thiết phải bổ sung `PLAYER OFFLINE` hay `PLAYER IN GAME` cho lệnh này nếu server luôn tự động hủy các lời mời không còn hợp lệ khi người chơi thay đổi trạng thái hoặc ngắt kết nối.

#### 7. DENY

Request:

```text
DENY <challenge_id>
```

| Response | Ý nghĩa |
|---|---|
| `100 OK` | Từ chối lời mời thành công |
| `216 UNKNOWN CHALLENGE` | Lời mời không tồn tại hoặc không còn hiệu lực |
| `223 NOT CHALLENGE RECEIVER` | Client không phải người nhận lời mời |

Trạng thái sau khi thành công:

- Người nhận: giữ nguyên `AUTHENTICATED`.
- Người gửi: `INVITING` → `AUTHENTICATED`.

---

### C. Trạng thái INVITING

Đã gửi một lời mời và đang chờ phản hồi. Chỉ được sử dụng lệnh `CANCEL`.

Nếu gọi lệnh thuộc nhóm này ở trạng thái khác:

| Trạng thái hiện tại | Response |
|---|---|
| CONNECTED | `209 NOT AUTHENTICATED` |
| AUTHENTICATED | `218 NOT INVITING` |
| INGAME | `210 ALREADY IN GAME` |

#### 8. CANCEL

Request:

```text
CANCEL <challenge_id>
```

| Response | Ý nghĩa |
|---|---|
| `100 OK` | Hủy lời mời thành công |
| `216 UNKNOWN CHALLENGE` | Lời mời không tồn tại hoặc không còn hiệu lực |
| `222 NOT CHALLENGE SENDER` | Client không phải người gửi lời mời |

Trạng thái sau khi thành công: `AUTHENTICATED`.

**Một điểm có thể đơn giản hóa:** Vì mỗi người chơi chỉ được gửi một lời mời tại một thời điểm, lệnh `CANCEL` thực tế không nhất thiết cần tham số `challenge_id`. Server có thể tự xác định lời mời mà client đang gửi.

Tuy nhiên, giữ `CANCEL <challenge_id>` sẽ giúp giao thức nhất quán với `ACCEPT` và `DENY`, đồng thời tránh thao tác nhầm lời mời.

---

### D. Trạng thái INGAME

Đang tham gia trận đấu.

Nếu gọi lệnh thuộc nhóm này ở trạng thái khác:

| Trạng thái hiện tại | Response |
|---|---|
| CONNECTED | `209 NOT AUTHENTICATED` |
| AUTHENTICATED | `219 NOT IN GAME` |
| INVITING | `214 ALREADY INVITING` |

#### 9. MOVE

Request:

```text
MOVE <row> <column>
```

| Response | Ý nghĩa |
|---|---|
| `100 OK` | Nước đi thành công |
| `220 NOT IN TURN` | Chưa đến lượt |
| `221 INVALID MOVE` | Nước đi không hợp lệ |

Các trường hợp `INVALID MOVE` bao gồm tọa độ nằm ngoài bàn cờ hoặc ô cờ đã được đánh.

Nếu tham số không phải số nguyên hoặc thiếu tham số, trả về `203 SYNTAX ERROR`.

Trạng thái sau khi thành công:

- `INGAME`: nếu trận đấu chưa kết thúc.
- `AUTHENTICATED`: nếu nước đi khiến trận đấu kết thúc.

#### 10. SURRENDER

Request:

```text
SURRENDER
```

| Response | Ý nghĩa |
|---|---|
| `100 OK` | Xin đầu hàng thành công |

Server xử lý người xin đầu hàng thua cuộc, cập nhật điểm số, kết quả và log trận đấu.

Trạng thái sau khi thành công: cả hai người chơi chuyển sang `AUTHENTICATED`.

---

## Thứ tự ưu tiên kiểm tra lỗi

Một yêu cầu có thể vi phạm nhiều điều kiện đồng thời. Nên thống nhất thứ tự kiểm tra để response của server có tính nhất quán.

```mermaid
flowchart TD
    A["1. Kiểm tra lệnh có tồn tại<br/>204 UNKNOWN COMMAND"] --> B["2. Kiểm tra cú pháp và tham số<br/>203 SYNTAX ERROR"]
    B --> C["3. Kiểm tra trạng thái client<br/>206, 209, 210, 214, 218, 219"]
    C --> D["4. Kiểm tra điều kiện nghiệp vụ<br/>Mã lỗi riêng của từng lệnh"]
    D --> E["5. Thực hiện và cập nhật dữ liệu<br/>100 OK hoặc 999 UNKNOWN ERROR"]
```
