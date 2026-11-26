# CUI 串口模块

本目录移植了 NoteSerial 的 Windows 串口、串口枚举和设备变化通知代码，并按 CUI 的 C99 风格整理。

## 文件

- `serial.h/.c`：异步 Windows 串口读写、参数和流控。
- `listports.h/.c`：通过 SetupAPI 枚举并按最近接入时间排序串口。
- `notify.h/.c`：注册 COM 设备到达/移除通知，并解析设备实例 ID。
- `test_serial.c`：不依赖实际串口的内存列表和参数测试。

## 构建

在 Windows + CMake 中执行：

```powershell
cmake -S . -B build -DCUI_BUILD_TESTS=ON
cmake --build build --config Release
ctest --test-dir build -C Release -R cui_serial
```

串口实现依赖 Windows SDK 的 `SetupAPI` 和 `User32`；Linux/macOS 构建不会编译这些源文件。

## 使用注意

`SerialRead` 返回调用者提供的缓冲区，或在缓冲区为 `NULL` 时返回新分配的缓冲区，后者由调用者使用 `free` 释放。取消读写使用 `CancelIoEx`，关闭对象前应先取消正在进行的操作。

## COM36/COM37 回环测试

连接虚拟串口 COM36 与 COM37 后，可使用 `win_serial_open` 分别打开两个端口，在一端调用 `win_serial_write`、另一端调用 `win_serial_read`，交换方向重复即可验证双向通信。性能测试应记录固定大小数据块的总字节数、总耗时和吞吐率：`throughput = bytes / elapsed_seconds`。当前测试程序只包含无硬件列表测试；COM 回环测试需要目标机器上的虚拟串口，建议作为手工或集成测试运行。

### 自动化回环测试

构建后运行：

```powershell
.\build-ninja-serial\serial\win_serial_loopback_test.exe COM36 COM37 100 4096
```

参数依次为：端口 A、端口 B、往返轮数、每次数据块大小。程序会双向发送相同数据，校验每个数据块，并输出吞吐率、平均延迟、最大延迟和完整性结果。例如本机 COM36/COM37 实测 10 轮、4 KiB 数据块结果为：吞吐率 `0.16 MiB/s`，平均延迟 `24.880 ms`，最大延迟 `50.737 ms`，数据完整性 `ok`。

`win_serial_read(serial, buffer, size, read_length, timeout)` 的 `timeout` 单位为毫秒：传入 `0` 表示无限等待；传入非零值表示本次读取最多等待指定时间，超时后返回已经读取的字节数，没有数据时返回 `NULL` 且 `*read_length` 为 0。
