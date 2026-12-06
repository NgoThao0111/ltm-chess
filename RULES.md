# Bảng tổng hợp sử dụng mutex – ClientSession

| Thuộc tính | Thread chính đọc | Thread chính viết | Thread khác đọc | Thread khác viết |
|---|---|---|---|---|
| `client_socket` | Không cần | Cần | Cần | Không có quyền |
| `array_index` | Không cần | Không cần | Không có quyền | Không có quyền |
| `state` | Cần | Cần | Cần | Cần |
| `username` | Không cần | Cần | Cần | Không có quyền |
| `score` | Cần | Cần | Cần | Cần |

