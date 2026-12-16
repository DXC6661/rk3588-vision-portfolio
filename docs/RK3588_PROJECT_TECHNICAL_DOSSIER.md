# 基于 RK3588S 的嵌入式双轴光电转台实时视觉跟瞄系统（`MHF_GimbalQt_RK3588`）技术文档与简历整理

> **文档用途**：供技术复盘、外部评审（如 GPT 审查）及个人简历项目撰写参考。  
> **数据真实性声明**：本文档所有架构、协议、代码模块及实测数据均严格来自工程源码与实机测试记录，已明确区分**香橙派 RK3588S 实机验证项**、**Windows 本地自动化验证项**与**已知局限/演进方向**，不含真实账号密码或敏感外网凭据。

---

## 一、项目背景与系统定位

本项目将一套原运行于 Windows（Qt 5.13 + MSVC + NVIDIA TensorRT/CUDA + OpenCV）的双轴伺服转台视觉跟瞄上位机，独立移植并深度重构至 **Orange Pi 5（Rockchip RK3588S，ARM64 Debian 11）** 嵌入式平台，打造一套可脱离 PC 独立运行的边缘端光电跟瞄控制终端。

- **独立移植工程**：`MHF_GimbalQt_RK3588`（原 Windows 工程 `MHF_GimbalQt` 保持只读完整不受影响）
- **核心目标**：在 6 TOPS 端侧 NPU 算力与嵌入式 Linux 资源约束下，实现 **1080p 60 FPS 低延迟视频拉流 + 60 FPS 稳框实时目标跟踪 + 40 Hz 双轴视觉像素 PID 闭环伺服 + 工业级硬件安全保护**。
- **关键工程约束**：板端运行时**零 OpenCV、零 Python、零 PyTorch 依赖**，全部由纯 **C++14 + Qt 5.15.2 + FFmpeg 4.3.6 (`h264_rkmpp`) + Rockchip RKNN Runtime C API (`librknnrt.so`)** 构成。

---

## 二、硬件拓扑与软件总体架构

### 2.1 系统硬件与通信拓扑

```mermaid
flowchart LR
    CAM["1080p 60FPS 光学变倍相机<br/>RTSP H.264 / HAPI HTTP (1-30X)"] -->|以太网 RTSP TCP| OPi
    OPi["Orange Pi 5 (RK3588S)<br/>Debian 11 ARM64 · Qt 5.15.2<br/>MPP 硬解 + RKNN NPU v2.3.0"] -->|HAPI HTTP 变倍| CAM
    OPi <-->|"TCP Server (Port 9999)<br/>MHF A5 5A 双通道二进制帧<br/>实测 RTT ~5ms, 0 丢包"| STM32["STM32F405 双轴主控<br/>双路 UART DMA + 以太网模块"]
    OPi -.->|"UDP 39099 自动发现"| STM32
    STM32 <-->|"RS485 (通道05 / UART5)"| MX["水平 X 轴伺服电机<br/>MHF9025-16T (V2.37 协议)"]
    STM32 <-->|"RS485 (通道04 / UART4)"| MY["俯仰 Y 轴伺服电机<br/>MHF9025-16T (V2.37 协议)"]
    STM32 -->|"AA F3 B3 7字节直通帧"| LASER["650 信标光模块 (1-10档)"]
```

### 2.2 目标平台与工具链规格

| 维度 | 实机配置 |
|---|---|
| 主控板卡 | Orange Pi 5（Rockchip RK3588S，4×Cortex-A76 + 4×Cortex-A55，6 TOPS NPU） |
| 板端操作系统 | Debian 11 Bullseye（ARM64 / AArch64，Kernel `5.10.160-rockchip-rk3588`，GLIBC 2.31，GLIBCXX 3.4.28） |
| NPU 驱动与运行库 | `RKNPU driver v0.9.8` + `/usr/lib/librknnrt.so v2.3.0` |
| 模型转换环境 | Ubuntu 22.04.5 x86_64 虚拟机 + `rknn-toolkit2 == 2.3.0` + `onnx == 1.16.1` |
| 交叉编译工具链 | `aarch64-linux-gnu-g++` + 实机提取的 Debian 11 ARM64 Sysroot + Qt 5.15.2 头文件 |
| 图形与视频运行库 | Qt 5.15.2 Widgets / Gui / Core / Network + FFmpeg 4.3.6（含 `h264_rkmpp` 硬解） |
| 工程代码规模 | 核心源码 + 交叉编译工具 + 回归测试约 **6,022 行**（C++14 / C99 / QSS / Bash / Python / PowerShell） |

