/*
 * rs_codec.c - Reed-Solomon RS(255, 191) over GF(2^8) with Global Byte Interleaving
 *
 * Parameters:
 *   - Primitive polynomial: x^8 + x^4 + x^3 + x^2 + 1 (0x11d), FCR = 0
 *   - Block length N = 255 bytes, Payload K = 191 bytes, Parity = 64 bytes
 *   - Error correction capacity: up to T = 32 corrupted bytes per 255-byte block
 *   - Code rate: 191 / 255 = 74.9%
 *   - Global interleaving spreads OS scheduling bursts across all blocks.
 *
 * License: MIT
 */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define RS_N    255
#define RS_K    191
#define RS_T    32
#define RS_NSYM 64

static uint8_t gf_exp[512];
static uint8_t gf_log[256];
static uint8_t rs_gen[RS_NSYM + 1];

static void gf_init(void) {
    int x = 1;
    for (int i = 0; i < 255; i++) {
        gf_exp[i] = (uint8_t)x;
        gf_log[x] = (uint8_t)i;
        x <<= 1;
        if (x & 0x100) x ^= 0x11d;
    }
    for (int i = 255; i < 512; i++) {
        gf_exp[i] = gf_exp[i - 255];
    }
    gf_log[0] = 0;

    memset(rs_gen, 0, sizeof(rs_gen));
    rs_gen[0] = 1;
    for (int i = 0; i < RS_NSYM; i++) {
        uint8_t root = gf_exp[i];
        for (int j = i + 1; j > 0; j--) {
            uint8_t prev = rs_gen[j - 1];
            uint8_t prod = prev ? gf_exp[gf_log[prev] + gf_log[root]] : 0;
            rs_gen[j] ^= prod;
        }
    }
}

static inline uint8_t gf_mul(uint8_t a, uint8_t b) {
    return (a && b) ? gf_exp[gf_log[a] + gf_log[b]] : 0;
}

static inline uint8_t gf_inv(uint8_t a) {
    return gf_exp[255 - gf_log[a]];
}

static void rs_encode_block(const uint8_t data[RS_K], uint8_t out[RS_N]) {
    memcpy(out, data, RS_K);
    uint8_t rem[RS_NSYM];
    memset(rem, 0, RS_NSYM);
    for (int i = 0; i < RS_K; i++) {
        uint8_t fb = data[i] ^ rem[0];
        memmove(rem, rem + 1, RS_NSYM - 1);
        rem[RS_NSYM - 1] = 0;
        if (fb) {
            for (int j = 0; j < RS_NSYM; j++) {
                rem[j] ^= gf_mul(rs_gen[j + 1], fb);
            }
        }
    }
    memcpy(out + RS_K, rem, RS_NSYM);
}

