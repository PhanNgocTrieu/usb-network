# Hướng dẫn: build trên host, chạy trên board

Host hiện tại: **aarch64**, Ubuntu 26.04, glibc 2.43, sdbus-c++ 2.x.
Binary build trên host này yêu cầu:

| Thư viện | Yêu cầu tối thiểu |
| :--- | :--- |
| glibc | ≥ 2.38 |
| libstdc++ | có `GLIBCXX_3.4.32` (GCC ≥ 13) |
| sdbus-c++ | `libsdbus-c++.so.2` (2.x) |
| libsystemd | `libsystemd.so.0`, systemd ≥ 243 |

Nếu đổi máy build, chạy `./scripts/build_release.sh`. Cuối output có mục
"Target requirements" in ra kiến trúc, phiên bản glibc/libstdc++ và các thư viện cần trên board.

## Script build

| Script | Dùng khi | Output |
| :--- | :--- | :--- |
| `./scripts/build_debug.sh` | Phát triển trên host: Debug, build và chạy unit test | `build-debug/` |
| `./scripts/build_debug.sh --asan` | Như trên, bật AddressSanitizer + UBSan | `build-debug-asan/` |
| `./scripts/build_release.sh` | Đóng gói cho board: Release, prefix `/usr`, strip | `build-release/`, `rootfs/`, `usb-net.tar.gz` |
| `./scripts/build_release.sh --deploy root@<IP_BOARD>` | Như trên, rồi `scp` tarball sang `/tmp/` trên board | |

Thêm `--clean` để xóa thư mục build trước khi build, `-h` để xem tất cả option.
Tarball chỉ chứa file (không chứa thư mục), owner root, không có quyền ghi cho group/other,
nên `tar -C / -xzf` không làm đổi quyền của `/usr` hay `/etc` trên board.

## Bước 1: Kiểm tra board

```bash
uname -m                          # phải là aarch64 thì mới copy thẳng được
ldd --version | head -1           # glibc ≥ 2.38 ?
strings /usr/lib*/libstdc++.so.6 /usr/lib/*/libstdc++.so.6 2>/dev/null | grep -q GLIBCXX_3.4.32 && echo "libstdc++ OK"
ls /usr/lib*/libsdbus-c++.so* /usr/lib/*/libsdbus-c++.so* 2>/dev/null   # cần .so.2
systemctl --version | head -1     # systemd ≥ 243
```

- Tất cả đạt → **Trường hợp A** (copy binary).
- Khác kiến trúc, glibc/libstdc++ cũ hơn, hoặc chỉ có `libsdbus-c++.so.1` → **Trường hợp B** (build lại theo board).

## Trường hợp A: copy từ host sang board

Trên host:

```bash
./scripts/build_release.sh --deploy root@<IP_BOARD>
```

> Script build với `-DCMAKE_INSTALL_PREFIX=/usr` vì đường dẫn `ExecStart=` trong systemd unit
> được ghi cứng lúc chạy cmake, và dbus-daemon chỉ đọc policy trong
> `/usr/share/dbus-1/system.d` (không đọc `/usr/local/...`).
> Đừng tự đóng gói bằng `tar -C rootfs -czf ... .`: tarball khi đó chứa cả thư mục
> mang umask của host (`775`), và giải nén vào `/` sẽ đổi quyền của `/`, `/usr`, `/etc`.

Trên board:

```bash
tar -tzf /tmp/usb-net.tar.gz      # xem trước các file sẽ được cài
tar -C / -xzf /tmp/usb-net.tar.gz
systemctl reload dbus
systemctl daemon-reload
systemctl enable --now auto-net-manager auto-usb-manager
```

Các file được cài:

| Đường dẫn | Nội dung |
| :--- | :--- |
| `/usr/sbin/usb-manager-daemon` | USB daemon |
| `/usr/sbin/net-manager-daemon` | Network daemon |
| `/usr/share/dbus-1/system.d/com.automotive.NetManager.conf` | D-Bus policy |
| `/usr/share/dbus-1/interfaces/com.automotive.NetManager.xml` | Mô tả interface |
| `/usr/lib/systemd/system/auto-net-manager.service` | Unit net-manager |
| `/usr/lib/systemd/system/auto-usb-manager.service` | Unit usb-manager |
| `/etc/auto-usb-net/usb-whitelist.conf` | Whitelist |

## Trường hợp B: build lại theo board

Nếu copy binary sang mà board thiếu thư viện, sẽ gặp lỗi kiểu
`version 'GLIBC_2.38' not found`, `GLIBCXX_3.4.32 not found` hoặc
`libsdbus-c++.so.2: cannot open shared object file`. Chọn một trong ba cách:

### B1. Cross-compile bằng SDK của board (Yocto/AGL), nên dùng cách này

```bash
source /opt/poky/<version>/environment-setup-<target>
./scripts/build_release.sh --clean --deploy root@<IP_BOARD>
```

Dùng `--clean` khi chuyển giữa build host và build SDK, vì CMake cache giữ compiler cũ.
Sysroot của SDK phải có `libsystemd` và `sdbus-c++`. Sau đó cài trên board như trường hợp A.
Muốn tích hợp lâu dài vào image thì viết recipe: `inherit cmake systemd`,
`DEPENDS = "systemd sdbus-c++"`.

