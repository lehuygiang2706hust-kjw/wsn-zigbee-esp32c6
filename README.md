# WSN Zigbee ESP32-C6 – Mạng cảm biến nhiệt độ

Mạng cảm biến không dây dùng **Zigbee (2.4 GHz, kênh 25)** trên **ESP32-C6**, giám sát nhiệt độ ở nhiều phòng trong phòng thí nghiệm. Các nút cảm biến gửi gói tin 12 byte về **Gateway**, Gateway in ra UART dưới dạng JSON, và một **dashboard Python (Flask + SQLite)** đọc dữ liệu đó để hiển thị và lưu log.

> Trạng thái: đang phát triển. Xem mục [Trạng thái và việc còn lại](#trạng-thái-và-việc-còn-lại).

## 1. Kiến trúc mạng

```mermaid
graph TD
    GW["Gateway (Coordinator)<br/>UART JSON -> Dashboard"]
    N3["N3 – Router/Relay<br/>Phòng thí nghiệm chính"]
    N4["N4 – End Device<br/>Phòng thiết bị"]
    N1["N1 – End Device<br/>Tủ mát kho hóa chất"]
    N2["N2 – End Device<br/>Kho hóa chất"]
    N3 -->|1 hop| GW
    N4 -->|1 hop| GW
    N1 -->|2 hop qua N3| N3
    N2 -->|2 hop qua N3| N3
```

| Nút | `node_id` | Vai trò Zigbee | Vị trí | Số hop tới Gateway |
|-----|-----------|----------------|--------|--------------------|
| Gateway | – | Coordinator | – | – |
| N1 | 1 | End Device | Tủ mát kho hóa chất | 2 (qua N3) |
| N2 | 2 | End Device | Kho hóa chất | 2 (qua N3) |
| N3 | 3 | Router (relay) | Phòng thí nghiệm chính | 1 |
| N4 | 4 | End Device | Phòng thiết bị | 1 |

Zigbee tự chọn nút cha theo cường độ tín hiệu, nên số hop phụ thuộc **cách đặt vị trí** các bo. Muốn N1 và N2 đi qua N3, đặt chúng xa Gateway và gần N3.

## 2. Thông số giao thức

| Thông số | Giá trị |
|----------|---------|
| Kênh Zigbee | 25 |
| Custom cluster | `0xFC01` |
| Endpoint | 1 |
| Địa chỉ ngắn của Gateway | `0x0000` |
| Kích thước gói ứng dụng | 12 byte (`wsn_pkt_t`, không padding) |

Định nghĩa nằm ở `firmware/common/wsn_protocol.h`:

| Byte | Trường | Kiểu | Ý nghĩa |
|------|--------|------|---------|
| 0 | `node_id` | `uint8_t` | 1..4 (N1..N4) |
| 1–2 | `seq` | `uint16_t` | Số thứ tự gói, tăng mỗi lần gửi |
| 3–6 | `ts` | `uint32_t` | Uptime của nút (ms) |
| 7–8 | `temp_c_x100` | `int16_t` | Nhiệt độ × 100 (độ phân giải 0,01 °C) |
| 9–10 | `vbat_mv` | `uint16_t` | Điện áp pin (mV) |
| 11 | `flags` | `uint8_t` | bit 0: lỗi cảm biến, bit 1: pin yếu |

`flags` bit 0 bằng 1 nghĩa là nhiệt độ trong gói **không đáng tin**. Dashboard cần bỏ qua hoặc đánh dấu những gói này.

## 3. Cấu trúc thư mục

```
.
├── firmware/
│   ├── common/                 # wsn_protocol.h dùng chung
│   ├── components/
│   │   └── wsn_end_device/     # code dùng chung của các End Device
│   ├── gateway_coordinator/    # Gateway: Coordinator + xuất JSON qua UART
│   ├── node_relay_n3/          # N3: Router, relay gói của N1/N2
│   └── node_n1/                # N1: End Device
├── software/
│   └── dashboard_c9/           # server.py (Flask + SQLite), log_gateway.py
└── hardware_and_logs/          # sơ đồ, log CSV các bài test
```

Mỗi project trong `firmware/` có `sdkconfig` riêng. Thư mục `build/` và `managed_components/` do ESP-IDF sinh ra, không commit.

## 4. Yêu cầu

- **Phần cứng:** bo ESP32-C6 (một bo cho mỗi nút và một cho Gateway), cảm biến nhiệt độ DHT11 (kế hoạch chuyển sang DS18B20), cáp USB-C có truyền dữ liệu.
- **ESP-IDF v5.4.5** (cài bằng extension Espressif IDF trong VS Code hoặc EIM).
- **Python 3** cho dashboard.

## 5. Build và nạp firmware

Mở terminal ESP-IDF (dòng lệnh có `(venv)`), sau đó với từng project:

```powershell
$env:IDF_TARGET = "esp32c6"
$env:PYTHONUTF8 = "1"
cd firmware\<project>        # gateway_coordinator, node_relay_n3 hoặc node_n1
idf.py build
idf.py -p COMxx -b 115200 flash monitor
```

Lưu ý:

- Thay `COMxx` bằng cổng COM của bo. Số cổng **do Windows cấp và có thể đổi** mỗi lần cắm. Cắm từng bo khi nạp và dán nhãn lên bo để khỏi nhầm.
- Mỗi bo có hai cổng USB-C. Dùng cổng nối chip CH343 (UART).
- Thoát Monitor bằng `Ctrl + ]`. Một cổng COM chỉ một chương trình dùng được tại một thời điểm.
- Nạp Gateway và các nút từ **cùng một phiên bản code** để định dạng gói tin khớp nhau.

### Thứ tự bật mạng

1. Bật Gateway và đợi dòng báo tạo mạng thành công (PAN ID, kênh 25).
2. Bật N3.
3. Bật N1/N2 trong khoảng 3 phút sau khi N3 vào mạng, vì N3 chỉ mở cho thiết bị mới tham gia trong 180 giây. Nếu nút báo chưa thấy mạng, reset N3 rồi reset nút đó.

## 6. Dashboard

Dashboard nằm ở `software/dashboard_c9`.

### Cài đặt

```powershell
cd software\dashboard_c9
python -m venv .venv
.\.venv\Scripts\Activate.ps1
pip install flask pyserial
```

Nếu PowerShell chặn script, chạy `Set-ExecutionPolicy -Scope CurrentUser RemoteSigned` hoặc gọi trực tiếp `.\.venv\Scripts\python.exe`.

### Chạy

Đóng mọi Monitor đang giữ cổng COM của Gateway, rồi:

```powershell
python server.py --port COMxx
```

Mở trình duyệt vào **http://127.0.0.1:5000**. Bảng hiển thị từng nút với nhiệt độ, `seq`, pin, trạng thái cảm biến và **ONLINE/OFFLINE** (nút im lặng quá 30 giây thì báo OFFLINE).

Dữ liệu được lưu vào `wsn.db` (SQLite) và `hardware_and_logs/log_server.csv`.

### Xem từ máy khác trong cùng mạng

Mặc định server chỉ nghe ở `127.0.0.1`. Đổi `host="127.0.0.1"` thành `host="0.0.0.0"` ở dòng cuối `server.py`, cho phép Python qua tường lửa Windows (mạng Private), rồi vào `http://<IP máy chạy server>:5000`. Trang chưa có mật khẩu, chỉ nên dùng trong mạng tin cậy.

### API

| Đường dẫn | Mô tả |
|-----------|-------|
| `GET /api/latest` | Bản ghi mới nhất của từng nút kèm trạng thái online |
| `GET /api/history?node=3&limit=100` | Lịch sử một nút |

### Chỉ ghi log CSV

`log_gateway.py` ghi các gói nhận được ra CSV mà không chạy web, tiện cho các bài đo:

```powershell
python log_gateway.py --port COMxx --out ..\..\hardware_and_logs\log_T2_1hop.csv
```

## 7. Định dạng JSON của Gateway

Gateway in mỗi gói nhận được thành một dòng JSON trên UART (115200 baud). Ví dụ (giá trị minh họa):

```json
{"type":"telemetry","node_id":3,"seq":26,"ts":224270,"temp":29.3,"sensor_ok":true,"vbat":3300,"flags":0,"src_addr":"0x48EF","dup":0}
```

Khi cảm biến lỗi, `temp` là `null`, `sensor_ok` là `false` và có thêm `sensor_error_code`, `sensor_error`. Các dòng log khác của ESP-IDF cũng nằm trên cùng cổng, nên bộ đọc chỉ lấy những dòng chứa JSON.

## 8. Kiểm thử

| Mã | Nội dung | Ghi chú |
|----|----------|---------|
| T2 | Truyền 1-hop: Gateway nhận gói của N3 (và N4), kênh 25, chu kỳ 5 s, từ 100 gói trở lên | Báo cáo số gói gửi/nhận, PDR ≥ 95%, RTT < 500 ms, RSSI/LQI. File log: `hardware_and_logs/log_T2_1hop.csv` |

PDR chính thức cần số gói **gửi** từ phía nút. Phần tóm tắt của `log_gateway.py` chỉ ước tính từ dải `seq` và giả định nút không bị reset giữa chừng.

## 9. Trạng thái và việc còn lại

Cập nhật mục này theo tiến độ thực tế của nhóm.

- [x] Gateway tạo mạng Zigbee kênh 25 và nhận gói qua cluster `0xFC01`.
- [x] N3 gia nhập mạng và gửi gói về Gateway (1-hop).
- [x] Dashboard: đọc UART, lưu SQLite/CSV, web hiển thị, cảnh báo OFFLINE.
- [ ] N4 (End Device, 1-hop) chưa được dựng.
- [ ] Kiểm tra N1/N2 đi 2-hop qua N3.
- [ ] APP_ACK và đo RTT.
- [ ] RSSI/LQI và số hop trong JSON.
- [ ] Biểu đồ nhiệt độ và tính PDR trên dashboard.
- [ ] Deep sleep và đo điện áp pin cho End Device.
- [ ] Chuyển cảm biến sang DS18B20.

Vấn đề đã biết: cảm biến DHT11 hay đọc lỗi (`TIMING`, `NO_RESPONSE`) khi dây lỏng hoặc thiếu điện trở kéo lên 4,7–10 kΩ giữa DATA và VCC. Chu kỳ gửi thực tế của N3 từng đo được khoảng 8 giây thay vì 5 giây khi cảm biến lỗi, cần kiểm tra lại trước khi đo T2.

## 10. Thành viên
|Lê Huy Giang|
|Lê Nguyễn Ngọc Nhi|
|Vũ Quang Minh|

