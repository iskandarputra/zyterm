/**
 * @file fuzz_ymodem.c
 * @brief libFuzzer target for the YMODEM receiver (proto/xmodem.c).
 *
 * The device chooses the file name, the size and every block. A random stream
 * would never get past the CRC, so the input is cut into blocks and framed with
 * a correct one: first byte odd = a 1K block, second byte = block number (used
 * as is now and then, otherwise the one expected), and so on. The receiver works
 * in a private directory that is emptied after each run.
 *
 * @author  Iskandar Putra
 * @license MIT
 */
#include "zt_ctx.h"
#include "zt_internal.h"

#include <dirent.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

static char s_dir[] = "/tmp/zyterm_fuzz_ym_XXXXXX";

static void clean(void) {
    DIR *d = opendir(s_dir);
    if (!d) return;
    for (struct dirent *e; (e = readdir(d));)
        if (strcmp(e->d_name, ".") && strcmp(e->d_name, "..")) unlinkat(dirfd(d), e->d_name, 0);
    closedir(d);
}

static void leave(void) {
    clean();
    rmdir(s_dir);
}

static void put(int fd, int num, const uint8_t *p, size_t n, size_t size) {
    unsigned char b[3 + 1024 + 2] = {0};
    b[0]                          = size == 1024 ? 0x02 : 0x01;
    b[1]                          = (unsigned char)num;
    b[2]                          = (unsigned char)~num;
    memcpy(b + 3, p, n);
    unsigned v  = crc16_xmodem(b + 3, size);
    b[3 + size] = (unsigned char)(v >> 8);
    b[4 + size] = (unsigned char)v;
    (void)!write(fd, b, 5 + size);
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size) {
    static int ready;
    if (!ready) {
        if (!mkdtemp(s_dir)) return 0;
        atexit(leave);
        ready = 1;
    }
    int sv[2];
    if (socketpair(AF_UNIX, SOCK_STREAM, 0, sv) != 0) return 0;
    for (int i = 0; i < 2; i++)
        fcntl(sv[i], F_SETFL, O_NONBLOCK);

    int num = 0;
    while (size >= 3) {
        size_t cap = (data[0] & 1) ? 1024 : 128;
        int    use = (data[0] & 0x0E) ? num : data[1];
        size_t n   = (size_t)data[2] * (cap / 128);
        int    end = data[0] >= 0xE0; /* an end of file after this block */
        data += 3;
        size -= 3;
        if (n > cap) n = cap;
        if (n > size) n = size;
        put(sv[1], use, data, n, cap);
        data += n;
        size -= n;
        num++;
        if (end) {
            (void)!write(sv[1], "\x04", 1);
            num = 0;
        }
    }
    shutdown(sv[1], SHUT_WR);

    zt_ctx c;
    memset(&c, 0, sizeof c);
    c.serial.fd        = sv[0];
    c.serial.is_socket = true; /* so the end of the input ends the transfer */
    c.log.fd           = -1;
    c.net.http_fd      = -1;
    ymodem_receive(&c, s_dir);

    close(sv[0]);
    close(sv[1]);
    clean();
    return 0;
}