### 2.3 多线程数据流与实时性设计

```mermaid
flowchart TD
    subgraph T1["视频解码线程 (CameraStream : QThread)"]
        A1["FFmpeg RTSP TCP (nobuffer / LOW_DELAY)"] --> A2["h264_rkmpp 硬解 + RGB888 转换"]
        A2 -->|"最新帧覆盖槽 (无堆积队列)"| GUI
        A2 -->|"Direct/Queued 投递最新帧"| T2
    end

    subgraph T2["NPU 跟踪线程 (TrackingWorker : QThread)"]
        B1["单待处理帧覆盖 + 代号(generation)隔离"] --> B2["零 OpenCV BGR 均值填边裁剪 + 11-bit 双线性缩放"]
        B2 --> B3["NanoTrackRknnSession (RKNN NPU Core 0, FP16)<br/>backbone_127(首帧) / backbone_255 + head(逐帧)"]
        B3 --> B4["三层防抖解码: 3x3亚格软解码 + LR=0.12 + One-Euro滤波"]
        B4 --> B5["置信度迟滞门控 (NanoTrackLossPolicy)"]
    end

    subgraph GUI["主线程 (MainWindow + 40Hz PreciseTimer)"]
        C1["VideoCanvas 实时渲染 + 鼠标框选/同轴标定"]
        C2["FollowController 40Hz 双轴视觉像素 PID"]
        C3["Link 单槽实时发送队列 (覆盖旧帧防积压)"]
        C4["MotorPiPanel 内环 RAM PI 调试与校验"]
        C5["CameraZoomController 串行 HTTP 变倍"]
    end

    B5 -->|"单待确认结果槽 (resultPending 原子门控)"| C1
    B5 --> C2
    C2 -->|"0xA2 速度 / 0xA8 位置 + 软限位保护"| C3
```

---

## 三、核心技术难点与工程实现细节

### 3.1 RK3588S NPU 跟踪算法选型与四阶段实机基准演进

原 Windows 端使用 RTX 4060 TensorRT 运行 `MixFormerV2-Base`（12–16 ms / 45–60 FPS），但 RK3588S NPU 属于 **CNN 优势型 6 TOPS INT8（FP16 约 1.5 TFLOPS）** 芯片，对宽通道 Vision Transformer 的自注意力（`Softmax` / `MatMul`）与高频 `LayerNorm` 带宽消耗极为敏感。本项目通过四轮真实板端部署与逐层性能剖析（`RKNN_QUERY_PERF_DETAIL`）完成最优工程收敛：

| 阶段 | 模型架构 | 精度 / 体积 | NPU 核心 | RK3588S 实测单帧耗时 | 实测帧率 | 实机结论与工程取舍 |
|---|---|---|---|---|---|---|
| 阶段 1 | MixFormerV2-Base (`128×288`, 86M, 12层 ViT) | FP16 / 120.6 MB | `012` | 245.0 ms | 4.1 FPS | 精度极高，但算力超载，完全无法闭环 |
| 阶段 2 | MixFormerV2-Small (`112×224`, 16.2M, 4层 ViT) | FP16 / ~31 MB | `012` | ~60+ ms | 13–15 FPS | 隐藏维度仍为 768 且每帧重算 3 图，滞后明显 |
| 阶段 3 | AsymViT-LiteBN (`128/256` 双图缓存, 4.19M) | FP16 / 13.7 MB | `01` (最优) | `mean=34.02 ms` (`p50=34.11`) | 29.4 FPS | 逐层 perf 确认 0 CPU 回退，但 8 层 `exSDPAttention` 物理底线 ~34 ms，60 FPS 画面下仍有 2–3 帧拖尾，且 16×16 裸头抖框 |
| **阶段 4（定稿）** | **NanoTrack v2（MobileNetV3-Small 三段拆分）** | **FP16 / 2.67 MB** | **`0` (最优)** | **`p50=15.33 ms` / `mean=16.72 ms` / `min=9.71 ms`** | **59.8 FPS** | **跑满 60 FPS 相机、零明显延迟、配合三层防抖后框极稳，选定为纯净版最终方案** |

