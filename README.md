# MicMonitor

Ứng dụng nhỏ cho Windows giúp phát tiếng từ micro USB thẳng sang DAC USB, để bạn nghe được giọng mình trong tai nghe với độ trễ thấp nhất mà Windows cho phép, trong khi nhạc và các ứng dụng khác vẫn phát qua DAC như bình thường. Ở chế độ nhạc (music mode), ứng dụng mang luôn cả nhạc qua DAC, nhờ đó DAC chạy được ở chế độ nhanh nhất.

Không cần driver âm thanh ảo, không cần cài đặt. Chỉ là một file `.exe` khoảng 1 MB, dùng hệ thống âm thanh có sẵn của Windows (WASAPI). Có cả bản cho macOS, xem mục "Phiên bản macOS".

> Ứng dụng chưa được chạy thử trên máy Windows thật. Nó được biên dịch chéo trên Linux, còn phần xử lý thời gian đã được kiểm tra bằng mô phỏng (xem mục "Đã kiểm tra như thế nào"). Hãy chuẩn bị tinh thần cần sửa thêm một vòng sau lần chạy thử đầu tiên.

## Cài đặt (Windows)

1. Chép `dist/MicMonitor.exe` vào thư mục bất kỳ, ví dụ `C:\Tools\MicMonitor\`.
2. Nhấp đúp để mở. Windows SmartScreen có thể cảnh báo vì file chưa được ký số: chọn **More info → Run anyway**.
3. Nếu không thấy micro trong danh sách, vào **Settings → Privacy & security → Microphone** và bật "Let desktop apps access your microphone".
4. Trong ứng dụng:
   - **Microphone**: chọn micro USB của bạn.
   - **Play through**: chọn DAC USB của bạn.
   - **Mic channels**: "Mono (mix L+R)" phù hợp với hầu hết micro USB. Chọn "left only" nếu micro của bạn đưa giọng vào kênh 1 và tạp âm vào kênh 2.
   - Bấm **Start monitoring**.
5. Tắt cổng tai nghe 3.5 mm trên micro (hoặc rút tai nghe ra khỏi cổng đó), để không nghe giọng mình hai lần.

## Chế độ nhạc (gần với Loopback nhất)

Bình thường, DAC được dùng chung với nhạc, và bộ đệm dùng chung của Windows trên DAC (thường là 10 ms) là giới hạn độ trễ. Chế độ nhạc giao DAC cho riêng MicMonitor ở chế độ nhanh nhất, còn nhạc được đưa vào qua một thiết bị phát thứ hai mà bạn không nghe trực tiếp. Không cài thêm driver nào.

1. Chọn một thiết bị phát dư mà Windows đang hiển thị là hoạt động, ví dụ "Speakers" tích hợp trên máy (Realtek) hoặc loa của màn hình HDMI.
2. Trong **Windows Settings → System → Sound**, đặt thiết bị dư đó làm **thiết bị phát mặc định (default output)**. Những ứng dụng đang được chỉnh để phát thẳng ra DAC (một số trình nghe nhạc có mục chọn thiết bị riêng) cần chuyển về mặc định hoặc sang thiết bị dư.
3. Trong MicMonitor, bỏ dấu **Call-friendly mode**, đánh dấu **Music mode** và chọn đúng thiết bị dư đó, sau đó đánh dấu **Exclusive DAC** và **Exclusive mic**. Trước khi gọi Meet hay Zoom, bật lại **Call-friendly mode**.
4. Tắt hoặc rút loa thật của thiết bị dư, để nhạc chỉ phát ra tai nghe. Nếu khi bạn giảm hoặc tắt tiếng thiết bị đó trong Windows mà nhạc trong tai nghe cũng nhỏ đi, hãy để lại mức 100% và tắt loa thay vì giảm âm lượng.
5. Để không phải chuyển đổi tần số lấy mẫu chút nào, hãy đặt thiết bị dư và DAC cùng một định dạng (ví dụ 24-bit, 48000 Hz) trong **Sound → chọn thiết bị → Properties → Advanced**.

Khi đó nhạc đi theo đường Windows → thiết bị dư (không phát ra tiếng) → MicMonitor → DAC. MicMonitor đồng bộ xung nhịp bằng bộ lọc 64 tap, giữ đáp tuyến phẳng đến 20 kHz (lệch không quá 0,13 dB trong bài kiểm tra), nên bạn sẽ không nghe thấy chất lượng nhạc thay đổi. Nhạc đến tai trễ hơn khoảng 30 ms so với khi không dùng ứng dụng. Với nhạc thì bạn sẽ không nhận ra, và khi xem video thường cũng không sao.

Nếu máy không có thiết bị phát dư (ví dụ âm thanh tích hợp chỉ hiện ra khi có gì đó cắm vào), bạn có thể cắm một chiếc tai nghe rẻ tiền vào cổng của máy, hoặc tắt "jack detection" trong ứng dụng âm thanh Realtek. Driver cáp âm thanh ảo cũng dùng được, nhưng đó là phần cài đặt riêng do bạn tự quyết định.

## Các tùy chọn ảnh hưởng đến độ trễ

| Tùy chọn | Tác dụng |
|---|---|
| **Call-friendly mode** | Bật sẵn. Không giữ riêng thiết bị nào, để Meet, Zoom, Discord dùng được micro và DAC. Khi bật, hai tùy chọn Exclusive không có tác dụng. |
| **Exclusive mic** | Giao micro cho riêng ứng dụng, với bộ đệm nhỏ nhất (thường 3 ms thay vì 10 ms). Khi bật, các ứng dụng khác (Discord, OBS, DAW) không dùng được micro. |
| **Exclusive DAC** | Độ trễ thấp nhất có thể. Khi bật, các ứng dụng khác không phát được qua DAC, nên hãy dùng chung với **Music mode**. |
| **Music mode / Music volume** | Phát mọi âm thanh mà Windows gửi đến thiết bị dư qua DAC, trộn chung với micro. **Mute mic** không tắt tiếng nhạc. |
| **Safety buffer** | Khoảng đệm dự phòng để tránh tiếng lách tách. Bắt đầu với 2 ms. Tăng lên nếu nghe tiếng lách tách hoặc bộ đếm "dropouts" tăng. |
| **Monitor volume / Mute** | Chỉ thay đổi âm lượng bạn nghe, không ảnh hưởng đến âm thanh micro ghi lại. **Ctrl+Alt+M** tắt/bật tiếng ở bất cứ đâu. |

Khung trạng thái hiển thị định dạng và kích thước bộ đệm Windows cấp cho từng thiết bị, độ trễ MicMonitor tạo thêm, độ lệch xung nhịp giữa hai thiết bị, và bộ đếm số lần mất tiếng.

## Độ trễ dự kiến

Đây là số liệu của riêng ứng dụng, lấy từ mô phỏng. Bộ xử lý âm thanh của Windows và phần cứng USB còn cộng thêm vài ms.

| Chế độ micro | Chế độ DAC | Độ trễ ứng dụng tạo thêm |
|---|---|---|
| Dùng chung (10 ms) | Dùng chung (10 ms) | khoảng 33 ms |
| Exclusive (3 ms) | Dùng chung (10 ms) | khoảng 26 ms |
| Độ trễ thấp (2,7 ms) | Dùng chung độ trễ thấp (2,7 ms) | khoảng 11 ms |
| Exclusive (3 ms) | Exclusive (3 ms) + chế độ nhạc | khoảng 12 ms, nhạc vẫn phát |

Các dòng ở giữa phụ thuộc vào driver. Windows chỉ cấp bộ đệm dùng chung "độ trễ thấp" khi driver của thiết bị hỗ trợ, và nhiều thiết bị USB dùng driver USB có sẵn của Microsoft vẫn ở mức 10 ms khi dùng chung. Khung trạng thái cho biết thiết bị của bạn thực sự nhận được mức nào.

Không phần mềm nào làm được độ trễ bằng 0 với hai thiết bị USB riêng biệt: âm thanh phải đi từ micro → USB → máy tính → USB → DAC. Khi không dùng chế độ nhạc, bộ đệm dùng chung 10 ms trên DAC thường là giới hạn. Khi dùng chế độ nhạc, giới hạn là bộ đệm exclusive của hai thiết bị (thường 3 ms mỗi bên).

## Khay hệ thống, khởi động cùng Windows và lưu cài đặt

- Đóng cửa sổ thì ứng dụng vẫn chạy dưới khay hệ thống (bỏ dấu ở ô cuối cùng nếu không muốn vậy). Nhấp chuột phải vào biểu tượng ở khay để tắt tiếng, dừng hoặc thoát.
- **Start with Windows** thêm MicMonitor vào danh sách ứng dụng khởi động (chỉ trong tài khoản người dùng của bạn). Bỏ dấu để gỡ.
- Nếu rút một thiết bị ra, ứng dụng sẽ thử lại mỗi 3 giây và tự chạy lại khi thiết bị được cắm vào.
- Cài đặt được lưu trong `%APPDATA%\MicMonitor\settings.ini`.

## Kiểm tra nhanh trên máy của bạn

1. Bắt đầu với cài đặt mặc định và nói thử. Thanh **Mic level** phải chuyển động và bạn phải nghe được giọng mình trong tai nghe.
2. Đồng thời mở nhạc. Nhạc phải nghe y như trước.
3. Thử chế độ nhạc (xem ở trên). Khung trạng thái phải hiện "Music: ... playing" khi nhạc đang phát.
4. Gõ nhẹ vào micro và nghe độ trễ. Sau đó bật **Exclusive mic** (và chế độ nhạc cùng **Exclusive DAC**) để so sánh.
5. Để ứng dụng chạy trong 10 phút. Bộ đếm **dropouts** phải giữ ở 0 và **clock drift** phải ổn định ở một con số (thường dưới ±200 ppm).
6. Nếu nghe tiếng lách tách, tăng safety buffer thêm 1 ms mỗi lần.

## Dùng khi gọi Google Meet, Zoom, Discord

Nếu bật **Exclusive mic** hoặc **Exclusive DAC**, Windows chỉ cho MicMonitor dùng thiết bị đó, nên Meet, Zoom hay Discord sẽ không tìm thấy micro hoặc không phát được tiếng.

- **Call-friendly mode** (bật sẵn) không bao giờ giữ riêng micro hay DAC, nên ứng dụng gọi điện luôn dùng được. Khi bật, hai ô Exclusive sẽ bị làm mờ.
- Muốn độ trễ thấp nhất khi không gọi, bỏ dấu **Call-friendly mode**, rồi bật lại trước khi gọi. Bạn cũng có thể bật/tắt nhanh bằng menu chuột phải ở biểu tượng dưới khay.
- Sau khi đổi chế độ, hãy **đóng hẳn Chrome rồi mở lại**. Chrome chỉ dò micro lúc khởi động, nên có thể vẫn nhớ micro là đang bận.
- MicMonitor tự xin Windows không giảm âm lượng của nó khi có cuộc gọi (tính năng "giảm âm thanh khác 80%" của Windows), nên bạn vẫn nghe rõ giọng mình trong lúc gọi.

## Phiên bản macOS

MicMonitor cũng có bản cho macOS 12 trở lên, chạy trên thanh menu (biểu tượng micro ở góc trên bên phải màn hình). Trên Mac đơn giản hơn nhiều: macOS cho phép nhiều ứng dụng dùng chung một thiết bị với bộ đệm rất nhỏ, nên nhạc vẫn phát qua DAC như bình thường mà không cần chế độ nhạc hay exclusive.

> Bản macOS chưa được chạy thử trên máy Mac thật. Ứng dụng được GitHub biên dịch tự động trên máy Mac của GitHub.

### Tải về và mở lần đầu

1. Vào repository MicMonitor trên GitHub, mở thẻ **Actions**, chọn lần chạy mới nhất của **Build macOS app** có dấu tích xanh.
2. Ở mục **Artifacts**, tải **MicMonitor-macOS** về rồi giải nén cho đến khi thấy **MicMonitor.app**. Kéo ứng dụng vào thư mục **Applications**.
3. Ứng dụng chưa được Apple ký, nên lần đầu macOS sẽ chặn:
   - macOS 14 trở về trước: nhấp chuột phải vào MicMonitor.app → **Open** → **Open**.
   - macOS 15 trở lên: mở thử một lần, sau đó vào **System Settings → Privacy & Security**, kéo xuống và bấm **Open Anyway**.
4. Khi được hỏi, cho phép MicMonitor dùng **micro**. Nếu lỡ từ chối, bật lại trong **System Settings → Privacy & Security → Microphone**.

### Sử dụng

Nhấp vào biểu tượng micro trên thanh menu:

- **Microphone** và **Play Through**: chọn micro USB và DAC USB.
- **Start Monitoring / Stop Monitoring**: bật hoặc tắt.
- **Mute Mic** (hoặc **⌃⌥M** ở bất cứ đâu) và thanh **Volume**: chỉ thay đổi âm lượng bạn nghe.
- **Mic Channels**: giống bản Windows. "Mono (mix L+R)" hợp với hầu hết micro USB.
- **Buffer Size**: bộ đệm càng nhỏ thì độ trễ càng thấp. Bắt đầu với 64 frames, thử 32 nếu không bị lách tách, và tăng lên 128 nếu có.
- **Safety Buffer**: mặc định 1 ms. Tăng lên nếu nghe lách tách.
- **Open at Login** (macOS 13 trở lên): tự mở khi đăng nhập.

Dòng đầu của menu cho biết độ trễ ước tính từ micro đến tai, đã tính cả độ trễ mà thiết bị tự báo.

### Độ trễ dự kiến trên Mac

| Buffer Size | Độ trễ ứng dụng tạo thêm (mô phỏng) |
|---|---|
| 32 frames | khoảng 4,5 ms |
| 64 frames | khoảng 6,5 ms |
| 128 frames | khoảng 10,5 ms |

Driver và bộ chuyển đổi của micro và DAC còn cộng thêm vài ms (menu có tính phần này). Các con số này gần với Loopback.

### Tự biên dịch trên Mac

```
xcode-select --install
./mac/build-mac.sh
```

Ứng dụng nằm ở `build-mac/MicMonitor.app`.

## Cách ứng dụng hoạt động

- Một luồng ưu tiên cao (chế độ lập lịch "Pro Audio" của Windows) điều khiển cả hai thiết bị, được đánh thức bởi sự kiện của từng thiết bị.
- Micro và DAC mỗi bên có xung nhịp riêng, không bao giờ khớp nhau hoàn toàn. Âm thanh từ micro đi vào một bộ đệm vòng nhỏ, và bộ chuyển đổi tần số lấy mẫu dùng windowed sinc đọc ra với tỉ lệ được điều chỉnh vài phần triệu, để giữ bộ đệm ở mức mục tiêu. Cùng bộ chuyển đổi này xử lý cả trường hợp khác tần số lấy mẫu (ví dụ micro 48 kHz vào DAC 96 kHz).
- Phép đo mức đầy của bộ đệm cộng thêm phần âm thanh đã thu từ gói micro gần nhất, nên bộ điều khiển thấy một con số mượt mà, bất kể nhịp thời gian của hai thiết bị lệch nhau thế nào.
- Chế độ nhạc mở một luồng thu loopback của thiết bị dư (những gì Windows trộn cho thiết bị đó), có bộ đệm vòng và bộ chuyển đổi riêng, trộn với micro và bo tròn các đỉnh trên -0,5 dBFS để tổng không bị vỡ tiếng.
- Trên DAC, ứng dụng chỉ giữ sẵn khoảng một chu kỳ xử lý thay vì đổ đầy cả bộ đệm, và tự nới thêm nếu DAC bị hết dữ liệu.

## Đã kiểm tra như thế nào

`tests/threads.cpp` chạy bộ đồng bộ xung nhịp trên hai luồng cùng lúc, như trên macOS, để tìm lỗi tranh chấp dữ liệu (dùng ThreadSanitizer). GitHub chạy cả hai bài kiểm tra mỗi lần biên dịch bản macOS.

`tests/sim.cpp` mô phỏng một micro và một DAC với xung nhịp lệch nhau và độ trễ đánh thức luồng thất thường, rồi đo số lần mất tiếng, độ trễ và khả năng bám theo độ lệch xung nhịp. Chạy trên Linux hoặc macOS:

```
g++ -O2 -std=c++17 tests/sim.cpp -o sim && ./sim
```

Kết quả gần nhất: không mất tiếng trong mọi tình huống bình thường (kể cả chế độ nhạc và bộ đệm nhỏ của macOS), không có lỗi tranh chấp dữ liệu, độ lệch xung nhịp được bám sát trong khoảng 10 ppm, chỉ mất tiếng một lần rồi tự phục hồi sau một lần treo giả lập 40 ms, và đường nhạc phẳng đến 20 kHz trong phạm vi 0,13 dB.

## Biên dịch (Windows)

Trên Linux (Ubuntu/Debian):

```
sudo apt install g++-mingw-w64-x86-64-posix mingw-w64-tools
./build.sh
```

Trên Windows với MSYS2 (shell UCRT64 hoặc MINGW64):

```
pacman -S mingw-w64-ucrt-x86_64-gcc
CXX=g++ WINDRES=windres ./build.sh
```

Biểu tượng ứng dụng được vẽ bằng `tools/make_icon.py` (cần Pillow) và đã có sẵn trong `res/app.ico` và `res/AppIcon.icns`.

## Các file

- `src/engine.cpp`, `src/engine.h`: thiết lập thiết bị (WASAPI dùng chung, dùng chung độ trễ thấp và exclusive) và luồng xử lý âm thanh.
- `src/bridge.h`: bộ đệm vòng, điều khiển độ lệch xung nhịp và bộ chuyển đổi windowed sinc (không chứa mã riêng của Windows, dùng chung với bài kiểm tra).
- `src/main.cpp`: cửa sổ, biểu tượng ở khay, phím tắt, cài đặt, khởi động cùng Windows.
- `res/`: biểu tượng (Windows và macOS), manifest, thông tin phiên bản.
- `mac/MicMonitorMac.mm`, `mac/Info.plist`, `mac/build-mac.sh`: bản macOS (ứng dụng thanh menu dùng CoreAudio).
- `.github/workflows/build-macos.yml`: GitHub tự chạy kiểm tra và biên dịch bản macOS.
- `tests/sim.cpp`: mô phỏng thời gian.
- `tests/threads.cpp`: kiểm tra chạy hai luồng.
- `dist/MicMonitor.exe`: ứng dụng đã biên dịch (64-bit, Windows 10 hoặc 11).
