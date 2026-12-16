# MHF_GimbalQt_RK3588 交叉编译、NanoTrack v2 RKNN 转换与实机操作指南

> **当前定稿状态**：完整双轴转台控制 + 1080p RTSP 视频拉流 + **纯净版 NanoTrack v2（RK3588S NPU FP16，三层零滞后防抖，实测 `p50=15.33 ms / 59.8 FPS`）** + 40 Hz 视觉像素 PID 闭环均已实机验证通过。

---

## 一、Windows 一键打包、交叉编译与部署

在 Windows PowerShell 中执行（修改源码后加 `-Pack` 自动重打 `MHF_GimbalQt-rk3588.tar` 与 `manifest.json`）：

```powershell
cd <project-root>

# 仅编译校验 ELF / GLIBC<=2.31 / GLIBCXX<=3.4.28（不上板）
.\deploy.ps1 -Pack -BuildOnly

# 完整交叉编译并部署至香橙派（自动 SHA256 + ldd 校验，并自动更新 ~/MHF_current）
.\deploy.ps1 -Pack
```

> 说明：目标地址保存在 gitignored 的 `build/local/deploy-targets.json` 中，也可通过 `-Vm user@ip -Board user@ip` 覆盖。

---

## 二、NanoTrack v2 三图 RKNN FP16 转换（Ubuntu 22.04 VM）

转换环境需安装 `rknn-toolkit2 == 2.3.0` 与 `onnx == 1.16.1`（可通过 `ports/rk3588/setup_rknn_on_vm.sh` 一键初始化）。

```bash
# 将本地 models/onnx/nanotrack_v2_*.onnx 与 ports/rk3588/convert_nanotrack_rknn.py 上传到 Ubuntu VM 后执行：
~/rknn-env/bin/python ~/convert_nanotrack_rknn.py \
  --onnx-dir ~/nanotrack_onnx \
  --out-dir ~/embedded/models

scp ~/embedded/models/nanotrack_v2_*.rknn orangepi@<BOARD_IP>:~/models/
```

本地归档目录 `models/`（已列入 `.gitignore` 不入 Git）包含 `models/onnx/`、`models/rknn/` 与 `models/SHA256SUMS.txt`；板端 `~/models/` 仅需以下 3 个文件（合计 ~2.67 MB）：
- `nanotrack_v2_backbone_127.rknn`（`[1,3,127,127] → [1,48,8,8]`，框选首帧运行 1 次）
- `nanotrack_v2_backbone_255.rknn`（`[1,3,255,255] → [1,48,16,16]`，逐帧运行）
- `nanotrack_v2_head.rknn`（`[1,48,8,8] + [1,48,16,16] → cls [1,2,16,16] + loc [1,4,16,16]`）

---

## 三、香橙派 RK3588S 实机运行、测速与环境变量微调

### 1. 锁定 NPU 高性能频段与基准测速
```bash
echo performance | sudo tee /sys/class/devfreq/fdab0000.npu/governor
~/MHF_current/bench_nanotrack_rknn ~/models
```

### 2. 启动上位机
- 方式 A：直接双击香橙派桌面 **`MHF_Gimbal`** 图标（指向 `~/MHF_current/MHF_GimbalQt`）；
- 方式 B：终端启动（支持实时调参，无需重编）：
  ```bash
  ~/MHF_current/MHF_GimbalQt
  ```

### 3. 可选运行时环境变量

| 环境变量 | 默认值 | 说明 |
|---|---|---|
| `MHF_RKNN_CORE_MASK` | `0` | NPU 核心选择（`0` / `1` / `2` / `01` / `012` / `auto`；实测单核 `0` 最快） |
| `MHF_NANOTRACK_DIR` | 自动搜索 `~/models` | 自定义 3 个 `.rknn` 模型所在目录 |
| `MHF_NANOTRACK_MIN_SCORE` | `0.45` | 低于该置信度暂停输出控制框与视觉 PID（恢复阈值自动 +0.10） |
| `MHF_NANOTRACK_LR` | `0.12` | 60 FPS 宽高更新学习率（越小宽高越稳） |
| `MHF_NANOTRACK_MIN_CUTOFF` | `1.6` | One-Euro 位置静止截止频率（Hz，越小越稳，越大越跟手） |
| `MHF_NANOTRACK_BETA` | `0.04` | One-Euro 速度增益（越大快动滞后越小） |
| `MHF_NANOTRACK_SMOOTH` | `1` | 设为 `0` 可关闭三层防抖恢复原版裸解码做 A/B 对照 |

---

## 四、上板安全联调顺序（断电重上电铁律）

1. **网络确认**：确认香橙派有线网卡静态 IP 为主控固件目标服务端地址（`192.168.1.100/24`），在「连接设置」监听端口 `9999`。
2. **电机内环 PI 保护**：每次断电重上电后，**先扶稳俯仰轴、暂不勾选「允许运动」**，连上主控后先点「一键应用已保存参数到 RAM」覆写电机 RAM 内环参数，再使能两轴。
3. **打开实时画面并框选目标**：先在「仅画面跟踪」下确认框稳且置信度正常。
4. **保守开启自动跟瞄**：确认行程安全并勾选「允许运动」后开启「自动跟瞄」，首次建议先用较低限速（如 `15°/s`）验证极性与方向无误，再按镜头倍率（1X / 10X 等）缩放调整视觉 PID 参数。
5. **安全停轴**：任何异常按 `Esc` 或点击顶部「停止两轴」立即急停并取消跟瞄；正常退出程序会自动先关 650 信标光并停轴。