**NPU 分核实测发现（可作为面试亮点）**：
- `NanoTrack v2` 三个模型合计仅 `2.67 MB`（`backbone_127` 1.00 MB / `backbone_255` 1.04 MB / `head` 0.63 MB），实测单核 `core=0`（`16.72 ms`）优于双核 `core=01`（`18.00 ms`）与三核 `core=012`（`18.16 ms`），原因在于轻量 MobileNetV3 计算密度低，多核切分引入的核间同步开销大于并行收益；
- 相比 `AsymViT-LiteBN`（4.19M）双核 `01` 最优，不同算量模型在 RK3588 三核 NPU 上的最优核数必须通过板端实测确定，而非盲目全开三核。

### 3.2 零 OpenCV 纯 C++14 推理管线与三层零滞后防抖算法

1. **零 OpenCV 端侧预处理与数值一致性**（[`src/tracking/nanotrack_tracker.cpp`](../src/tracking/nanotrack_tracker.cpp)）：
   - 剔除板端 OpenCV 依赖以缩减体积和消除 ABI 耦合，纯 C++14 手写 `computeBgrChannelAverage` 与 `extractNanoTrackSubwindowBgrNchw`：支持 `RGB → BGR` 在拷贝期融合转换、越界通道均值填充及 **11-bit 定点中心对齐双线性缩放**（复现 `cv::resize(..., INTER_LINEAR)` 算术逻辑）；
   - 在真实无人机序列 `video02`（83 帧）上与官方 Python + `cv2.resize` + ONNXRuntime 对拍：前 13 帧逐帧误差仅 **`0.004–0.049 px`**，全序列平均 GT IoU **`0.7442 vs 0.7465`**。
2. **RKNN 三模型自动布局适配**（[`src/tracking/nanotrack_rknn_session.cpp`](../src/tracking/nanotrack_rknn_session.cpp)）：
   - 独立维护 3 个 `rknn_context`（`backbone_127` 初始化单次运行、`backbone_255` 与 `head` 逐帧运行）；
   - 自动探测各输入/输出张量 `rknn_tensor_attr.fmt`（实机 `head` 的 48 通道特征输入自动识别为 `NHWC [1,8,8,48]` / `[1,16,16,48]`，输出识别为 `NCHW`），动态完成 4D `NCHW ↔ NHWC` 适配；转换脚本 [`ports/rk3588/convert_nanotrack_rknn.py`](../ports/rk3588/convert_nanotrack_rknn.py) 不配置全局 `mean/std`，保护非图像特征图与原始 `[0..255]` 输入语义。
3. **根治 16×16 粗网格 60 FPS 高频抖框的三层防抖设计**：
   - **问题根因**：`NanoTrack v2` 原版使用 `16×16` 粗网格硬 `argmax` 解码且 `(cx, cy)` 无任何平滑、尺度学习率 `LR=0.385` 按 25 FPS 标定；在 60 FPS 下目标位于两格边界时，1 bit 噪声会导致 `argmax` 60 Hz 反复跳格与裁剪框呼吸抖动。
   - **解决方案**：
     1. **3×3 峰值邻域亚格软解码**（零时间延迟）：对峰值 3×3 邻域内高分候选格做指数加权期望 `w = exp((pscore - bestPscore) * 20)`，将离散跳格转化为连续坐标；
     2. **60 FPS 尺度稳态化**：尺度学习率降至 `LR = 0.12`，置信度 `< 0.55` 时冻结尺度更新，并在内部裁剪中心加入 `1.2 px` 防 `floor()` 翻转微死区；
     3. **自适应 One-Euro 滤波器**：位置（`minCutoff=1.6 Hz, beta=0.04`）与宽高（`minCutoff=0.5 Hz, beta=0.005`）独立滤波——目标静止时强力抑制高频微抖，目标加速时截止频率随速度线性放开，兼顾稳态精度与动态响应（支持环境变量实时免重编译微调）。
   - **本地 A/B 实测收益（`video02` 运动序列 + 60 Hz 噪声静帧）**：
     - 静止位置抖动标准差：`0.501 px → 0.044 px`（**降低 11.4×**）
     - 运动中心高频抖动（二阶 jerk）：`2.827 px → 0.861 px`（**降低 3.3×**）
     - 运动宽高呼吸抖动：`1.325 px → 0.052 px`（**降低 25.5×**）
     - 运动目标平均 GT IoU：`0.7453 → 0.7509`（不降反升，无拖尾退化）。

