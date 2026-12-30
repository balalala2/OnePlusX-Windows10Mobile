#define _FILE_OFFSET_BITS 64
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <fcntl.h>
#include <unistd.h>

static int read_full(int fd, void *buf, size_t n) {
    uint8_t *p = buf;
    size_t got = 0;
    while (got < n) {
        ssize_t r = read(fd, p + got, n - got);
        if (r == 0) return (got == 0) ? 0 : -1;
        if (r < 0) return -1;
        got += (size_t)r;
    }
    return 1;
}

int main(int argc, char **argv) {
    if (argc < 2) { fprintf(stderr, "Usage: %s <dev>\n", argv[0]); return 1; }
    int fd = open(argv[1], O_WRONLY);
    if (fd < 0) { perror("open"); return 1; }
    const size_t BS = 1048576;
    uint8_t *buf = malloc(BS);
    uint32_t hdr[2];
    uint32_t count = 0;
    while (1) {
        int rc = read_full(0, hdr, 8);
        if (rc == 0) break;
        if (rc < 0) { fprintf(stderr, "Short header\n"); return 2; }
        uint32_t idx = hdr[0], len = hdr[1];
        if (len > BS) { fprintf(stderr, "Bad len %u\n", len); return 3; }
        if (read_full(0, buf, len) != 1) { fprintf(stderr, "Short data for blk %u\n", idx); return 4; }
        off_t off = (off_t)idx * (off_t)BS;
        ssize_t w = pwrite(fd, buf, len, off);
        if (w != (ssize_t)len) { perror("pwrite"); return 5; }
        count++;
    }
    fsync(fd);
    close(fd);
    printf("Patched %u blocks cleanly!\n", count);
    return 0;
}
