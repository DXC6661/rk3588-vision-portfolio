# RK3588S 端侧实时视觉跟踪与双轴伺服闭环系统（C++14 / RKNN NPU / Zero-OpenCV）

> **Orange Pi 5 (Rockchip RK3588S · ARM64 Debian 11) · C++14 · Rockchip RKNN Runtime v2.3.0 · FFmpeg `h264_rkmpp` · Qt 5.15.2**  
> 一套面向嵌入式光电转台的**全链路实机视觉跟瞄系统**完整 C++14 源码：脱离 PC/GPU 与 OpenCV/Python/PyTorch 依赖，在 6 TOPS 端侧 NPU 上实现 **1080p 60 FPS 硬解视频流 + 60 FPS 稳框目标跟踪（`p50 = 15.33 ms`）+ 40 Hz 双轴视觉像素 PID 伺服闭环 + 工业级硬件安全保护**。

---

## 核心工程亮点（直达真实生产源码）

| 核心方向 | 工程实现与实机指标 | 直达源码 |
|---|---|---|
| **RK3588S NPU 推理与模型选型（提速 16×）** | 基于 `rknn-toolkit2 2.3.0` + `librknnrt.so` 实测对比 4 代模型（`245 ms → 60 ms → 34 ms → 15.33 ms`），完成 `NanoTrack v2` 三段拆分 FP16 部署（总模型仅 `2.67 MB`）、4D `NCHW↔NHWC` 自动适配与 NPU 分核压测（确认 1M CNN 单核 `core=0` 优于多核同步，**59.8 FPS**） | [`nanotrack_rknn_session.cpp`](src/tracking/nanotrack_rknn_session.cpp)<br>[`convert_nanotrack_rknn.py`](ports/rk3588/convert_nanotrack_rknn.py)<br>[`bench_nanotrack_rknn.cpp`](ports/rk3588/bench_nanotrack_rknn.cpp) |
| **零 OpenCV 纯 C++14 跟踪核 + 三层防抖** | 手写 11-bit 定点双线性缩放（与 `cv::resize` 83 帧对拍前 13 帧误差 `0.004–0.049 px`）；针对 16×16 网格 60 FPS 跳格抖框设计「**3×3 亚格软解码 + 60 FPS `LR=0.12` 稳态化 + 自适应 One-Euro 滤波**」，静止抖动降 **11.4×**、运动宽高抖动降 **25.5×**、GT IoU 反升 `0.7453 → 0.7509` | [`nanotrack_tracker.h`](src/tracking/nanotrack_tracker.h)<br>[`nanotrack_tracker.cpp`](src/tracking/nanotrack_tracker.cpp)<br>[`trackingworker.cpp`](src/tracking/trackingworker.cpp) |
| **40 Hz 巡航保持视觉 PID 与双轴通信** | STM32F405 双轴主控 `A5 5A` 二进制通道协议（实机 RTT ~5 ms、0 丢包）；单槽最新覆盖实时控制队列防指令积压；40 Hz 双轴像素 PID（同轴标定参考点、死区巡航积分保持防静摩擦刹停、大误差门控防过冲）与置信度迟滞/超时/失焦/断连急停保护 | [`followcontroller.cpp`](src/tracking/followcontroller.cpp)<br>[`protocol.cpp`](src/protocol.cpp)<br>[`link.cpp`](src/link.cpp)<br>[`motorpipanel.cpp`](src/motorpipanel.cpp) |
| **1080p 低延迟硬件解码与色彩排障** | FFmpeg RTSP TCP `nobuffer / LOW_DELAY` + RK3588 `h264_rkmpp` 硬解；定位并解决 Rockchip `libswscale/RGA` 在 1080p 下 `BGRA` 非 16 对齐报错（主路径 `RGB24` + `av_hwframe_transfer_data` + 纯 C++ `NV12/YUV420P` 兜底）；串行 HAPI HTTP 1–30X 光学变倍 | [`camerastream.cpp`](src/camerastream.cpp)<br>[`camerazoomcontroller.cpp`](src/camerazoomcontroller.cpp) |
| **ARM64 交叉编译流水线与质量门禁** | Windows 预生成 Qt `moc/rcc` 与源码 SHA256 清单 → Ubuntu VM + Debian 11 ARM64 Sysroot `aarch64-linux-gnu-g++` 交叉编译 → 强门禁检验 `AArch64` / `GLIBC<=2.31` / `GLIBCXX<=3.4.28` / `SHA256` / 板端 `ldd` 零缺失 + 6 项回归测试 | [`build-main.sh`](ports/rk3588/build-main.sh)<br>[`pack-main.py`](ports/rk3588/pack-main.py)<br>[`deploy.ps1`](deploy.ps1)<br>[`check_full_port.cpp`](tests/check_full_port.cpp) |

---

## 系统架构与实时数据流

