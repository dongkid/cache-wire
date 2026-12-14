/*
 * cc_wire.c - High-speed cross-core CPU cache covert channel
 *
 * Architecture:
 *   - Two independent processes pinned to different physical cores (CPU_SEND, CPU_RECV).
 *   - Zero writable shared memory, pipes, sockets, or IPC. Only maps 32 read-only 4 KB
 *     pages of a shared system library (e.g., libc.so.6) with PROT_READ | MAP_SHARED.
 *   - 32 pages < 64-entry L1 dTLB -> avoids L1 dTLB thrashing.
 *   - 2 Banks x 128 cache lines (8 lines/page, 512 B stride + set jitter) = 16 KB < L1D.
 *   - Ping-Pong double buffering: while Sender flushes Bank (k & 1), Receiver probes
 *     and auto-primes Bank ((k - 1) & 1) simultaneously.
 *   - Built-in 64-slot calibration preamble for automatic hit/miss threshold detection.
 *
 * License: MIT
 */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <sched.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>
#include <x86intrin.h>

#define BANK_BITS  128
#define BANK_U64   2
#define PRE_SLOTS  64
#define NUM_PAGES  32

static inline uint64_t rdtsc_begin(void) {
    _mm_lfence();
    uint64_t t = __rdtsc();
    _mm_lfence();
    return t;
}

static inline uint64_t rdtsc_end(void) {
    unsigned int aux;
    uint64_t t = __rdtscp(&aux);
    _mm_lfence();
    return t;
}

static inline void flush_line(const void *p) {
#ifdef __CLFLUSHOPT__
    _mm_clflushopt((void *)p);
#else
    _mm_clflush(p);
#endif
}

static inline void flush_fence(void) {
#ifdef __CLFLUSHOPT__
    _mm_sfence();
#else
    _mm_mfence();
#endif
}

static void pin_cpu(int cpu) {
    cpu_set_t set;
    CPU_ZERO(&set);
    CPU_SET(cpu, &set);
    if (sched_setaffinity(0, sizeof(set), &set) != 0) {
        perror("sched_setaffinity");
    }
}

static volatile uint8_t *map_carrier(const char *custom_path) {
    const char *candidates[] = {
        custom_path,
        "/usr/lib/x86_64-linux-gnu/libc.so.6",
        "/lib/x86_64-linux-gnu/libc.so.6",
        "/lib64/libc.so.6",
        "/usr/lib/libc.so.6",
        NULL
    };
    int fd = -1;
    const char *chosen = NULL;
    for (int i = 0; candidates[i] != NULL || i == 0; i++) {
        if (candidates[i] == NULL) continue;
        fd = open(candidates[i], O_RDONLY);
        if (fd >= 0) {
            chosen = candidates[i];
            break;
        }
    }
    if (fd < 0) {
        fprintf(stderr, "error: could not open read-only carrier file (try passing CARRIER env var)\n");
        exit(1);
    }
    (void)chosen;
    volatile uint8_t *p = mmap(NULL, NUM_PAGES * 4096, PROT_READ, MAP_SHARED, fd, 0);
    close(fd);
    if (p == MAP_FAILED) {
        perror("mmap");
        exit(1);
    }
    return p;
}

/*
 * Map (bank, i) to 32 distinct 4 KB pages (16 pages/bank, 8 lines/page, 512 B stride).
 * Set jitter distributes lines evenly across L1D sets to avoid conflict misses.
 */
static inline const volatile uint8_t *line_ptr(const volatile uint8_t *base, int bank, int i) {
    int page = bank * 16 + (i >> 3);
    int slot_in_page = i & 7;
    int set_jitter = (page & 3) * 64;
    return base + (size_t)page * 4096 + (size_t)slot_in_page * 512 + (size_t)set_jitter;
}

static void usage(const char *prog) {
    fprintf(stderr,
            "Usage:\n"
            "  %s now\n"
            "  %s send <cpu> <t0> <slot_cycles> <input_file>\n"
            "  %s recv <cpu> <t0> <slot_cycles> <num_bytes> <output_file>\n"
            "Env:\n"
            "  CARRIER=/path/to/readonly/file  (default: system libc.so.6)\n",
            prog, prog, prog);
}

