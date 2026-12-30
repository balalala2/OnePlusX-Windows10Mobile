/* rawio (Claude 2026-12-27): doc/ghi tho phan vung bang pread/pwrite 64-bit (dd cua TWRP doc tuan tu tu dau khi skip lon).
 * rawio r DEV OFF LEN OUT ; rawio w DEV PLAN  (moi dong PLAN: off len file_goc file_moi)
 * w: 1) doi chieu MOI doan voi file goc, lech thi thoat, chua ghi gi  2) ghi, fsync, xoa cache  3) doc lai doi chieu; lech thi tra lai goc */
#define _GNU_SOURCE
#define _FILE_OFFSET_BITS 64
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <fcntl.h>
#include <unistd.h>
#include <sys/ioctl.h>
#include <linux/fs.h>
typedef unsigned long long u64;
struct { u64 off, len; char *o, *n; } S[4096]; static int N;
static int rd(int f, void *b, u64 n, u64 o) { char *p = b; while (n) { ssize_t r = pread(f, p, n, o); if (r <= 0) return -1; p += r; o += r; n -= r; } return 0; }
static int wr(int f, void *b, u64 n, u64 o) { char *p = b; while (n) { ssize_t r = pwrite(f, p, n, o); if (r <= 0) return -1; p += r; o += r; n -= r; } return 0; }
static char *load(const char *f, u64 n) { char *b = malloc(n + 1); FILE *h = fopen(f, "rb"); if (!b || !h || fread(b, 1, n + 1, h) != n) { printf("FILE_LOI %s\n", f); exit(1); } fclose(h); return b; }
static int same(int f, int k) { int i; for (i = 0; i < N; i++) { char *b = malloc(S[i].len); if (rd(f, b, S[i].len, S[i].off) || memcmp(b, k ? S[i].n : S[i].o, S[i].len)) { printf("LECH doan %d\n", i); return 0; } free(b); } return 1; }
static int put(int f, int k) { int i, e = 0; for (i = 0; i < N; i++) if (wr(f, k ? S[i].n : S[i].o, S[i].len, S[i].off)) e = 1; if (fsync(f)) e = 1; sync(); ioctl(f, BLKFLSBUF, 0); posix_fadvise(f, 0, 0, POSIX_FADV_DONTNEED); return e; }
int main(int c, char **v) {
    setvbuf(stdout, 0, _IONBF, 0);
    if (c == 6 && v[1][0] == 'r') {
        u64 o = strtoull(v[3], 0, 10), n = strtoull(v[4], 0, 10); char *b = malloc(n); int f = open(v[2], O_RDONLY); FILE *h;
        if (f < 0 || !b || rd(f, b, n, o) || !(h = fopen(v[5], "wb")) || fwrite(b, 1, n, h) != n || fclose(h)) { puts("DOC_LOI"); return 1; }
        puts("DOC_OK"); return 0;
    }
    if (c == 4 && v[1][0] == 'w') {
        char a[256], b[256]; u64 o, n; FILE *h = fopen(v[3], "r"); int f;
        if (!h) { puts("PLAN_LOI"); return 1; }
        while (fscanf(h, "%llu %llu %255s %255s", &o, &n, a, b) == 4 && N < 4096) { S[N].off = o; S[N].len = n; S[N].o = load(a, n); S[N].n = load(b, n); N++; }
        f = open(v[2], O_RDWR); if (f < 0 || !N) { puts("MO_LOI"); return 1; }
        if (!same(f, 0)) { puts("SAI_GOC - chua ghi gi"); return 1; }
        puts("GOC_KHOP"); int e = put(f, 1); if (getenv("HONG")) wr(f, "xxxx", 4, S[0].off);
        if (!e && same(f, 1)) { printf("GHI_KHOP %d doan\n", N); return 0; }
        e = put(f, 0); puts(!e && same(f, 0) ? "DA_TRA_LAI" : "TRA_LAI_LOI"); return 1;
    }
    puts("sai tham so"); return 2;
}
