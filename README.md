# Hệ Thống Giám Sát Nhiệt Độ Môi Trường Sử Dụng Mạng Cảm Biến Không Dây Zigbee (ESP32-C6)

Dự án triển khai mạng cảm biến không dây (WSN) chuẩn IEEE 802.15.4 / Zigbee trên vi điều khiển **ESP32-C6** (nền tảng **ESP-IDF v6.1.1** và thư viện `esp-zigbee-lib`), phục vụ giám sát nhiệt độ môi trường phòng thí nghiệm và kho hóa chất theo kiến trúc lai **Star – Tree (Multi-hop)**.

---

## 1. Kiến trúc mạng & Phân vai nút (Node Topology)

Hệ thống vận hành trên **Kênh Zigbee 25 (2475 MHz)**, sử dụng Custom Cluster **`0xFC01`** (Endpoint `1`) với quy hoạch 4 nút thiết bị:

| Node ID | Tên định danh | Vai trò Zigbee | Kiến trúc truyền | Vị trí & Chức năng | Trạng thái triển khai |
| :--- | :--- | :--- | :--- | :--- | :--- |
| **`0` (`0x0000`)** | **Gateway** | Coordinator | Nhận trực tiếp 1-hop & 2-hop | Trung tâm điều phối mạng, nhận bản tin từ các nút và xuất dữ liệu qua UART/USB | Đã hoàn thiện (`gateway_coordinator`) |
| **`1`** | **Node N1** | End Device (Sleepy) | 2-hop (chuyển tiếp qua N3) | Giám sát tủ mát kho hóa chất | Đang phát triển |
| **`2`** | **Node N2** | End Device (Sleepy) | 2-hop (chuyển tiếp qua N3) | Giám sát kho nhiệt độ phòng | Đang phát triển |
| **`3`** | **Node N3** | Router (Always-on) | 1-hop trực tiếp về Gateway | Trạm chuyển tiếp (Relay) & đo nhiệt độ phòng thí nghiệm chính (hiện dùng DHT11 qua GPIO 4) | Đã hoàn thiện (`node_relay_n3`) |
| **`4`** | **Node N4** | End Device (Sleepy) | 1-hop trực tiếp về Gateway | Giám sát nhiệt độ phòng thiết bị | Đang phát triển |

---

## 2. Cấu trúc thư mục dự án

```text
wsn_zigbee_c9/
├── .gitignore
├── README.md
└── firmware/
    ├── common/
    │   └── wsn_protocol.h              # Định nghĩa tham số mạng Zigbee và khung bản tin 12-byte
    ├── gateway_coordinator/            # Firmware cho nút trung tâm Gateway (Zigbee Coordinator)
    │   ├── CMakeLists.txt
    │   ├── partitions.csv
    │   ├── sdkconfig.defaults
    │   └── main/
    │       ├── CMakeLists.txt
    │       ├── idf_component.yml
    │       └── main.c
    └── node_relay_n3/                  # Firmware cho nút chuyển tiếp N3 (Zigbee Router + DHT11)
        ├── CMakeLists.txt
        ├── partitions.csv
        ├── sdkconfig.defaults
        └── main/
            ├── CMakeLists.txt
            ├── idf_component.yml
            └── main.c
