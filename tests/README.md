# Security test helpers (reconstructed)

Các script trong thư mục này được dựng lại dựa trên firmware ESP32, cấu hình ACL, mã nguồn OTA Manager và mô tả kiểm thử trong báo cáo. Đây KHÔNG phải bản sao các script gốc đã dùng để tạo số liệu/hình ảnh thực nghiệm. Chưa chạy lại trên phần cứng; không dùng chúng làm bằng chứng kết quả đã kiểm chứng. Nếu còn script gốc, ưu tiên sử dụng bản gốc đã loại bỏ bí mật. Các trường hợp kiểm thử được mô tả trong báo cáo vẫn cần đối chiếu với log gốc.

## Chuẩn bị

- Chỉ chạy trên mô hình thử nghiệm thuộc quyền quản lý của người thực hiện.
- Python 3, OpenSSL (trong PATH), `python -m pip install -r requirements.txt`.
- Dùng đường dẫn chứng chỉ CA, chứng chỉ client và khóa riêng trên máy cục bộ. Không đưa khóa riêng, mật khẩu, firmware chứa khóa hoặc thông tin xác thực lên GitHub.
- Đồng bộ thời gian ESP32 và máy tính. Tắt chế độ điều khiển tự động trong bài thử replay; bảo đảm quạt và tải ở trạng thái an toàn.
- Chạy từng script với `--help` để xem tham số. Các tham số `--host`, `--ca`, `--cert`, `--key` không có giá trị mặc định bí mật. `--cert` và `--key` cần tương ứng với CN phù hợp ACL.

## Các công cụ

| File | Mục đích | Giới hạn |
|---|---|---|
| `test_ota.py` | Gửi lệnh OTA qua MQTT: chữ ký giả, chữ ký hợp lệ (gồm hạ cấp/trùng phiên bản), sai thiết bị, sai phiên bản, firmware bị sửa sau ký | Sử dụng MQTT trực tiếp, không tái tạo nguyên trạng API thử nghiệm gốc. Không tự sửa tệp trên server. Với bài sửa firmware cần phục vụ bản sao bị sửa trong môi trường riêng rồi khôi phục cấu hình. |
| `test_replay.py` | Gửi lại cùng bản tin điều khiển trong cửa sổ 60 giây, sau reboot, hoặc quá hạn | Quan sát log Serial để xác định lệnh gốc được chấp nhận và lý do từ chối lệnh phát lại. |
| `test_acl.py` | Kiểm tra Subscribe và nhận bản tin trên topic đúng/sai thiết bị bằng MQTT 5.0 | Dùng chứng chỉ Node 2 cho subscriber, chứng chỉ ota-manager cho publisher; không kiểm thử Publish bị từ chối. |
| `test_https.py` | HEAD với các chứng chỉ client khác nhau; máy chủ HTTPS thử nghiệm luôn trả 403 | Chạy chế độ serve với chứng chỉ tin cậy hoặc tự ký, sau đó gửi lệnh OTA thử nghiệm từ hệ thống đến đúng URL thử nghiệm. Không tự phát lệnh OTA. |

Không có kết quả PASS giả lập. Các script chỉ hỗ trợ tạo tình huống/ghi nhận thông tin; kết luận phải dựa trên log thực tế của Broker, ESP32 và máy chủ.