int main(int argc, char **argv) {
    if (argc < 2) {
        usage(argv[0]);
        return 1;
    }
    if (strcmp(argv[1], "now") == 0) {
        printf("%lu\n", (unsigned long)rdtsc_begin());
        return 0;
    }

    const char *carrier_env = getenv("CARRIER");
    volatile uint8_t *base = map_carrier(carrier_env);
    const volatile uint8_t *ptrs[2][BANK_BITS];
    uint8_t sink = 0;
    for (int b = 0; b < 2; b++) {
        for (int i = 0; i < BANK_BITS; i++) {
            ptrs[b][i] = line_ptr(base, b, i);
            sink ^= *ptrs[b][i];
        }
    }
    (void)sink;

    /* Coprime stride 37 across 0..127 to defeat L1/L2 stride prefetchers */
    uint8_t perm[BANK_BITS];
    for (int i = 0; i < BANK_BITS; i++) {
        perm[i] = (uint8_t)((i * 37) & 127);
    }

    if (strcmp(argv[1], "send") == 0) {
        if (argc < 6) {
            usage(argv[0]);
            return 1;
        }
        int cpu = atoi(argv[2]);
        uint64_t t0 = strtoull(argv[3], NULL, 10);
        uint64_t slot = strtoull(argv[4], NULL, 10);
        const char *ipath = argv[5];

        pin_cpu(cpu);
        FILE *f = fopen(ipath, "rb");
        if (!f) {
            perror("fopen input");
            return 1;
        }
        fseek(f, 0, SEEK_END);
        long fsz = ftell(f);
        if (fsz < 0) {
            perror("ftell");
            fclose(f);
            return 1;
        }
        size_t sz = (size_t)fsz;
        fseek(f, 0, SEEK_SET);

        size_t nslots = (sz + 15) / 16;
        uint64_t *data = calloc(nslots ? nslots * BANK_U64 : BANK_U64, sizeof(uint64_t));
        if (!data) {
            perror("calloc");
            fclose(f);
            return 1;
        }
        if (sz > 0 && fread(data, 1, sz, f) != sz) {
            perror("fread");
            free(data);
            fclose(f);
            return 1;
        }
        fclose(f);

        uint64_t late = 0;
        size_t total_slots = PRE_SLOTS + nslots;
        for (size_t k = 0; k < total_slots; k++) {
            uint64_t start = t0 + (uint64_t)k * slot;
            uint64_t now = rdtsc_begin();
            if (now > start + slot / 2) late++;
            while (now < start) now = rdtsc_begin();

            int bank = (int)(k & 1);
            uint64_t w0, w1;
            if (k < PRE_SLOTS) {
                uint64_t pat = (k & 1) ? 0xAAAAAAAAAAAAAAAAULL : 0x5555555555555555ULL;
                w0 = w1 = pat;
            } else {
                const uint64_t *src = data + (k - PRE_SLOTS) * BANK_U64;
                w0 = src[0];
                w1 = src[1];
            }

            while (w0) {
                int bit = __builtin_ctzll(w0);
                flush_line((const void *)ptrs[bank][bit]);
                w0 &= (w0 - 1);
            }
            while (w1) {
                int bit = __builtin_ctzll(w1);
                flush_line((const void *)ptrs[bank][64 + bit]);
                w1 &= (w1 - 1);
            }
            flush_fence();
        }
        fprintf(stderr, "[send] slots=%zu late=%lu\n", total_slots, (unsigned long)late);
        free(data);
        return 0;
    }

    if (strcmp(argv[1], "recv") == 0) {
        if (argc < 7) {
            usage(argv[0]);
            return 1;
        }
        int cpu = atoi(argv[2]);
        uint64_t t0 = strtoull(argv[3], NULL, 10);
        uint64_t slot = strtoull(argv[4], NULL, 10);
        size_t out_bytes = strtoull(argv[5], NULL, 10);
        const char *opath = argv[6];

        pin_cpu(cpu);
        size_t nslots = (out_bytes + 15) / 16;
        uint64_t *out = calloc(nslots ? nslots * BANK_U64 : BANK_U64, sizeof(uint64_t));
        if (!out) {
            perror("calloc");
            return 1;
        }

        /* Initial prime of both banks into Receiver's L1D */
        uint8_t acc = 0;
        for (int b = 0; b < 2; b++) {
            for (int i = 0; i < BANK_BITS; i++) {
                acc ^= *ptrs[b][i];
            }
        }
        (void)acc;

        uint32_t h_hist[512] = {0};
        uint32_t m_hist[1024] = {0};
        int nh = 0, nm = 0;
        uint64_t th = 100;
        uint64_t late = 0;
        size_t total_slots = PRE_SLOTS + nslots;

        for (size_t k = 0; k < total_slots; k++) {
            uint64_t start = t0 + (uint64_t)(k + 1) * slot;
            uint64_t now = rdtsc_begin();
            if (now > start + slot / 2) late++;
            while (now < start) now = rdtsc_begin();

            int bank = (int)(k & 1);
            if (k < PRE_SLOTS) {
                uint64_t pat = (k & 1) ? 0xAAAAAAAAAAAAAAAAULL : 0x5555555555555555ULL;
                for (int idx = 0; idx < BANK_BITS; idx++) {
                    int i = perm[idx];
                    const volatile uint8_t *p = ptrs[bank][i];
                    uint64_t a = rdtsc_begin();
                    volatile uint8_t v = *p;
                    (void)v;
                    uint64_t b = rdtsc_end();
                    uint64_t dt = b - a;
                    if ((pat >> (i & 63)) & 1ULL) {
                        m_hist[dt < 1023 ? dt : 1023]++;
                        nm++;
                    } else {
                        h_hist[dt < 511 ? dt : 511]++;
                        nh++;
                    }
                }
                if (k == PRE_SLOTS - 1) {
                    int hp50 = 70, hp95 = 85, mp50 = 300, cum = 0;
                    for (int c = 0; c < 512; c++) {
                        cum += (int)h_hist[c];
                        if (cum >= nh / 2) { hp50 = c; break; }
                    }
                    cum = 0;
                    for (int c = 0; c < 512; c++) {
                        cum += (int)h_hist[c];
                        if (cum >= (nh * 95) / 100) { hp95 = c; break; }
                    }
                    cum = 0;
                    for (int c = 0; c < 1024; c++) {
                        cum += (int)m_hist[c];
                        if (cum >= nm / 2) { mp50 = c; break; }
                    }
                    th = (uint64_t)(hp95 + 20);
                    fprintf(stderr, "[recv] calib: hit p50=%d p95=%d | miss p50=%d -> th=%lu\n",
                            hp50, hp95, mp50, (unsigned long)th);
                }
            } else {
                uint64_t w0 = 0, w1 = 0;
                for (int idx = 0; idx < BANK_BITS; idx++) {
                    int i = perm[idx];
                    const volatile uint8_t *p = ptrs[bank][i];
                    uint64_t a = rdtsc_begin();
                    volatile uint8_t v = *p;
                    (void)v;
                    uint64_t b = rdtsc_end();
                    if ((b - a) > th) {
                        if (i < 64) w0 |= (1ULL << i);
                        else w1 |= (1ULL << (i - 64));
                    }
                }
                uint64_t *dst = out + (k - PRE_SLOTS) * BANK_U64;
                dst[0] = w0;
                dst[1] = w1;
            }
        }

        FILE *f = fopen(opath, "wb");
        if (!f) {
            perror("fopen output");
            free(out);
            return 1;
        }
        if (out_bytes > 0 && fwrite(out, 1, out_bytes, f) != out_bytes) {
            perror("fwrite");
            fclose(f);
            free(out);
            return 1;
        }
        fclose(f);
        fprintf(stderr, "[recv] slots=%zu late=%lu\n", total_slots, (unsigned long)late);
        free(out);
        return 0;
    }

    usage(argv[0]);
    return 1;
}
