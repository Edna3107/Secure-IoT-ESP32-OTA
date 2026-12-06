# Hướng dẫn xem mã nguồn và minh chứng

- Xác thực và ACL: `mosquitto/mosquitto.conf`, `mosquitto/acl.txt`, cấu hình WiFiClientSecure trong từng sketch.
- OTA: hàm `runOta()` trong các sketch; hàm `sign()`, xử lý `/api/upload`, `/api/update`, `FwHandler` trong `server/ota_manager.py`.
- Chống hạ cấp: `FW_VERSION`, `maxver`, Preferences/NVS trong các sketch.
- Điều khiển quạt và chống phát lại: `firmware/node2fw0/node2fw0.ino`, `firmware/node2fw1/node2fw1.ino`; `make_fan_payload()` và `auto_loop()` phía server.
- Giao diện và đăng nhập: `server/dashboard.html`, các tuyến Flask trong `server/ota_manager.py`.
- Đánh giá tài nguyên: `logMem()` và các log thời gian OTA trong firmware.

## Kết quả đo mẫu (Node 2, v0 → v1)

Theo log Serial Monitor được cung cấp: thời gian tải 10.551 ms, tổng xử lý OTA 11.240 ms, kết nối lại MQTT tại 4.437 ms tính từ khi khởi động lại. Free Heap sau tải firmware 214.548 byte; Min Free Heap 160.148 byte; sau kết nối MQTT/mTLS Free Heap 180.460 byte. Đây là một lượt OTA thành công có log đầy đủ, không phải thống kê nhiều lượt.

Có thể bổ sung ảnh sơ đồ mạch, ảnh mô hình và log kiểm thử đã che thông tin nhạy cảm vào thư mục này. Các PDF và báo cáo gốc chưa được đưa vào gói chia sẻ vì chưa rà soát thông tin cá nhân và bí mật trong ảnh/log.