```mermaid
flowchart LR
    CAM["1080p 60FPS 光学变倍相机<br/>RTSP H.264 / HAPI HTTP (1-30X)"] -->|RTSP TCP| DEC
    subgraph OPi["Orange Pi 5 · RK3588S (ARM64 Debian 11 · 纯 C++14 · 零 OpenCV)"]
        DEC["CameraStream 线程<br/>FFmpeg h264_rkmpp 硬解"] -->|"最新帧覆盖槽"| TRK["TrackingWorker 线程<br/>11-bit 缩放 + RKNN NPU (Core 0)<br/>3x3 软解码 + One-Euro 防抖"]
        DEC -->|"无堆积显示槽"| UI["MainWindow 主线程<br/>VideoCanvas + 40Hz Visual PID<br/>安全门控 + Link 单槽实时发送"]
        TRK -->|"单待确认结果 + 置信度迟滞"| UI
    end
    UI -->|HAPI HTTP 变倍| CAM
    UI <-->|"TCP 9999 · MHF A5 5A 二进制帧<br/>实测 RTT ~5ms / 0 丢包"| STM32["STM32F405 双轴主控"]
    STM32 <-->|"RS485 通道 05 / 04"| MOTORS["双轴伺服电机 (X / Y)"]
```

---

## RK3588S NPU 四阶段实机模型选型实测

> 测试平台：Orange Pi 5（RK3588S，`RKNPU driver v0.9.8`，`/usr/lib/librknnrt.so v2.3.0`，NPU 锁频 `performance`，均采用 `rknn-toolkit2 == 2.3.0` FP16 转换，零量化掉点）。

| 演进阶段 | 模型结构 | 体积 (FP16) | 最优 NPU 核 | 单帧推理延迟 | 实测帧率 | 实机结论与取舍 |
|---|---|---|---|---|---|---|
| 阶段 1 | MixFormerV2-Base (`128×288`, 86M, 12层 ViT) | 120.6 MB | `012` | 245.0 ms | 4.1 FPS | 精度高但远超 6 TOPS NPU 实时上限 |
| 阶段 2 | MixFormerV2-Small (`112×224`, 16.2M, 4层 ViT) | ~31 MB | `012` | ~60+ ms | 13–15 FPS | 隐藏维仍 768 且每帧重算 3 图，闭环滞后过大 |
| 阶段 3 | AsymViT-LiteBN (`128/256` 双图缓存, 4.19M) | 13.7 MB | `01` | `mean 34.02 ms` (`p50 34.11`) | 29.4 FPS | `RKNN_QUERY_PERF_DETAIL` 确认 0 CPU 回退，但 8 层 `exSDPAttention` 物理底线 ~34 ms，60 FPS 画面仍有 2–3 帧拖尾且 16×16 裸头抖框 |
| **阶段 4（定稿）** | **NanoTrack v2（MobileNetV3-Small 三段拆分）** | **2.67 MB** | **`0`** | **`p50 15.33 ms` / `mean 16.72 ms` / `min 9.71 ms`** | **59.8 FPS** | **首帧 `backbone_127` 4.33 ms；逐帧跑满 60 FPS 相机，结合三层防抖实现零拖尾稳框闭环** |

### NPU 分核实测结论（`bench_nanotrack_rknn` 200 次迭代统计）

| NPU 核心掩码 | `backbone_127` (首帧单次) | `backbone_255` (逐帧) | `head` (逐帧) | 逐帧合计 (`mean / p50 / min`) | 吞吐 |
|---|---|---|---|---|---|
| **`core=0`（默认最优）** | 5.23 ms (`p50 4.33`) | **14.63 ms** | **2.09 ms** | **16.72 / 15.33 / 9.71 ms** | **59.8 FPS** |
| `core=01` | 4.67 ms | 15.41 ms | 2.59 ms | 18.00 / 18.43 / 12.02 ms | 55.5 FPS |
| `core=012` | 6.20 ms | 15.58 ms | 2.58 ms | 18.16 / 18.39 / 11.20 ms | 55.1 FPS |

*结论：1 MB 级轻量 MobileNetV3 模型计算密度低，单核 `core=0` 避免了多核任务切分与核间同步开销，实测显著快于双核/三核。*

---

## 三层零滞后防抖 A/B 量化对比

针对 16×16 粗网格硬 `argmax` 在 60 FPS 下的边界跳格与裁剪呼吸问题，在 [`src/tracking/nanotrack_tracker.cpp`](src/tracking/nanotrack_tracker.cpp) 中实现三层无拖尾防抖（支持通过环境变量免重编微调），在真实运动序列 `video02`（83 帧）与 60 Hz 噪声静帧上实测：

| 指标 | 原版 NanoTrack v2 裸解码 | 三层防抖优化版（默认） | 提升倍数 |
|---|---|---|---|
| 静止目标位置抖动标准差（60 Hz 噪声） | 0.501 px | **0.044 px** | **降抖 11.4×** |
| 运动目标中心高频抖动（二阶 jerk） | 2.827 px | **0.861 px** | **降抖 3.3×** |
| 运动目标宽高呼吸抖动（二阶 jerk） | 1.325 px | **0.052 px** | **降抖 25.5×** |
| 运动目标平均 GT IoU | 0.7453 | **0.7509** | **不降反升（无滞后惩罚）** |

