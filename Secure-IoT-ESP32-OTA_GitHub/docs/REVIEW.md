# Tài liệu hệ thống

## Các chức năng chính

- Xác thực thiết bị bằng chứng chỉ X.509 và mTLS.
- Phân quyền truy cập MQTT bằng ACL.
- Cập nhật firmware OTA và xác minh chữ ký số ECDSA.
- Chống hạ cấp firmware và chống phát lại lệnh điều khiển.
- Giám sát dữ liệu cảm biến và điều khiển quạt qua Web Dashboard.

## Kết quả thực nghiệm

Kết quả cập nhật firmware từ v0 lên v1 trên Node 2:

| Thông số | Kết quả |
|---|---:|
| Thời gian tải firmware | 10,551 s |
| Tổng thời gian xử lý OTA | 11,240 s |
| Thời gian kết nối MQTT sau khởi động lại | 4,437 s |
| Free Heap sau khi tải firmware | 214.548 byte |
| Min Free Heap trong phiên OTA | 160.148 byte |
| Free Heap sau khi kết nối MQTT | 180.460 byte |

Nội dung thiết kế và kết quả kiểm thử chi tiết được trình bày trong báo cáo đồ án tốt nghiệp.