### 3.3 RK3588 FFmpeg 硬件解码与色彩转换排障

- 在香橙派实机联调 RTSP 1080p 视频流时，原 `sws_scale` 输出 `AV_PIX_FMT_BGRA` 触发 Rockchip 定制 `libswscale` / `rga_api 1.9.3` 报错（`Invalid data found when processing input`，因 1080 高度非 16 对齐及用户态 `QImage` 缓冲限制）。
- **修复方案**（[`src/camerastream.cpp`](../src/camerastream.cpp)）：主路径改为 `AV_PIX_FMT_RGB24 → QImage::Format_RGB888`（同时与下游视觉跟踪零额外色彩拷贝），增加 `AV_PIX_FMT_FLAG_HWACCEL` 硬件帧 `av_hwframe_transfer_data` 自动回读，并内置纯 C++ `NV12 / YUV420P` 兜底转换器；实机稳定流畅播放 1080p 实时流且无明显视频延迟。

### 3.4 双轴伺服通信、视觉 PID 闭环与安全保护机制

- **通信协议与抗积压调度**（[`src/link.cpp`](../src/link.cpp), [`src/protocol.cpp`](../src/protocol.cpp), [`src/discovery.cpp`](../src/discovery.cpp)）：
  - 实现 MHF `A5 5A PORT LEN [3E 电机帧] CHECK` 双通道二进制协议解析与校验，完整保留异常/半包原始字节日志；
  - 实时跟瞄指令走 `sendRealtime` 单槽覆盖队列（网络忙时只发最新双轴速度帧，绝不积压陈旧指令），普通控制与急停命令高优先级抢占；
  - 实机与 STM32F405 双轴主控联调确认：**50 ms 周期轮询（`0x92/0x9C/0x9A`）单次往返 ~5 ms、0 丢包**，支持 `0xC0/0xC1` 电机内环 RAM PI 参数在线读取、写入与断电重上电一键恢复（[`src/motorpipanel.cpp`](../src/motorpipanel.cpp)）。
- **巡航保持型视觉像素 PID**（[`src/tracking/followcontroller.cpp`](../src/tracking/followcontroller.cpp)）：
  - 40 Hz `Qt::PreciseTimer` 闭环，误差统一归一化至 `1920×1080` 参考像素，支持以同轴标定点（如 `1065, 540 @ 10X`）替代画面中心作为瞄准基准；
  - 速度跟瞄模式下分离巡航积分与死区抑制（进死区保留巡航积分防低速匀速目标刹停落入静摩擦），引入大误差/快速逼近门控（`sprintTaper / closingTaper`）与反向越界快速衰减防过冲，D 项仅在新图像帧到达时更新并经一阶低通滤波。
- **纵深硬件安全防线**：
  - 跟踪置信度迟滞门控（`< 0.45` 立刻暂停 PID、`>= 0.55` 恢复）、相机帧超时（350 ms）与跟踪超时自适应停轴、人工接管/失焦/断线自动取消跟瞄、双轴软限位拦截、正常断开或退出前先关 650 信标光并下发双轴 `0x81` 停止且排空缓冲后再退出。

### 3.5 可重复交叉编译与自动化发布门禁

- **全链路一键交付**（[`ports/rk3588/pack-main.py`](../ports/rk3588/pack-main.py), [`ports/rk3588/build-main.sh`](../ports/rk3588/build-main.sh), [`deploy.ps1`](../deploy.ps1)）：
  - Windows 端使用 Qt `moc/rcc` 预生成元对象与资源文件并生成全源文件 `SHA256` 清单（`manifest.json`），杜绝“改代码忘打包”；
  - Ubuntu VM 端基于 Debian 11 Sysroot 交叉编译主程序 `MHF_GimbalQt` 及板端 NPU 测速工具 `bench_nanotrack_rknn`，强制门禁检查 `AArch64` ELF、`GLIBC <= 2.31`、`GLIBCXX <= 3.4.28` 与 `DT_NEEDED`；
  - 自动 SSH 推送至香橙派时间戳目录，执行远端 `sha256sum -c` 与 `ldd` 零 `not found` 校验，并原子更新 `~/MHF_current` 软链接以配合桌面快捷方式一键启动。

