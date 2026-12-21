# Bug sẽ sửa sau

Danh sách lỗi đã biết, chưa sửa. Khi sửa xong một mục thì xoá khỏi file này và ghi vào CHANGELOG.md.

## 1. Thông báo lỗi
- `NameError` in nguyên identifier dài, không rút gọn.
- `SyntaxError: invalid syntax` quá chung chung, không nói rõ thiếu/thừa token nào.
- Chỉ báo 1 lỗi cú pháp rồi dừng, không báo nhiều lỗi một lần.

## 2. CLI flag và thông báo "cannot read"
- Một thông báo "cannot read" dùng chung cho mọi trường hợp (không tồn tại, không có quyền, là thư mục...).
- File rỗng hoặc đường dẫn là thư mục chạy xong im lặng, báo thành công.

## 3. Thành công im lặng với input rác
- Input rác, rỗng hoặc chỉ có khoảng trắng vẫn chạy "thành công" mà không cảnh báo.

## 4. Parser edge case
- Byte null (`\0`) trong source bị nuốt thay vì báo lỗi.
- Parser chưa khôi phục sau lỗi (multi-error recovery), liên quan hạng mục 1 và phase 7 (bỏ setjmp).

## 5. Còn lại
- Exit code không nhất quán giữa các loại lỗi (cú pháp, runtime, I/O, đối số CLI).

## Bổ sung sau khi rà source (chưa sửa)

Các lỗi dưới đây có cách tái hiện cụ thể; số hạng mục ở trên vẫn đúng.

### A. Log lỗi quá dài (nhóm 1)
- `RecursionError`: traceback in đủ ~1000 frame, khoảng 49 KB và 2000 dòng, mỗi frame lặp lại y hệt hai dòng.
  Tái hiện: `def f(n): return f(n+1)` rồi `f(0)`. CPython gộp thành `[Previous line repeated 996 more times]`.
- Dòng source dài (identifier hoặc chuỗi vài nghìn ký tự) được in nguyên văn trong traceback, không cắt.
  Tái hiện: `print(` + 3000 ký tự `a` + `)`, hoặc `raise ValueError('x' * 20000 viết thẳng trong source)`.
- Chuỗi exception chain (`from e`) lồng sâu in toàn bộ từng cấp, không giới hạn.
- Cần: gộp frame lặp, cắt dòng source dài (kèm `...`), có giới hạn tổng độ dài traceback.

### B. Vị trí lỗi cú pháp sai hoặc gây hiểu nhầm (nhóm 1 và 4)
- Ngoặc không đóng: `x = [1,2,3` ở dòng 1, dòng sau là `print(1)` thì lỗi báo ở dòng 2 `invalid syntax`.
  CPython báo `'[' was never closed` tại dòng 1.
- `print("a"` rồi `print("b")` báo lỗi ở dòng 2, tương tự.
- `def f(:` chỉ báo `invalid syntax`, không nói thiếu tên tham số.
- Dòng trỏ lỗi có thụt lề thừa (caret lệch khi dòng có tab hoặc ký tự rộng).

### C. CLI (nhóm 2)
- Có `-h`, `-v`/`-V`/`--version` và `--dump-ast`; không có `-c` và `--help`, flag lạ khác (kể cả `--nope`) bị coi là tên file hoặc báo lỗi chung.
- Đường dẫn là thư mục chạy xong, exit code 0, không báo gì.
- File rỗng hoặc chỉ có khoảng trắng chạy xong exit 0 (đúng như CPython, nhưng thư mục thì sai).
- Không phân biệt "không tồn tại", "không có quyền", "là thư mục" trong thông báo.

### D. Input nhị phân và byte lạ (nhóm 3 và 4)
- File nhị phân ngẫu nhiên: báo `invalid UTF-8 byte sequence` nhưng in nguyên byte rác ra terminal
  (có thể chứa mã điều khiển terminal). Cần escape ký tự không in được trước khi in.
- Byte NUL giữa dòng (`print(1)\0print(2)`) bị bỏ qua, chạy tiếp thành công và chỉ in `1`.

### E. Exit code (nhóm 5)
- Mọi lỗi (cú pháp, runtime, không đọc được file) đều exit 1; thiếu mã riêng cho lỗi cú pháp, lỗi CLI (2) và
  KeyboardInterrupt/`SystemExit` code khác 0 cần kiểm tra lại.
- Thư mục: exit 0 (xem mục C).
