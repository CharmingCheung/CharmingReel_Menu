/* Socket protocol regression using the actual native callback, no HTTP or JVM. */
#include "android_host_probe.c"
#include <assert.h>

struct peer { int fd, mode; };
static void *respond(void *opaque) {
    struct peer *peer = opaque;
    uint8_t request[12], reply[4], bytes[65536];
    for (unsigned part = 0; part < 2; part++) {
        assert(range_transfer(peer->fd, request, 12, 0));
        uint64_t position = 0;
        for (int i = 0; i < 8; i++) position = position << 8 | request[i];
        unsigned length = (unsigned)request[8] << 24 | (unsigned)request[9] << 16 |
                          (unsigned)request[10] << 8 | request[11];
        assert(position == part * 65536 && length == (part ? 16384 : 65536));
        if (peer->mode == 2) break; /* EOF while waiting for response. */
        memcpy(reply, request + 8, 4);
        if (peer->mode == 1) reply[3]++; /* Wrong size must not consume body/retry. */
        assert(range_transfer(peer->fd, reply, 4, 1));
        if (peer->mode == 1) break;
        memset(bytes, (int)(part + 1), length);
        /* Split payload forces the callback to reassemble short receives. */
        assert(range_transfer(peer->fd, bytes, 17, 1));
        assert(range_transfer(peer->fd, bytes + 17, length - 17, 1));
    }
    close(peer->fd);
    return NULL;
}

static void *blocked(void *opaque) {
    struct range_transport *source = opaque;
    uint8_t bytes[2048];
    assert(!range_blocks(source, bytes, 0, 1));
    return NULL;
}

int main(void) {
    for (int mode = 0; mode < 3; mode++) {
        int sockets[2]; assert(!socketpair(AF_UNIX, SOCK_STREAM, 0, sockets));
        struct range_transport source = {.fd = sockets[0], .size = 81920};
        struct peer peer = {.fd = sockets[1], .mode = mode};
        pthread_t thread; assert(!pthread_create(&thread, NULL, respond, &peer));
        uint8_t bytes[65536 + 2048];
        assert(!range_blocks(&source, bytes, -1, 1));
        assert(!range_blocks(&source, bytes, 0, 4097));
        if (!mode) {
            assert(range_blocks(&source, bytes, 7, 1) == 1 && bytes[0] == 1);
            // Adjacent reads must reuse the window: the peer accepts only the
            // two aligned requests, including the bounded partial EOF window.
            assert(range_blocks(&source, bytes, 8, 1) == 1 && bytes[0] == 1);
        }
        assert(range_blocks(&source, bytes, 7, 33) == (mode ? 0 : 33));
        assert(source.failed == (mode != 0));
        if (!mode) {
            assert(bytes[0] == 1 && bytes[51199] == 1 && bytes[51200] == 2 && bytes[67583] == 2);
            assert(range_blocks(&source, bytes, 39, 1) == 1 && bytes[2047] == 2);
            assert(!range_blocks(&source, bytes, 40, 1) && source.failed);
        }
        else assert(!range_blocks(&source, bytes, 7, 33));
        assert(!pthread_join(thread, NULL)); close(sockets[0]);
    }
    int sockets[2]; assert(!socketpair(AF_UNIX, SOCK_STREAM, 0, sockets));
    struct range_transport source = {.fd = sockets[0], .size = 65536};
    range_active_fd = sockets[0];
    pthread_t thread; assert(!pthread_create(&thread, NULL, blocked, &source));
    uint8_t request[12]; assert(range_transfer(sockets[1], request, 12, 0));
    range_interrupt(); /* Must wake a stalled callback without JVM/ART work. */
    assert(!pthread_join(thread, NULL)); assert(source.failed);
    range_release(sockets[0]); close(sockets[1]);
    puts("PASS: bounded window reuse/cross-window/EOF bounds/short receives/invalid reply/poison/stop interruption");
    return 0;
}
