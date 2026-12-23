# Bug sẽ sửa sau

Danh sách lỗi đã biết, chưa sửa. Khi sửa xong một mục thì xoá khỏi file này và ghi vào CHANGELOG.md.

## Parser: chỉ báo một lỗi cú pháp
- Parser dừng ở lỗi đầu tiên, không khôi phục để báo nhiều lỗi một lần (multi-error recovery).
  Phụ thuộc phase 7 (bỏ setjmp).

## Đã sửa (xem CHANGELOG.md)
Traceback gộp frame lặp và cắt dòng dài, NameError rút gọn identifier dài, thông báo "cannot read" theo errno,
thư mục báo lỗi, NUL byte báo lỗi, byte điều khiển được escape, cờ lạ báo lỗi, `-c`, exit code phân loại, gợi ý "Perhaps you forgot a comma?", `def f(:)` báo "expected a name".
