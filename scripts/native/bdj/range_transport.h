/* Debug navigation transport. Serialized, bounded reads over a private socket.
 * Wire: unsigned big-endian offset:u64/length:u32, reply length:u32 + bytes.
 * Any short/invalid reply permanently fails this source. No JNI in callbacks. */
#include <errno.h>
#include <stdint.h>
#include <stdatomic.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>

static pthread_mutex_t range_active_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_mutex_t range_io_lock = PTHREAD_MUTEX_INITIALIZER;
static int range_active_fd = -1;
#define RANGE_WINDOW_BYTES 65536
#define RANGE_CACHE_SLOTS 16
struct range_cache_slot {
    uint64_t cache_id, start, used;
    unsigned length;
    uint8_t bytes[RANGE_WINDOW_BYTES];
};
static struct range_cache_slot range_cache[RANGE_CACHE_SLOTS];
static uint64_t range_cache_clock = 1;
static uint64_t range_next_cache_id = 1;
struct range_transport {
    int fd, failed;
    uint64_t size, window_start, cache_id;
    unsigned window_length;
    uint8_t window[RANGE_WINDOW_BYTES];
};

static void range_interrupt(void) {
    pthread_mutex_lock(&range_active_lock);
    if (range_active_fd >= 0) shutdown(range_active_fd, SHUT_RDWR);
    pthread_mutex_unlock(&range_active_lock);
}

static void range_release(int fd) {
    if (fd < 0) return;
    pthread_mutex_lock(&range_active_lock);
    range_active_fd = -1;
    close(fd);
    pthread_mutex_unlock(&range_active_lock);
}

static int range_transfer(int fd, void *data, size_t size, int writing) {
    uint8_t *cursor = data;
    while (size) {
        ssize_t n = writing ? send(fd, cursor, size, MSG_NOSIGNAL) : recv(fd, cursor, size, 0);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) return 0;
        cursor += n; size -= n;
    }
    return 1;
}

static int range_blocks(void *opaque, void *buffer, int lba, int count) {
    struct range_transport *source = opaque;
    if (lba < 0 || count < 1 || count > 4096) return 0;
    pthread_mutex_lock(&range_io_lock);
    if (!source->cache_id) source->cache_id = range_next_cache_id++;
    unsigned bytes = (unsigned)count * 2048;
    uint64_t start = (uint64_t)lba * 2048;
    int complete = !source->failed && start <= source->size && bytes <= source->size - start;
    for (unsigned offset = 0; complete && offset < bytes;) {
        uint64_t position = start + offset;
        if (source->window_length && position >= source->window_start &&
            position - source->window_start < source->window_length) {
            unsigned in_window = (unsigned)(position - source->window_start);
            unsigned length = source->window_length - in_window;
            if (length > bytes - offset) length = bytes - offset;
            memcpy((uint8_t *)buffer + offset, source->window + in_window, length);
            offset += length;
            continue;
        }
        int hit = -1;
        for (int i = 0; i < RANGE_CACHE_SLOTS; i++) {
            struct range_cache_slot *slot = &range_cache[i];
            if (slot->cache_id == source->cache_id && slot->length &&
                position >= slot->start && position - slot->start < slot->length) {
                hit = i;
                break;
            }
        }
        if (hit >= 0) {
            struct range_cache_slot *slot = &range_cache[hit];
            slot->used = range_cache_clock++;
            unsigned in_slot = (unsigned)(position - slot->start);
            unsigned length = slot->length - in_slot;
            if (length > bytes - offset) length = bytes - offset;
            memcpy((uint8_t *)buffer + offset, slot->bytes + in_slot, length);
            offset += length;
            continue;
        }
        /* Disc identity is immutable for this transport. A 16-slot aligned LRU
         * window cache avoids IPC roundtrips when libbluray interleaves M2TS
         * streaming with UDF/CLPI/BD-J metadata reads.
         * Never prefetch beyond the controlled reader's verified length. */
        position -= position % RANGE_WINDOW_BYTES;
        unsigned length = source->size - position > RANGE_WINDOW_BYTES ? RANGE_WINDOW_BYTES :
                          (unsigned)(source->size - position);
        uint8_t request[12], reply[4];
        for (int i = 0; i < 8; i++) request[i] = (uint8_t)(position >> (56 - i * 8));
        for (int i = 0; i < 4; i++) request[8 + i] = (uint8_t)(length >> (24 - i * 8));
        complete = range_transfer(source->fd, request, sizeof(request), 1) &&
                   range_transfer(source->fd, reply, sizeof(reply), 0);
        uint32_t received = complete ? ((uint32_t)reply[0] << 24 | (uint32_t)reply[1] << 16 |
                                       (uint32_t)reply[2] << 8 | reply[3]) : 0;
        complete = complete && received == length &&
                   range_transfer(source->fd, source->window, length, 0);
        if (complete) {
            source->window_start = position;
            source->window_length = length;
            int victim = 0;
            for (int i = 0; i < RANGE_CACHE_SLOTS; i++) {
                if (range_cache[i].cache_id != source->cache_id || range_cache[i].length == 0) {
                    victim = i;
                    break;
                }
                if (range_cache[i].used < range_cache[victim].used) victim = i;
            }
            range_cache[victim].cache_id = source->cache_id;
            range_cache[victim].start = position;
            range_cache[victim].length = length;
            range_cache[victim].used = range_cache_clock++;
            memcpy(range_cache[victim].bytes, source->window, length);
        }
    }
    if (!complete) source->failed = 1;
    pthread_mutex_unlock(&range_io_lock);
    return complete ? count : 0;
}
