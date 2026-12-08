# Changelog

## 2026-11-20

### Điều khiển và báo cáo bình nóng/lạnh

- Bổ sung phản hồi về trạng thái bầu nóng/bầu lạnh.

### Lượng nước và chu kỳ xả

- Thêm mức sàn lượng nước tiêu thụ, lưu cùng trạng thái chu kỳ xả trong flash và dùng mức này làm giá trị tối thiểu khi tính lượng nước tiêu thụ.
- Cập nhật mức sàn sau khi cấu hình PID lõi lọc được áp dụng;

### Khởi động và factory reset

- Bỏ qua kiểm tra mất giao tiếp UART với mainboard trong 15 chu kỳ đầu để tránh kiểm tra quá sớm khi khởi động.
- Thêm xử lý event factory reset để khởi động lại chip; thêm delay 1 giây trước khi tăng boot count và giảm thời gian nhận diện thao tác reset boot liên tiếp từ 90 xuống 60 giây.