---

## 四、验证现状、已知局限与后续演进（实事求是）

### 4.1 已验证清单

| 验证类别 | 项目 | 验证环境与结果 |
|---|---|---|
| **实机已验证** | 双轴转台 TCP 通信、遥测、使能高亮、速度/位置控制、零点标定与复位、内环 PI、650 信标光、相机光学变倍 | Orange Pi 5 RK3588S + STM32F405 + 真实转台与相机，RTT ~5 ms、0 丢包，全部功能正常 |
| **实机已验证** | RTSP 1080p 视频流播放（`h264_rkmpp` + `RGB24`） | Orange Pi 5 实机，画面流畅无明显延迟 |
| **实机已验证** | NanoTrack v2 三段拆分 RKNN NPU 推理与三层防抖 | Orange Pi 5 实机，`core=0` 测速 `p50=15.33 ms / 59.8 FPS`，实机框选跟踪流畅且稳定 |
| **本地已验证** | 全量 6 项自动化回归测试（`tests/check_full_port.cpp`） | Windows MSVC Release，6/6 通过（TCP 回环、50 帧视频回放、模型缺失降级、凭据隐私/F3 搜索、偏好持久化、NanoTrack v2 与 One-Euro 滤波） |
| **本地已验证** | NanoTrack v2 零 OpenCV C++ vs 官方 Python+ORT 对拍 & 防抖 A/B 测试 | `video02` 83 帧 + 60 Hz 噪声静帧，精度一致且抖动大幅下降 |

### 4.2 已知局限与后续架构演进方向

1. **目标丢失后的重捕获能力较弱（已知算法边界）**：
   - `NanoTrack v2` 属于纯 CNN 固定模板 Siamese 局部窗口跟踪器，连续跟踪稳态极佳，但目标发生**长时间完全遮挡或高速移出搜索窗**后难以自主重新找回（重捕获能力明显弱于 `MixFormerV2` 等全局 Transformer 模型）。
   - **后续优化方向**：在 RK3588S 空闲的另外 2 个 NPU 核心（`core=1/2`）上并行部署超轻量目标检测器（如 INT8 `YOLOv8n` / `PicoDet`）构成 **「60 FPS NanoTrack v2 主跟踪 + 低频异步检测重捕获」** 的检跟融合架构，兼顾 60 FPS 闭环速度与丢失自恢复能力。
2. **进一步压低预处理与输入拷贝开销（可选优化）**：
   - 当前 `backbone_255` 以 `FLOAT32` 传入 `rknn_inputs_set`，若需进一步将 `15.3 ms` 压向 `6–8 ms`，可将 `extractNanoTrackSubwindow` 改为直出 `NHWC UINT8` 并结合 RKNN 零拷贝 API（`rknn_create_mem` / `rknn_set_io_mem`）。
3. **Linux 串口模式按需启用**：
   - 交叉编译脚本已支持自动探测 `Qt5SerialPort`；当前实机转台走以太网 TCP，无需串口库即可运行，如需 USB/TTL 串口直连仅需同步板端 `libqt5serialport5-dev` 后重编即可自动启用。

---

## 五、工程核心文件清单（纯净版 NanoTrack v2）

