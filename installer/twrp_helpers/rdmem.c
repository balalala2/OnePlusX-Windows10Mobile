#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <fcntl.h>
#include <unistd.h>
#include <sys/syscall.h>
#include <sys/mman.h>

static uint32_t rd32(int fd, uint32_t addr) {
    uint32_t page = addr >> 12;
    uint32_t off  = addr & 0xfff;
    void *p = (void *)syscall(SYS_mmap2, NULL, 0x1000, PROT_READ, MAP_SHARED, fd, page);
    if (p == MAP_FAILED) return 0xDEADBEEF;
    uint32_t v = *(volatile uint32_t *)((uint8_t *)p + off);
    munmap(p, 0x1000);
    return v;
}

int main(int argc, char **argv) {
    int fd = open("/dev/mem", O_RDONLY | O_SYNC);
    if (fd < 0) { perror("open"); return 1; }
    for (int i = 1; i < argc; i++) {
        uint32_t a = (uint32_t)strtoul(argv[i], NULL, 0);
        printf("0x%08X = 0x%08X\n", a, rd32(fd, a));
    }
    return 0;
}
