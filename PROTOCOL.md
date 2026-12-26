# Đặc tả giao thức cờ caro trực tuyến

## Sơ đồ chuyển trạng thái

```mermaid
stateDiagram-v2
    CONNECTED --> FREE: LOGIN
    FREE --> CONNECTED: LOGOUT
    FREE --> INVITING: CHALLENGE
    INVITING --> FREE: CANCEL / Bị từ chối / Bị hủy
    FREE --> INGAME: ACCEPT
    INVITING --> INGAME: Đối phương chấp nhận
    INGAME --> FREE: SURRENDER / Kết thúc trận

    note right of CONNECTED: Chưa đăng nhập
    note right of FREE: Sẵn sàng
    note left of INVITING: Đang gửi lời mời
    note right of INGAME: Đang chơi
```

## Thứ tự ưu tiên kiểm tra lỗi

Một yêu cầu có thể vi phạm nhiều điều kiện đồng thời. Nên thống nhất thứ tự kiểm tra để response của server có tính nhất quán.

```mermaid
flowchart TD
    A["1. Kiểm tra lệnh có vượt quá độ dài giới hạn không <br/> 227 MESSAGE_TOO_LONG"]
    A --> B["2. Kiểm tra lệnh có tồn tại<br/>204 UNKNOWN_COMMAND"]
    B --> C["3. Kiểm tra cú pháp và tham số<br/>203 SYNTAX_ERROR"]
    C --> D["4. Kiểm tra trạng thái client<br/>206, 209, 210, 214, 218, 219"]
    D --> E["5. Kiểm tra điều kiện nghiệp vụ<br/>Mã lỗi riêng của từng lệnh"]
    E --> F["6. Thực hiện và cập nhật dữ liệu<br/>1xx (Success) hoặc 999 UNKNOWN_ERROR"]
```

## Đặc tả các lệnh và response

### A. Trạng thái CONNECTED

Kết nối với server nhưng chưa đăng nhập.

Nếu gọi lệnh thuộc nhóm này ở trạng thái khác:

| Trạng thái hiện tại | Response |
|---|---|
| FREE | `206 ALREADY_LOGGED_IN` |
| INVITING | `206 ALREADY_LOGGED_IN` |
| INGAME | `206 ALREADY_LOGGED_IN` |

#### 1. REGISTER

Request:

```text
REGISTER <username> <password>
```

| Response | Ý nghĩa |
|---|---|
| `101 REGISTER_SUCCESS` | Đăng ký thành công |
| `200 USERNAME_IN_USE` | Tên đăng nhập đã tồn tại |
| `201 INVALID_USERNAME` | Tên đăng nhập không hợp lệ |
| `202 INVALID_PASSWORD` | Mật khẩu không hợp lệ |

Trạng thái sau khi thành công: `CONNECTED`.

#### 2. LOGIN

Request:

```text
LOGIN <username> <password>
```

| Response | Ý nghĩa |
|---|---|
| `102 LOGIN_SUCCESS <score> <rank>` | Đăng nhập thành công |
| `205 WRONG_USERNAME_OR_PASSWORD` | Tài khoản không tồn tại hoặc mật khẩu sai |
| `207 ACCOUNT_IN_USE` | Tài khoản đã đăng nhập trên socket khác |

Trạng thái sau khi thành công: `FREE`.

---

### B. Trạng thái FREE

Đã đăng nhập, chưa gửi lời mời và chưa tham gia trận đấu.

Nếu gọi lệnh thuộc nhóm này ở trạng thái khác:

| Trạng thái hiện tại | Response |
|---|---|
| CONNECTED | `209 NOT_AUTHENTICATED` |
| INVITING | `214 ALREADY_INVITING` |
| INGAME | `210 ALREADY_IN_GAME` |

#### 3. LOGOUT

Request:

```text
LOGOUT
```

