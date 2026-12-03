// Modified 2026 for toboot-strict by David Piegdon <dgit@piegdon.de>:
// optional booster image argument; the payload is checked the way the
// booster checks it at run time.  See CHANGELOG.md.

#include <stdio.h>
#include <stdint.h>
#include <sys/types.h>
#include <sys/stat.h>
#include <unistd.h>
#include <fcntl.h>
#ifdef __APPLE__
#include <libkern/OSByteOrder.h>
#define htole32(x) OSSwapHostToLittleInt32(x)
#else
#include <endian.h>
#endif

#define BOOSTER_BIN "booster.bin"

#include "booster.h"

int main(int argc, char **argv) {
    struct booster_data booster_data;

    if (argc != 3 && argc != 4) {
        fprintf(stderr, "Usage: %s [infile] [outfile] [booster image, default " BOOSTER_BIN "]\n", argv[0]);
        return 1;
    }

    char *infile_name = argv[1];
    char *outfile_name = argv[2];
    const char *booster_name = argc == 4 ? argv[3] : BOOSTER_BIN;

    int booster_fd = open(booster_name, O_RDONLY);
    if (booster_fd == -1) {
        perror("Unable to open booster image");
        return 8;
    }

    int infile_fd = open(infile_name, O_RDONLY);
    if (infile_fd == -1) {
        perror("Unable to open input file");
        return 2;
    }

    int outfile_fd = open(outfile_name, O_WRONLY | O_CREAT | O_TRUNC, 0777);
    if (outfile_fd == -1) {
        perror("Unable to open output file");
        return 3;
    }

    struct stat stat_buf;
    if (-1 == fstat(infile_fd, &stat_buf)) {
        perror("Unable to determine size of input file");
        return 4;
    }

    // Copy the contents of the booster program
    while (1) {
        uint8_t b;
        if (sizeof(b) != read(booster_fd, &b, sizeof(b))) {
            break;
        }

        if (sizeof(b) != write(outfile_fd, &b, sizeof(b))) {
            perror("Unable to write to output file");
            return 10;
        }
    }

    uint8_t toboot_buffer[stat_buf.st_size + 1];
    if (read(infile_fd, toboot_buffer, stat_buf.st_size) != stat_buf.st_size) {
        perror("Unable to read input file into RAM");
        return 11;
    }

    // toboot-strict: the checks updater/main.c makes before it writes
    // anything (it would refuse such a payload on the device).
    {
        uint32_t sp, entry;
        if (stat_buf.st_size < 1024 || stat_buf.st_size > 0x2000 || stat_buf.st_size % 4) {
            fprintf(stderr, "%s: %lld bytes; a bootloader image must be 1024 to 8192 bytes "
                    "(pages 0..7) and a multiple of 4\n", infile_name, (long long)stat_buf.st_size);
            unlink(outfile_name);
            return 13;
        }
        sp = toboot_buffer[0] | toboot_buffer[1] << 8 | toboot_buffer[2] << 16 | (uint32_t)toboot_buffer[3] << 24;
        entry = toboot_buffer[4] | toboot_buffer[5] << 8 | toboot_buffer[6] << 16 | (uint32_t)toboot_buffer[7] << 24;
        if (sp <= 0x20000000 || sp > 0x20002000 || entry >= (uint32_t)stat_buf.st_size) {
            fprintf(stderr, "%s: initial SP %#x or reset vector %#x not plausible for a bootloader "
                    "(SP must be in RAM, the reset vector inside the image)\n", infile_name, sp, entry);
            unlink(outfile_name);
            return 14;
        }
    }

    booster_data.payload_size = htole32(stat_buf.st_size);
    booster_data.xxhash = htole32(XXH32(toboot_buffer, stat_buf.st_size, BOOSTER_SEED));

    if (sizeof(booster_data) != write(outfile_fd, &booster_data, sizeof(booster_data))) {
        perror("Unable to write booster header to output file");
        return 12;
    }

    if (stat_buf.st_size != write(outfile_fd, toboot_buffer, stat_buf.st_size)) {
        perror("Unable to write new bootloader to output file");
        return 7;
    }

    close(infile_fd);
    close(outfile_fd);
    close(booster_fd);
}