```text
MHF_GimbalQt_RK3588/
├── MHF_GimbalQt.pro                     # Qt5 跨平台工程文件（Windows / Linux 共用）
├── deploy.ps1                           # Windows 一键哈希校验 -> VM 编译 -> 香橙派部署脚本
├── theme.qrc / theme.qss                # 暗色半透明悬浮控制栏样式与摇杆资源
├── docs/
│   ├── RK3588_DEPLOY_AND_RKNN_GUIDE.md  # 部署、模型转换与实机操作手册
│   └── RK3588_PROJECT_TECHNICAL_DOSSIER.md # 本技术与简历整理文档
├── firmware_reference/                  # STM32F405 通道封包与 UDP 发现协议参考头文件
├── ports/rk3588/
│   ├── pack-main.py                     # Windows 预生成 moc/rcc + 源码 SHA256 清单打包
│   ├── rk-cxx.sh / build-main.sh        # Debian 11 Sysroot 交叉编译 + ELF/GLIBC/ldd 门禁
│   ├── setup_rknn_on_vm.sh              # Ubuntu VM RKNN Toolkit2 2.3.0 与板端头文件/库同步
│   ├── convert_nanotrack_rknn.py        # NanoTrack v2 三图 FP16 转换 + 串联数值一致性校验
│   └── bench_nanotrack_rknn.cpp         # 板端纯 C++ NPU 分核（0 / 01 / 012）性能基准工具
├── src/
│   ├── main.cpp / mainwindow.{h,cpp}    # 主界面、三页导航、遥测、视觉 PID 调度与安全停轴
│   ├── link.{h,cpp} / protocol.{h,cpp}  # TCP/串口传输（单槽实时队列）与 MHF A5 5A 协议编解码
│   ├── discovery.{h,cpp}                # UDP 39099 主控自动发现
│   ├── motorpipanel.{h,cpp}             # 电机内环 RAM PI 参数读取/写入/预设一键恢复
│   ├── camerastream.{h,cpp}             # FFmpeg RTSP(h264_rkmpp) / 本地回放与色彩转换兜底
│   ├── videocanvas.{h,cpp}              # 视频渲染、鼠标框选与同轴标定点坐标反算
│   ├── camerazoomcontroller.{h,cpp}     # 相机 HAPI HTTP 1–30X 串行光学变倍控制
│   └── tracking/
│       ├── followcontroller.{h,cpp}     # 40 Hz 双轴巡航保持型视觉像素 PID 控制器
│       ├── nanotrack_inference_engine.h # 推理后端抽象接口
│       ├── nanotrack_tracker.{h,cpp}    # 零 OpenCV 预处理 + 3x3 软解码 + One-Euro 防抖 + 丢靶策略
│       ├── nanotrack_rknn_session.{h,cpp} # RKNN 2.3.0 三模型 NPU 推理会话（自动 NHWC/NCHW）
│       └── trackingworker.{h,cpp}       # 独立跟踪线程（单帧覆盖 + 代号隔离 + 非阻塞结果传递）
└── tests/
    └── check_full_port.{pro,cpp}        # 6 项本地自动化回归测试套件
```

---

## 六、简历项目撰写参考（可直接微调使用）

### 6.1 精简版（适合 1 页简历，4 条 STAR 亮点）

**基于 RK3588S 的嵌入式双轴光电转台实时视觉跟瞄系统（C++14 / Qt5 / RKNN / FFmpeg）**  
*项目职责：独立负责 ARM64 Linux 跨平台架构移植、RKNN NPU 跟踪模型选型部署、防抖控制算法及软硬件联调*

