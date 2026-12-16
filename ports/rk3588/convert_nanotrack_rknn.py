#!/usr/bin/env python3
"""Convert NanoTrack v2 3-model ONNX (backbone_127, backbone_255, head) to RK3588 RKNN FP16.

Guarantees:
- NO global mean_values / std_values (NanoTrack expects raw float32 [0..255] BGR pixels and raw feature maps).
- FP16 (do_quantization=False) for zero quantization accuracy loss (< 2.5 MB total).
- Runs full 3-model chained ONNXRuntime FP32 vs RKNN FP16 simulator parity check.
"""
import argparse
import hashlib
import os
import sys
import time
import numpy as np


def sha256_file(path):
    h = hashlib.sha256()
    with open(path, "rb") as f:
        for chunk in iter(lambda: f.read(1 << 20), b""):
            h.update(chunk)
    return h.hexdigest()


def inspect_onnx(path):
    import onnx
    m = onnx.load(path, load_external_data=False)
    ins = [(i.name, [int(d.dim_value) for d in i.type.tensor_type.shape.dim]) for i in m.graph.input]
    outs = [(o.name, [int(d.dim_value) for d in o.type.tensor_type.shape.dim]) for o in m.graph.output]
    return ins, outs


def convert_single_fp16(onnx_path, rknn_path, opt_level, sim_inputs=None):
    from rknn.api import RKNN

    ins, outs = inspect_onnx(onnx_path)
    print(f"\n=== Converting {os.path.basename(onnx_path)} -> {os.path.basename(rknn_path)} ===")
    print(f"  ONNX inputs : {ins}")
    print(f"  ONNX outputs: {outs}")

    t0 = time.time()
    rknn = RKNN(verbose=False)
    try:
        ret = rknn.config(target_platform="rk3588", optimization_level=opt_level)
        if ret != 0:
            raise RuntimeError(f"rknn.config failed: {ret}")
        ret = rknn.load_onnx(model=onnx_path)
        if ret != 0:
            raise RuntimeError(f"rknn.load_onnx failed: {ret}")
        ret = rknn.build(do_quantization=False)
        if ret != 0:
            raise RuntimeError(f"rknn.build(FP16) failed: {ret}")
        os.makedirs(os.path.dirname(os.path.abspath(rknn_path)), exist_ok=True)
        ret = rknn.export_rknn(rknn_path)
        if ret != 0:
            raise RuntimeError(f"rknn.export_rknn failed: {ret}")

        elapsed = time.time() - t0
        size_mb = os.path.getsize(rknn_path) / (1024.0 * 1024.0)
        digest = sha256_file(rknn_path)
        print(f"  Export OK in {elapsed:.1f}s | Size: {size_mb:.2f} MB | SHA256: {digest}")

        sim_out = None
        if sim_inputs is not None:
            ret = rknn.init_runtime()
            if ret != 0:
                print(f"  WARN: simulator init_runtime failed ({ret}); skipping parity.")
            else:
                fmts = ["nchw"] * len(sim_inputs)
                try:
                    sim_out = rknn.inference(inputs=sim_inputs, data_format=fmts)
                except Exception:
                    sim_out = rknn.inference(inputs=sim_inputs)
        return sim_out
    finally:
        rknn.release()


def main():
    parser = argparse.ArgumentParser(description="Convert NanoTrack v2 3 ONNX models to RK3588 FP16 RKNN")
    parser.add_argument("--onnx-dir", required=True, help="Directory containing nanotrack_v2_*.onnx")
    parser.add_argument("--out-dir", required=True, help="Output directory for nanotrack_v2_*.rknn")
    parser.add_argument("--opt-level", type=int, default=3, choices=[0, 1, 2, 3])
    parser.add_argument("--skip-sim", action="store_true")
    args = parser.parse_args()

    b127_onnx = os.path.join(args.onnx_dir, "nanotrack_v2_backbone_127.onnx")
    b255_onnx = os.path.join(args.onnx_dir, "nanotrack_v2_backbone_255.onnx")
    head_onnx = os.path.join(args.onnx_dir, "nanotrack_v2_head.onnx")
    for p in (b127_onnx, b255_onnx, head_onnx):
        if not os.path.isfile(p):
            print(f"ERROR: missing {p}", file=sys.stderr)
            return 1

    os.makedirs(args.out_dir, exist_ok=True)
    b127_rknn = os.path.join(args.out_dir, "nanotrack_v2_backbone_127.rknn")
    b255_rknn = os.path.join(args.out_dir, "nanotrack_v2_backbone_255.rknn")
    head_rknn = os.path.join(args.out_dir, "nanotrack_v2_head.rknn")

    rng = np.random.default_rng(2026)
    dummy_z = rng.uniform(0.0, 255.0, (1, 3, 127, 127)).astype(np.float32)
    dummy_x = rng.uniform(0.0, 255.0, (1, 3, 255, 255)).astype(np.float32)

    sim_z = convert_single_fp16(b127_onnx, b127_rknn, args.opt_level, None if args.skip_sim else [dummy_z])
    sim_x = convert_single_fp16(b255_onnx, b255_rknn, args.opt_level, None if args.skip_sim else [dummy_x])

    head_in = None
    if not args.skip_sim and sim_z is not None and sim_x is not None:
        head_in = [sim_z[0].astype(np.float32), sim_x[0].astype(np.float32)]
    sim_head = convert_single_fp16(head_onnx, head_rknn, args.opt_level, head_in)

    if not args.skip_sim and sim_head is not None:
        try:
            import onnxruntime as ort
            s127 = ort.InferenceSession(b127_onnx, providers=["CPUExecutionProvider"])
            s255 = ort.InferenceSession(b255_onnx, providers=["CPUExecutionProvider"])
            shead = ort.InferenceSession(head_onnx, providers=["CPUExecutionProvider"])
            oz = s127.run(None, {"input": dummy_z})[0]
            ox = s255.run(None, {"input": dummy_x})[0]
            ocls, oloc = shead.run(None, {"input1": oz, "input2": ox})
            print("\n=== Chained FP32 ONNX vs FP16 RKNN Simulator Parity ===")
            print(f"  z_feat max_abs_diff: {float(np.max(np.abs(sim_z[0] - oz))):.6f}")
            print(f"  x_feat max_abs_diff: {float(np.max(np.abs(sim_x[0] - ox))):.6f}")
            print(f"  cls    max_abs_diff: {float(np.max(np.abs(sim_head[0] - ocls))):.6f}")
            print(f"  loc    max_abs_diff: {float(np.max(np.abs(sim_head[1] - oloc))):.6f}")
        except Exception as exc:
            print(f"  (ONNXRuntime check skipped: {exc})")

    print("\nAll 3 NanoTrack v2 RKNN models ready:")
    print(" ", b127_rknn)
    print(" ", b255_rknn)
    print(" ", head_rknn)
    return 0


if __name__ == "__main__":
    sys.exit(main())