/* Returns number of repaired bytes (>=0), or -1 if uncorrectable */
static int rs_decode_block(uint8_t cw[RS_N]) {
    uint8_t synd[RS_NSYM];
    int has_err = 0;
    for (int i = 0; i < RS_NSYM; i++) {
        uint8_t s = 0;
        uint8_t root = gf_exp[i];
        for (int j = 0; j < RS_N; j++) {
            s = gf_mul(s, root) ^ cw[j];
        }
        synd[i] = s;
        if (s) has_err = 1;
    }
    if (!has_err) return 0;

    /* Berlekamp-Massey */
    uint8_t C[RS_NSYM + 1] = {0};
    uint8_t B[RS_NSYM + 1] = {0};
    uint8_t T[RS_NSYM + 1];
    C[0] = 1;
    B[0] = 1;
    int L = 0, m = 1;
    uint8_t b = 1;

    for (int n = 0; n < RS_NSYM; n++) {
        uint8_t d = synd[n];
        for (int i = 1; i <= L; i++) {
            d ^= gf_mul(C[i], synd[n - i]);
        }
        if (d == 0) {
            m++;
        } else {
            memcpy(T, C, sizeof(C));
            uint8_t coef = gf_mul(d, gf_inv(b));
            for (int i = 0; i + m <= RS_NSYM; i++) {
                C[i + m] ^= gf_mul(coef, B[i]);
            }
            if (2 * L <= n) {
                L = n + 1 - L;
                memcpy(B, T, sizeof(B));
                b = d;
                m = 1;
            } else {
                m++;
            }
        }
    }
    if (L > RS_T) return -1;

    /* Chien search */
    int err_pos[RS_T];
    uint8_t err_xinv[RS_T];
    int nerr = 0;
    for (int i = 0; i < RS_N; i++) {
        int pow_idx = RS_N - 1 - i;
        uint8_t xinv = gf_exp[(255 - pow_idx) % 255];
        uint8_t eval = C[0];
        uint8_t xpow = xinv;
        for (int j = 1; j <= L; j++) {
            eval ^= gf_mul(C[j], xpow);
            xpow = gf_mul(xpow, xinv);
        }
        if (eval == 0) {
            if (nerr >= RS_T) return -1;
            err_pos[nerr] = i;
            err_xinv[nerr] = xinv;
            nerr++;
        }
    }
    if (nerr != L) return -1;

    /* Error evaluator Omega(x) */
    uint8_t omega[RS_NSYM] = {0};
    for (int i = 0; i < RS_NSYM; i++) {
        for (int j = 0; j <= L && i + j < RS_NSYM; j++) {
            omega[i + j] ^= gf_mul(synd[i], C[j]);
        }
    }

    /* Forney algorithm (FCR = 0) */
    for (int k = 0; k < nerr; k++) {
        uint8_t xinv = err_xinv[k];
        uint8_t x = gf_inv(xinv);
        uint8_t num = 0, xpow = 1;
        for (int j = 0; j < RS_NSYM; j++) {
            num ^= gf_mul(omega[j], xpow);
            xpow = gf_mul(xpow, xinv);
        }
        uint8_t den = 0;
        xpow = 1;
        for (int j = 1; j <= L; j += 2) {
            den ^= gf_mul(C[j], xpow);
            xpow = gf_mul(xpow, gf_mul(xinv, xinv));
        }
        if (den == 0) return -1;
        cw[err_pos[k]] ^= gf_mul(x, gf_mul(num, gf_inv(den)));
    }

    /* Verify all syndromes are zero */
    for (int i = 0; i < RS_NSYM; i++) {
        uint8_t s = 0;
        uint8_t root = gf_exp[i];
        for (int j = 0; j < RS_N; j++) {
            s = gf_mul(s, root) ^ cw[j];
        }
        if (s) return -1;
    }
    return nerr;
}

static void usage(const char *prog) {
    fprintf(stderr,
            "Usage:\n"
            "  %s selftest\n"
            "  %s encode <in_file> <out_file>\n"
            "  %s decode <in_file> <out_file> <orig_bytes>\n",
            prog, prog, prog);
}

