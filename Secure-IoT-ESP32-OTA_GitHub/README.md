# Hệ thống IoT an toàn hỗ trợ xác thực thiết bị và cập nhật firmware OTA bảo mật

Mã nguồn đồ án tốt nghiệp – ESP32, MQTT/mTLS và cập nhật firmware có xác minh chữ ký số.

## Kiến trúc và chức năng

- **Node 1:** ESP32 + DHT22, gửi nhiệt độ/độ ẩm qua MQTT; LED trạng thái ở firmware v1.
- **Node 2:** ESP32 + relay/quạt DC, nhận lệnh điều khiển có chữ ký; LED trạng thái ở firmware v1.
- **Mosquitto:** MQTT qua mTLS (8885), xác thực CN chứng chỉ và phân quyền ACL.
- **Python OTA Manager:** ký firmware ECDSA/SHA-256, phục vụ firmware qua HTTPS/mTLS (8443), kiểm tra FWTAG khi tải lên, quản lý lệnh OTA và điều khiển quạt.
- **Web Dashboard:** giám sát, điều khiển thủ công/tự động, quản lý firmware và nhật ký; chạy tại localhost:5000, có đăng nhập.
- **Firmware:** kiểm tra chữ ký ràng buộc nội dung, ID và phiên bản; chống hạ cấp bằng NVS/FW_VERSION; Node 2 kiểm tra chữ ký, thời gian và chống phát lại lệnh quạt.

```mermaid
flowchart LR
  N1[ESP32 Node 1 - DHT22] <-->|MQTT mTLS| M[Mosquitto]
  N2[ESP32 Node 2 - Relay / Fan] <-->|MQTT mTLS| M
  S[Python OTA Manager] <-->|MQTT mTLS| M
  N1 -->|HTTPS mTLS| S
  N2 -->|HTTPS mTLS| S
  W[Web Dashboard localhost] <--> S
```

## Cấu trúc mã nguồn

| Thư mục | Nội dung |
|---|---|
| `firmware/node1fw0`, `firmware/node1fw1` | Firmware Node 1 phiên bản 0 và 1 |
| `firmware/node2fw0`, `firmware/node2fw1` | Firmware Node 2 phiên bản 0 và 1 |
| `server/` | OTA Manager, Dashboard, thư viện Python |
| `mosquitto/` | Cấu hình broker và ACL |
| `docs/` | Hướng dẫn đối chiếu mã nguồn và minh chứng |

## Chuẩn bị môi trường

- Arduino IDE, Arduino-ESP32 core, PubSubClient, DHT sensor library (và thư viện phụ thuộc của DHT); chọn board và partition scheme hỗ trợ OTA phù hợp với ESP32 thực tế.
- Python 3, Flask, Paho MQTT 2.x; Mosquitto; OpenSSL. Các đường dẫn mặc định của server và broker theo môi trường Windows của đồ án.
- Hai thiết bị cùng mạng với máy chủ; IP `192.0.2.10` trong bản chia sẻ là địa chỉ minh họa, phải thay bằng IP thật của máy chủ.

## Cấu hình và chạy

1. Chuẩn bị CA riêng và chứng chỉ TLS: server có SAN khớp IP/tên truy cập, chứng chỉ client có CN lần lượt `esp32-node-01`, `esp32-node-02`, `ota-manager`. CA phải được tin cậy bởi các bên. Tạo hai cặp khóa ký ECDSA P-256 riêng cho OTA và lệnh quạt; không dùng chung khóa ký với TLS.
2. Đặt chứng chỉ và khóa server/manager theo đường dẫn trong `server/ota_manager.py` và `mosquitto/mosquitto.conf`. Cấu hình mặc định sử dụng `C:/mosquitto/`, sao chép ACL vào đường dẫn khai báo. Điều chỉnh đường dẫn OpenSSL nếu cần. Không đưa bất kỳ khóa riêng nào lên repository.
3. Trong từng thư mục sketch, sao chép `secrets.example.h` thành `secrets.h` (Node 1) hoặc `secrets_node2.example.h` thành `secrets_node2.h` (Node 2). Điền Wi-Fi, CA, chứng chỉ và khóa riêng đúng node, khóa công khai ký OTA; Node 2 cần thêm khóa công khai ký lệnh quạt. Thay `MQTT_HOST` bằng IP máy chủ ở từng sketch. Biên dịch và nạp firmware v0 của từng node; xuất file `.bin` ứng dụng v1 để cập nhật OTA.
4. Khởi động Mosquitto với cấu hình đã chuẩn bị, ví dụ `mosquitto -c C:/mosquitto/mosquitto.conf -v`.
5. Từ PowerShell, trong thư mục `server/`, chạy:

```powershell
python -m pip install -r requirements.txt
$env:IOT_HOST_IP = "IP_MAY_CHU_THUC_TE"
$env:DASH_USER = "admin"
$env:DASH_PASS = Read-Host "Nhap mat khau dashboard"
python ota_manager.py
```

6. Mở http://127.0.0.1:5000 trên máy chủ, đăng nhập, kiểm tra dữ liệu hai node. Tải đúng file firmware ứng dụng `.bin` và chọn đúng node/phiên bản; thực hiện OTA và theo dõi Serial Monitor/Dashboard. Không sử dụng file `.bin` gộp toàn bộ flash.

API thử nghiệm `/api/update-presigned` mặc định tắt. Chỉ bật bằng `ENABLE_TEST_API=1` trong môi trường kiểm thử kiểm soát; tắt lại khi kết thúc.

## Phạm vi và lưu ý

Đây là mô hình thực nghiệm hai nút. Không cung cấp khóa thật, mật khẩu, file firmware đã biên dịch có nhúng khóa hoặc lịch sử vận hành cá nhân. Các file `.example.h` chỉ là mẫu và không thể kết nối trước khi cấp phát thông tin xác thực hợp lệ. Bản chia sẻ thay thông tin cấu hình riêng bằng giá trị mẫu/biến môi trường, giữ logic thực nghiệm. Chưa xác nhận chạy lại toàn hệ thống sau khi đóng gói. Xem `docs/REVIEW.md` để đối chiếu mã nguồn.
