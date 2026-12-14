#!/usr/bin/env python3
"""
Zero-error arbitrary file transfer across two isolated processes via CPU cache.
Usage: python3 scripts/transfer.py <input_file> <output_file> [--send-cpu 0] [--recv-cpu 1] [--slot 58000]
"""
import argparse
import hashlib
import os
import subprocess
import sys
import tempfile
import time


def sha256_file(path: str) -> str:
    h = hashlib.sha256()
    with open(path, "rb") as f:
        for chunk in iter(lambda: f.read(1 << 20), b""):
            h.update(chunk)
    return h.hexdigest()


def main() -> int:
    ap = argparse.ArgumentParser(description="Zero-error cross-core CPU cache file transfer")
    ap.add_argument("input_file", help="Source file to transmit")
    ap.add_argument("output_file", help="Destination path for decoded file")
    ap.add_argument("--send-cpu", type=int, default=0, help="CPU core ID for sender (default: 0)")
    ap.add_argument("--recv-cpu", type=int, default=1, help="CPU core ID for receiver (default: 1)")
    ap.add_argument("--slot", type=int, default=58000, help="Slot length in TSC cycles (default: 58000)")
    args = ap.parse_args()

    root = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
    cc_wire = os.path.join(root, "build", "cc_wire")
    rs_codec = os.path.join(root, "build", "rs_codec")
    if not (os.path.exists(cc_wire) and os.path.exists(rs_codec)):
        subprocess.check_call(["make", "-C", root, "all"])

    orig_sz = os.path.getsize(args.input_file)
    with tempfile.TemporaryDirectory() as td:
        enc_path = os.path.join(td, "encoded.bin")
        rx_path = os.path.join(td, "received.bin")

        subprocess.check_call([rs_codec, "encode", args.input_file, enc_path])
        enc_sz = os.path.getsize(enc_path)

        now = int(subprocess.check_output([cc_wire, "now"]).strip())
        t0 = now + 350_000_000  # ~150 ms startup sync

        t_start = time.time()
        p_s = subprocess.Popen([cc_wire, "send", str(args.send_cpu), str(t0), str(args.slot), enc_path])
        p_r = subprocess.Popen([cc_wire, "recv", str(args.recv_cpu), str(t0), str(args.slot), str(enc_sz), rx_path])
        rc_r = p_r.wait()
        rc_s = p_s.wait()
        wall_dt = max(time.time() - t_start, 1e-6)
        if rc_s != 0 or rc_r != 0:
            print(f"Transfer process error: send={rc_s}, recv={rc_r}", file=sys.stderr)
            return 1

        rc_dec = subprocess.call([rs_codec, "decode", rx_path, args.output_file, str(orig_sz)])

    sha_in = sha256_file(args.input_file)
    sha_out = sha256_file(args.output_file)
    matched = (sha_in == sha_out) and (rc_dec == 0)

    print("=== cache-wire transfer summary ===")
    print(f"Payload:      {orig_sz:,} bytes ({orig_sz * 8:,} bits)")
    print(f"Wire bytes:   {enc_sz:,} bytes (RS(255,191) + global interleaving)")
    print(f"Wall time:    {wall_dt:.2f} s (includes ~0.15 s startup sync)")
    print(f"Net goodput:  {orig_sz * 8 / wall_dt / 1e6:.2f} Mbps ({orig_sz / wall_dt / 1e3:.1f} KB/s)")
    print(f"SHA-256 in:   {sha_in}")
    print(f"SHA-256 out:  {sha_out}")
    print(f"Match:        {'PASS (bit-exact)' if matched else 'FAIL'}")
    return 0 if matched else 1


if __name__ == "__main__":
    sys.exit(main())
