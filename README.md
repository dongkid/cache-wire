# cache-wire

A fast, **zero-error (4+ Mbps)** cross-core CPU cache covert channel in pure C — transmitting arbitrary files and the complete **6,570-frame (3:39, 126.14 Mbits) *Bad Apple!!*** across two isolated Linux processes on **different physical cores**, with **zero writable shared memory, pipes, sockets, or IPC**.

> **Disclaimer**: This repository is strictly for computer architecture education and microarchitectural security research.

## Highlights

- **Cross-Core (No SMT Sibling Required)**: Works across two separate physical cores (`Core 0 -> Core 1`) via read-only `mmap` of a shared system library (`libc.so.6`) + `clflushopt` cross-core cache invalidation + `rdtscp` timing.
- **4.05 Mbps Net Zero-Error Goodput**:
  - **128-bit Ping-Pong Double Buffering**: Sender flushes Bank B while Receiver probes Bank A simultaneously (100% overlap).
  - **Auto-Prime**: Receiver's timed reload automatically brings each line back into L1D, eliminating a separate prime loop.
  - **L1 dTLB Friendly**: Uses 32 × 4 KB pages (< 64-entry L1 dTLB), 8 lines/page (512 B stride + set jitter) to prevent dTLB thrashing and hardware prefetcher interference.
  - **Reed-Solomon `RS(255, 191)` + Global Byte Interleaving**: Repairs both random channel noise and OS scheduling preemption bursts down to **0.000000% BER (SHA-256 bit-exact)**.

## Experimental Results (Intel Xeon Platinum 8481C, Core 0 → Core 1)

### 1. Evolution Across 300 Frames (5,760,000 bits)

| Version | Channel Design | Raw Wire Rate | Raw BER | Post-FEC BER | Net Goodput | Time (300f) |
| :--- | :--- | :---: | :---: | :---: | :---: | :---: |
| v1 | 64-bit serial `clflush` (uncoded) | 1.22 Mbps | 1.40% | 1.40% | 1.22 Mbps | 4.73 s |
| v2 | 64-bit serial + `RS(255,175)` | 0.98 Mbps | 0.74% | **0.000000%** | 0.67 Mbps | 8.60 s |
| **v3 (`cache-wire`)** | **128-bit ping-pong `clflushopt` + `RS(255,191)`** | **5.62 Mbps** | **0.65%** | **0.000000%** | **4.21 Mbps** | **1.37 s** |

### 2. Full *Bad Apple!!* (6,570 Frames, 15.77 MB / 126,144,000 bits)

- **Transfer Time**: **31.15 s** (pure wire) | **RS Decode**: 11.05 s
- **Speed**: **5.41 Mbps** raw wire / **4.05 Mbps (506.2 KB/s)** net zero-error goodput
- **Error Correction**: 1,750,160 raw bit errors (1.039% BER) → **800,212 corrupted bytes repaired across all 82,555 RS blocks (0 uncorrectable)** → **0 / 126,144,000 bit errors**, `SHA-256` bit-exact match.

### Visual Proof

**Cross-Core Bimodal Separation & Raw Latency Contact Sheet (v1 uncoded vs. failed cross-core L1D Prime+Probe):**

![Cross-core cache latency sheet](assets/sheet.png)

**Uncoded (1.40% BER) vs. Reed-Solomon + Global Interleaving (0.00% BER, SHA-256 Exact Match):**

![FEC before vs after comparison](assets/fec_comparison.png)

## Quick Start (x86-64 Linux)

### 1. Build & Run Live Self-Test (512 KB Random File)

```bash
make
make test
```

`make test` compiles `build/cc_wire` and `build/rs_codec`, verifies the `RS(255,191)` codec, generates a 512 KB random binary file, transmits it live across `CPU 0 -> CPU 1` via CPU cache lines, and checks `SHA-256` bit-exact equality.

### 2. Transfer Any File Across Isolated Processes

```bash
# python3 scripts/transfer.py <input_file> <output_file> [--send-cpu 0] [--recv-cpu 1] [--slot 58000]
python3 scripts/transfer.py README.md /tmp/received.md --send-cpu 0 --recv-cpu 1 --slot 58000
```

> **Tuning tip**: `slot_cycles` defaults to `58000` (~23 µs on a ~2.2 GHz TSC). On faster CPUs (e.g., 3.5+ GHz TSC), increase `slot_cycles` proportionally (e.g., `75000`–`90000`) if you see high `late` counts or uncorrectable RS blocks.

### 3. Reproduce Full *Bad Apple!!* Transfer

Download `sender_bitmaps_with_preamble.u64` from [BH3GEI/bad-apple-cache-side-channel](https://github.com/BH3GEI/bad-apple-cache-side-channel/releases/tag/v1.0):

```bash
# Strip the 256-slot (2048-byte) preamble from the original bitmap
tail -c +2049 sender_bitmaps_with_preamble.u64 > full_6570f.bin

# Transmit all 15,768,000 bytes (6,570 frames) with zero errors over CPU cache
python3 scripts/transfer.py full_6570f.bin full_decoded.bin --send-cpu 0 --recv-cpu 1 --slot 58000

# Render to MP4 (requires numpy + ffmpeg)
python3 scripts/render_bad_apple.py full_decoded.bin bad_apple_decoded.mp4
```

## Acknowledgments

- Inspired by [BH3GEI/bad-apple-cache-side-channel](https://github.com/BH3GEI/bad-apple-cache-side-channel) (L1D Prime+Probe SMT demo) and classic microarchitectural covert-channel literature (*FLUSH+RELOAD*, USENIX Security 2014; *Streamline*, ASPLOS 2021).

## License

MIT License.