### B2. Build trong container cùng distro với board (board chạy Ubuntu/Debian)

Ví dụ board chạy Ubuntu 22.04 (aarch64):

```bash
docker run --rm -it -v $PWD:/src -w /src ubuntu:22.04 bash
# trong container:
./scripts/install_deps.sh
./scripts/build_release.sh --clean
exit
# ra lại host:
scp usb-net.tar.gz root@<IP_BOARD>:/tmp/
```

Phải dùng `--clean` vì CMake cache của host (đường dẫn `/home/...`) không dùng được trong container (`/src`).
File do container tạo ra thuộc root; xóa bằng `sudo rm -rf build-release rootfs usb-net.tar.gz` nếu cần.

Code hỗ trợ cả sdbus-c++ 1.x lẫn 2.x. Trên board cần cài runtime
(`apt install libsdbus-c++1` hoặc `libsdbus-c++2`, tùy bản).

### B3. Build thẳng trên board (board có compiler và CMake)

```bash
./scripts/install_deps.sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release -DCMAKE_INSTALL_PREFIX=/usr -DBUILD_TESTING=OFF
cmake --build build -j"$(nproc)"
cmake --install build --strip
```

## Bước 2: Cấu hình trên board

1. **Tên interface:** cắm điện thoại, chạy `ip link` để xem tên interface driver tạo ra.
   Nếu tên không phải `usb0`, sửa cả hai unit:

   ```bash
   systemctl edit auto-usb-manager.service
   ```
   ```ini
   [Service]
   ExecStart=
   ExecStart=/usr/sbin/usb-manager-daemon --config /etc/auto-usb-net/usb-whitelist.conf --iface usb1 --ip 192.168.10.1/24
   ```
   ```bash
   systemctl edit auto-net-manager.service
   ```
   ```ini
   [Service]
   ExecStart=
   ExecStart=/usr/sbin/net-manager-daemon --allow-iface usb1
   ```

2. **Whitelist:** lấy VID:PID của điện thoại bằng `lsusb`, thêm vào
   `/etc/auto-usb-net/usb-whitelist.conf`, rồi chạy `systemctl restart auto-usb-manager`.

3. **Driver:** board phải có driver USB network phù hợp với điện thoại
   (`cdc_ncm`, `cdc_ether`, `rndis_host`, `ipheth`, ...). Kiểm tra bằng `lsmod` hoặc
   `zcat /proc/config.gz | grep -E 'USB_NET_(CDC_NCM|CDC_ETHER|RNDIS_HOST)|USB_IPHETH'`.

## Bước 3: Test trên board

```bash
# 1. Service có chạy không
systemctl status auto-net-manager auto-usb-manager
busctl status com.automotive.NetManager >/dev/null && echo "net-manager is on the bus"

# 2. Theo dõi log (để mở ở một terminal riêng)
journalctl -u auto-usb-manager -u auto-net-manager -f

# 3. Gọi D-Bus thủ công (kiểm tra net-manager độc lập với USB)
busctl call com.automotive.NetManager /com/automotive/NetManager \
    com.automotive.NetManager.Control BringUpInterface ss usb0 192.168.10.1/24
ip -br addr show usb0
busctl call com.automotive.NetManager /com/automotive/NetManager \
    com.automotive.NetManager.Control BringDownInterface s usb0

# 4. Cắm điện thoại thật → usb0 phải UP với 192.168.10.1/24
ip -br addr show usb0
# 5. Rút điện thoại → log báo DISCONNECTED, interface DOWN / biến mất
```

Danh sách test đầy đủ với điện thoại thật: [test-plan.md](test-plan.md).

## Lỗi thường gặp

| Lỗi | Nguyên nhân / cách sửa |
| :--- | :--- |
| `version 'GLIBC_2.xx' not found` / `GLIBCXX_3.4.xx not found` | Board cũ hơn host → trường hợp B |
| `libsdbus-c++.so.2: cannot open shared object file` | Board không có sdbus-c++ 2 → cài thư viện hoặc build lại (B) |
| `cannot execute binary file: Exec format error` | Khác kiến trúc → cross-compile (B1) |
| `Access denied` khi own name `com.automotive.NetManager` | Chưa `systemctl reload dbus` hoặc policy không nằm trong `/usr/share/dbus-1/system.d` |
| Unit báo `ExecStart` không tìm thấy file | Build với prefix sai, phải là `-DCMAKE_INSTALL_PREFIX=/usr` |
| Cắm điện thoại nhưng không có gì xảy ra | VID:PID chưa có trong whitelist, hoặc tên interface khác `usb0` |

Xem thêm: [troubleshooting.md](troubleshooting.md), [deployment.md](deployment.md).

## Gỡ cài đặt

```bash
systemctl disable --now auto-usb-manager auto-net-manager
tar -tzf /tmp/usb-net.tar.gz | grep -v '/$' | sed 's|^\./|/|' | xargs rm -v
systemctl daemon-reload && systemctl reload dbus
```