| Response | Ý nghĩa |
|---|---|
| `103 LOGOUT_SUCCESS` | Đăng xuất thành công |

Trạng thái sau khi thành công: `CONNECTED`.

Server đồng thời phải hủy tất cả lời mời đang chờ mà người chơi đã nhận được.

#### 4. LIST

Request:

```text
LIST
```

Success response:

```text
104 LIST_SUCCESS <number_of_players>
<username> <rank> <score>
<username> <rank> <score>
```

Ví dụ:

```text
104 LIST_SUCCESS 3
player1 3 30
player2 5 24
player3 7 18
```

Nếu không có người chơi phù hợp:

```text
104 LIST_SUCCESS 0
```

Vì LIST liệt kê những người chơi **có thể khiêu chiến**, danh sách nên thỏa mãn các điều kiện:

- Đang ở trạng thái `FREE`.
- Không phải chính người gửi yêu cầu.
- Chênh lệch thứ hạng không quá 10 bậc.

Server vẫn phải kiểm tra lại các điều kiện khi nhận `CHALLENGE`, vì danh sách có thể đã lỗi thời.

Trạng thái sau khi thành công: `FREE`.

#### 5. CHALLENGE

Request:

```text
CHALLENGE <username>
```

| Response | Ý nghĩa |
|---|---|
| `105 CHALLENGE_SENT <invite_id>` | Gửi lời mời thành công |
| `208 SELF_CHALLENGE` | Thách đấu chính mình |
| `211 PLAYER_OFFLINE` | Đối phương không online |
| `212 UNKNOWN_USERNAME` | Tài khoản đối phương không tồn tại |
| `213 RANK_INVALID` | Chênh lệch thứ hạng quá 10 bậc |
| `215 PLAYER_NOT_FREE` | Đối phương đang không rảnh |
| `217 SERVER_INVITE_FULL` | Hệ thống không thể tạo thêm lời mời |

Trạng thái sau khi thành công: `INVITING`.
Trạng thái của người nhận vẫn là `FREE`.
Khi client gửi lệnh này, hủy toàn bộ lời mời có người nhận là client và thông báo lại cho người gửi của các lời mời đó
Ưu tiên kiểm tra: Trạng thái đối phương -> Thứ hạng

Điều này cho phép người nhận tiếp tục nhận lời mời từ các client khác.

#### 6. ACCEPT

Request:

```text
ACCEPT <invite_id>
```

| Response | Ý nghĩa |
|---|---|
| `106 ACCEPT_SUCCESS` | Chấp nhận lời mời thành công |
| `216 UNKNOWN_INVITE` | Lời mời không tồn tại hoặc không còn hiệu lực |
| `223 NOT_INVITE_RECEIVER` | Client không phải người nhận lời mời |

Trạng thái sau khi thành công:

- Người nhận: `FREE` → `INGAME`.
- Người gửi: `INVITING` → `INGAME`.

Server đồng thời hủy tất cả lời mời đang chờ khác liên quan đến hai người chơi và thông báo lại cho những người khác liên quan đến các lời mời đó

#### 7. DENY

Request:

```text
DENY <invite_id>
```

| Response | Ý nghĩa |
|---|---|
| `107 DENY_SUCCESS` | Từ chối lời mời thành công |
| `216 UNKNOWN_INVITE` | Lời mời không tồn tại hoặc không còn hiệu lực |
| `223 NOT_INVITE_RECEIVER` | Client không phải người nhận lời mời |

Trạng thái sau khi thành công:

- Người nhận: giữ nguyên `FREE`.
- Người gửi: `INVITING` → `FREE`, server phải thông báo lại cho người gửi lời mời đã bị hủy.

---

### C. Trạng thái INVITING

Đã gửi một lời mời và đang chờ phản hồi. Chỉ được sử dụng lệnh `CANCEL`.

Nếu gọi lệnh thuộc nhóm này ở trạng thái khác:

| Trạng thái hiện tại | Response |
|---|---|
| CONNECTED | `209 NOT_AUTHENTICATED` |
| FREE | `218 NOT_INVITING` |
| INGAME | `210 ALREADY_IN_GAME` |

#### 8. CANCEL

Request:

```text
CANCEL
```

| Response | Ý nghĩa |
|---|---|
| `108 CANCEL_SUCCESS` | Hủy lời mời thành công |
| `222 CANNOT_CANCEL` | Không thể hủy lời mời |

Trạng thái sau khi thành công: `FREE`.

---

### D. Trạng thái INGAME

Đang tham gia trận đấu.

Nếu gọi lệnh thuộc nhóm này ở trạng thái khác:

| Trạng thái hiện tại | Response |
|---|---|
| CONNECTED | `209 NOT_AUTHENTICATED` |
| FREE | `219 NOT_INGAME` |
| INVITING | `219 NOT_INGAME` |

#### 9. MOVE

Request:

```text
MOVE <row> <column>
```

| Response | Ý nghĩa |
|---|---|
| `109 MOVE_SUCCESS` | Nước đi thành công |
| `220 NOT_IN_TURN` | Chưa đến lượt |
| `221 INVALID_MOVE` | Nước đi không hợp lệ |

Các trường hợp `INVALID_MOVE` bao gồm tọa độ nằm ngoài bàn cờ hoặc ô cờ đã được đánh.

Nếu tham số không phải số nguyên hoặc thiếu tham số, trả về `203 SYNTAX_ERROR`.

Trạng thái sau khi thành công:

- `INGAME`: nếu trận đấu chưa kết thúc.
- `FREE`: nếu nước đi khiến trận đấu kết thúc.

#### 10. SURRENDER

Request:

```text
SURRENDER
```

| Response | Ý nghĩa |
|---|---|
| `110 SURRENDER_SUCCESS` | Xin đầu hàng thành công |

Server xử lý người xin đầu hàng thua cuộc, cập nhật điểm số, kết quả và log trận đấu.

Trạng thái sau khi thành công: cả hai người chơi chuyển sang `FREE`.

### Gọi được ở mọi trạng thái
#### 11. QUIT

Request:

```text
QUIT
```

| Response | Ý nghĩa |
|---|---|
| `111 QUIT_SUCCESS` | Thoát thành công |

Server logout tài khoản, xóa các lời mời đang gửi đến, xử lý kết quả trận đấu thành thua cuộc, cập nhật điểm số, kết quả và log trận đấu, chuyển trạng thái đối phương sang `FREE`.

## Thông báo từ server
### Thông báo sự kiện

| Response | Ý nghĩa |
|---|---|
| `301 NEW_INVITE <invite_id> <username>` | Có lời thách đấu gửi đến với id là <invite_id> từ <username> |
| `302 INVITE_CANCELLED <invite_id>` | Lời thách đấu đã bị hệ thống hủy |
| `303 INVITE_DENIED` | Lời thách đấu gửi đi đã bị đối phương từ chối |
| `304 INVITE_ACCEPTED` | Lời thách đấu gửi đi đã được đối phương chấp nhận |
| `305 NEW_MATCH <match_id> <username1> <username2>` | Bắt đầu trận đấu; username1 cầm X đi trước, username2 cầm O; bàn 10×10, tọa độ 0–9 |
| `307 OPPONENT_MOVED <row> <column>` | Đối phương đánh ở ô <row> <column>|
| `309 SERVER_FULL` | Server không thể nhận thêm kết nối|

### Thông báo kết thúc ván kèm log ván cờ

```text
308 MATCH_END <start_time> <end_time> <number_of_moves> <winner> <reason>
<username1> <ip_address1> <score1>
<username2> <ip_address2> <score2>
<move_id> <username> <row> <col>
<move_id> <username> <row> <col>
```

Chú ý giờ tính theo UTC+7