int main(int argc, char **argv) {
    gf_init();
    if (argc < 2) {
        usage(argv[0]);
        return 1;
    }

    if (strcmp(argv[1], "selftest") == 0) {
        uint8_t data[RS_K], cw[RS_N], orig[RS_N];
        for (int i = 0; i < RS_K; i++) data[i] = (uint8_t)((i * 37 + 11) & 0xff);
        rs_encode_block(data, cw);
        memcpy(orig, cw, RS_N);
        for (int e = 0; e < RS_T; e++) cw[e * 7 + 3] ^= (uint8_t)(0xA5 ^ e);
        int fixed = rs_decode_block(cw);
        int ok = (fixed == RS_T && memcmp(cw, orig, RS_N) == 0);
        printf("[rs_codec] selftest RS(%d,%d) t=%d: fixed=%d exact_match=%d\n",
               RS_N, RS_K, RS_T, fixed, ok);
        return ok ? 0 : 1;
    }

    if (strcmp(argv[1], "encode") == 0) {
        if (argc < 4) { usage(argv[0]); return 1; }
        FILE *fi = fopen(argv[2], "rb");
        if (!fi) { perror("fopen in"); return 1; }
        fseek(fi, 0, SEEK_END);
        long fsz = ftell(fi);
        if (fsz < 0) { perror("ftell"); fclose(fi); return 1; }
        size_t sz = (size_t)fsz;
        fseek(fi, 0, SEEK_SET);

        size_t nblocks = (sz + RS_K - 1) / RS_K;
        if (nblocks == 0) nblocks = 1;
        uint8_t *in = calloc(nblocks * RS_K, 1);
        if (!in) { perror("calloc"); fclose(fi); return 1; }
        if (sz > 0 && fread(in, 1, sz, fi) != sz) {
            perror("fread"); free(in); fclose(fi); return 1;
        }
        fclose(fi);

        uint8_t *enc = malloc(nblocks * RS_N);
        uint8_t *inter = malloc(nblocks * RS_N);
        if (!enc || !inter) { perror("malloc"); free(in); free(enc); free(inter); return 1; }

        for (size_t b = 0; b < nblocks; b++) {
            rs_encode_block(in + b * RS_K, enc + b * RS_N);
        }
        /* Global byte interleaving across all blocks */
        for (int j = 0; j < RS_N; j++) {
            for (size_t b = 0; b < nblocks; b++) {
                inter[(size_t)j * nblocks + b] = enc[b * RS_N + j];
            }
        }

        FILE *fo = fopen(argv[3], "wb");
        if (!fo) { perror("fopen out"); free(in); free(enc); free(inter); return 1; }
        size_t raw_out = nblocks * RS_N;
        size_t pad_out = ((raw_out + 15) / 16) * 16;
        fwrite(inter, 1, raw_out, fo);
        uint8_t z[16] = {0};
        if (pad_out > raw_out) fwrite(z, 1, pad_out - raw_out, fo);
        fclose(fo);

        fprintf(stderr, "[rs_encode] RS(%d,%d) %zu B -> %zu blocks -> %zu B\n",
                RS_N, RS_K, sz, nblocks, pad_out);
        free(in);
        free(enc);
        free(inter);
        return 0;
    }

    if (strcmp(argv[1], "decode") == 0) {
        if (argc < 5) { usage(argv[0]); return 1; }
        size_t orig_sz = strtoull(argv[4], NULL, 10);
        size_t nblocks = (orig_sz + RS_K - 1) / RS_K;
        if (nblocks == 0) nblocks = 1;

        FILE *fi = fopen(argv[2], "rb");
        if (!fi) { perror("fopen in"); return 1; }
        fseek(fi, 0, SEEK_END);
        long fsz = ftell(fi);
        if (fsz < 0) { perror("ftell"); fclose(fi); return 1; }
        size_t sz = (size_t)fsz;
        fseek(fi, 0, SEEK_SET);

        uint8_t *inter = malloc(sz ? sz : 1);
        if (!inter) { perror("malloc"); fclose(fi); return 1; }
        if (sz > 0 && fread(inter, 1, sz, fi) != sz) {
            perror("fread"); free(inter); fclose(fi); return 1;
        }
        fclose(fi);

        uint8_t *out = malloc(nblocks * RS_K);
        if (!out) { perror("malloc"); free(inter); return 1; }

        size_t ok_blocks = 0, fail_blocks = 0, total_bytes_fixed = 0;
        int max_err_in_ok = 0;
        uint8_t cw[RS_N];

        for (size_t b = 0; b < nblocks; b++) {
            for (int j = 0; j < RS_N; j++) {
                cw[j] = inter[(size_t)j * nblocks + b];
            }
            int res = rs_decode_block(cw);
            if (res >= 0) {
                ok_blocks++;
                total_bytes_fixed += (size_t)res;
                if (res > max_err_in_ok) max_err_in_ok = res;
            } else {
                fail_blocks++;
            }
            memcpy(out + b * RS_K, cw, RS_K);
        }

        FILE *fo = fopen(argv[3], "wb");
        if (!fo) { perror("fopen out"); free(inter); free(out); return 1; }
        if (orig_sz > 0 && fwrite(out, 1, orig_sz, fo) != orig_sz) {
            perror("fwrite"); fclose(fo); free(inter); free(out); return 1;
        }
        fclose(fo);

        fprintf(stderr, "[rs_decode] RS(%d,%d) blocks=%zu ok=%zu uncorrectable=%zu fixed_bytes=%zu max_err=%d/%d\n",
                RS_N, RS_K, nblocks, ok_blocks, fail_blocks, total_bytes_fixed, max_err_in_ok, RS_T);
        free(inter);
        free(out);
        return (fail_blocks == 0) ? 0 : 2;
    }

    usage(argv[0]);
    return 1;
}