- **零 OpenCV 跨平台移植与自动化交叉编译流水线**：将原 Windows（TensorRT/CUDA + OpenCV）双轴光电转台上位机独立移植至 Orange Pi 5（RK3588S / Debian 11 ARM64）；搭建基于 Debian 11 Sysroot 的 `aarch64-linux-gnu-g++` 交叉编译与一键部署链，引入源码 SHA256、`GLIBC/GLIBCXX` 符号上限及板端 `ldd` 自动化门禁，实现板端零 OpenCV/Python/PyTorch 依赖运行。
- **端侧 NPU 跟踪模型实测选型与性能突破**：基于 `rknn-toolkit2 2.3.0` 与板端 `librknnrt.so` 实测对比 `MixFormerV2-Base`（245 ms / 4.1 FPS）、`MixFormerV2-Small`（60+ ms / 14 FPS）、`AsymViT-LiteBN`（34 ms / 29.4 FPS）与三段拆分 `NanoTrack v2`（总模型 2.67 MB），结合 `RKNN_QUERY_PERF_DETAIL` 逐层剖析与 NPU 分核压测（确认 1M CNN 单核优于多核同步），最终将单帧推理压至 **p50 15.33 ms（59.8 FPS）**，推理提速 **16×**，匹配 60 FPS 相机满帧闭环。
- **手写 11-bit 定点预处理与三层零滞后防抖算法**：针对 16×16 粗网格在 60 FPS 下的离散跳格与框呼吸问题，设计「3×3 峰值邻域亚格软解码 + 60 FPS 尺度稳态化（`LR=0.12` / 裁剪死区）+ 自适应 One-Euro 滤波」三层方案；83 帧真实序列对拍验证静止抖动降低 **11.4×**（0.501 → 0.044 px）、运动宽高抖动降低 **25.5×**（1.325 → 0.052 px）且 GT IoU 不降反升（0.7453 → 0.7509）。
- **低延迟视频管线与双轴视觉 PID 安全闭环**：解决 RK3588 FFmpeg `h264_rkmpp` 搭配 `libswscale/RGA` 在 1080p 下 BGRA 转换报错问题；接入 STM32F405 双轴主控 `A5 5A` 二进制通道协议（实测 RTT ~5 ms、0 丢包），采用单槽实时覆盖队列 + 40 Hz 巡航保持型视觉像素 PID + 置信度迟滞/超时/失焦/断连停轴保护，完成全链路实机验证。

### 6.2 面试高频深挖自查要点（提前准备）

1. **为什么放弃高精度的 MixFormerV2 改用 NanoTrack v2？怎么评价这个取舍？**  
   → 用真实四组 RK3588S 实测数据说话（245 ms → 60 ms → 34 ms → 15.3 ms），阐明闭环视觉伺服中**相位滞后比单帧离线 IoU 更致命**，并主动提出已知短板（NanoTrack v2 丢失重捕获弱）与后续 RK3588 剩余 NPU 核心并行跑轻量检测器的检跟融合方案。
2. **为什么 NanoTrack v2 在 RK3588 上单核（`core=0`）反而比三核（`core=012`）快？**  
   → `backbone_255` 仅 1.04 MB、`head` 仅 0.63 MB，单次前向计算量极小，3 核切分带来的任务分发、DMA 搬运与核间同步开销超过了并行计算收益（`16.72 ms vs 18.16 ms`）；而 4.19M 的 `AsymViT` 则是双核 `01` 最快（`34.02 ms`）。
3. **One-Euro 滤波和普通 EMA 低通滤波的区别是什么？为什么不用卡尔曼滤波？**  
   → 普通 EMA 截止频率固定，防抖必然带来高速滞后；One-Euro 根据一阶平滑速度 `|dx/dt|` 动态线性提升截止频率（`fc = minCutoff + beta * |dx|`），静止锁死微抖、快动即时放开，调参直观（仅 2 个物理量参数）且零模型动力学假设，比恒速卡尔曼更适应目标急停/变向；同时内部裁剪中心仍保持无滤波高响应，只在发布输出端滤波以防丢靶。
4. **怎么保证跨平台移植不引入视频或控制指令队列积压？**  
   → 三处“最新覆盖”解耦：`CameraStream` 单槽最新帧覆盖 + `TrackingWorker` 单待处理帧覆盖与 `generation` 代号防旧结果污染 + `Link::sendRealtime` 单槽覆盖仅发最新双轴速度帧。

---

## 七、直接发给 GPT 审查的建议提示词

你可以直接把本文件 `docs/RK3588_PROJECT_TECHNICAL_DOSSIER.md` 发给 GPT，附上下方提示词做简历和架构审查：

```text
请作为嵌入式视觉与机器人系统架构师 / 简历面试官，审查我上传的 RK3588S 双轴光电转台视觉跟瞄项目技术文档（RK3588_PROJECT_TECHNICAL_DOSSIER.md）：
1. 评估整体技术架构、算法选型演进逻辑、三层防抖设计与安全闭环是否存在工程漏洞或表述不严谨之处；
2. 针对我要投递的岗位（如：嵌入式视觉 / 机器人算法部署 / C++ 上位机与边缘推理），优化第六节的简历项目描述，使其更突出量化成果与工程深度；
3. 列出 5-8 个技术面试官最可能追问的尖锐问题，并帮我核对回答思路是否经得起源码与实测数据推敲。
```