---

## 快速体验与编译验证

### 1. 零依赖 2 秒验证核心 C++14 跟踪与防抖引擎（任意 Linux / macOS / Windows 机器）
无需 Qt、无需 OpenCV、无需 RK3588 板卡，直接编译运行生产文件 `src/tracking/nanotrack_tracker.cpp`：

```bash
# Linux / macOS (GCC / Clang)
g++ -std=c++14 -O2 -Wall -Wextra -Isrc/tracking tests/verify_core.cpp src/tracking/nanotrack_tracker.cpp -o verify_core
./verify_core

# Windows (MSVC Developer Command Prompt)
cl /nologo /EHsc /O2 /utf-8 /Isrc/tracking tests/verify_core.cpp src/tracking/nanotrack_tracker.cpp /Fe:verify_core.exe
verify_core.exe
```

### 2. 完整应用交叉编译与上板部署（RK3588S）
- 模型转换（Ubuntu VM `rknn-toolkit2 == 2.3.0`）：见 [`ports/rk3588/convert_nanotrack_rknn.py`](ports/rk3588/convert_nanotrack_rknn.py)
- 一键交叉编译与部署（含 ELF/GLIBC/GLIBCXX/SHA256/`ldd` 门禁）：见 [`ports/rk3588/build-main.sh`](ports/rk3588/build-main.sh) 与 [`deploy.ps1`](deploy.ps1)
- 完整操作手册与环境变量调参表：见 [`docs/RK3588_DEPLOY_AND_RKNN_GUIDE.md`](docs/RK3588_DEPLOY_AND_RKNN_GUIDE.md)
- 深度技术架构档案与面试自查要点：见 [`docs/RK3588_PROJECT_TECHNICAL_DOSSIER.md`](docs/RK3588_PROJECT_TECHNICAL_DOSSIER.md)

---

## 仓库目录导航

```text
├── src/
│   ├── tracking/
│   │   ├── nanotrack_rknn_session.{h,cpp}  # RK3588S RKNN v2.3.0 三模型 NPU 会话与自动布局适配
│   │   ├── nanotrack_tracker.{h,cpp}       # 零 OpenCV 11-bit 缩放 + 3x3 软解码 + One-Euro 防抖 + 丢靶策略
│   │   ├── nanotrack_inference_engine.h    # 推理后端抽象接口
│   │   ├── trackingworker.{h,cpp}          # 单帧覆盖 + generation 隔离异步跟踪线程
│   │   └── followcontroller.{h,cpp}        # 40 Hz 巡航保持型双轴视觉像素 PID 控制器
│   ├── camerastream.{h,cpp}                # FFmpeg RTSP (h264_rkmpp) 硬解与 RGB24/YUV 转换兜底
│   ├── camerazoomcontroller.{h,cpp}        # 串行 HAPI HTTP 1–30X 光学变倍控制器
│   ├── protocol.{h,cpp} / link.{h,cpp}     # MHF A5 5A 双通道二进制协议与单槽覆盖实时发送队列
│   ├── discovery.{h,cpp}                   # UDP 39099 主控自动发现
│   ├── motorpipanel.{h,cpp}                # 伺服电机内环 RAM PI 参数在线调试与一键恢复
│   ├── videocanvas.{h,cpp}                 # 视频绘制、鼠标框选与同轴标定点反算
│   └── main.cpp / mainwindow.{h,cpp}       # 主控窗口、遥测聚合与多级硬件安全门控
├── ports/rk3588/                           # Debian 11 Sysroot 交叉编译、RKNN 转换与 NPU 分核测速工具
├── firmware_reference/                     # STM32F405 通道封包与发现协议参考头文件
├── tests/
│   ├── verify_core.cpp                     # 零依赖纯 C++14 核心跟踪与防抖单测
│   └── check_full_port.{pro,cpp}           # 6 项完整 Qt/TCP/视频/跟踪自动化回归测试
└── docs/                                   # 技术档案与部署操作手册
```

## 已知局限与后续演进
- **遮挡/出画重捕获**：`NanoTrack v2` 属于固定模板 CNN 局部跟踪器，连续跟踪稳态极佳但完全遮挡或高速出画后的重捕获能力弱于全局 ViT 跟踪器；下一步规划利用 RK3588S 空闲的 NPU `core=1/2` 异步运行超轻量目标检测器，实现「60 FPS NanoTrack v2 主跟踪 + 低频检测重捕获」的检跟融合架构。
- **零拷贝提速空间**：当前 `backbone_255` 使用 `FLOAT32` 传入 `rknn_inputs_set`，后续可改为直出 `NHWC UINT8` + RKNN 零拷贝 API（`rknn_create_mem` / `rknn_set_io_mem`），进一步压缩端侧延迟至 ~6–8 ms。
- **说明**：仓库不含二进制模型权重（`.onnx` / `.rknn`）、编译产物与任何设备凭据，全部模型与环境参数均在本地隔离维护。
