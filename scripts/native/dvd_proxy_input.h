/* Original menu-only input extension: accept preopened, read-only proxy fds.
 * No paths/URLs/credentials leave the Android owner. Each input owns its cursor;
 * dup() alone would incorrectly share offsets between libdvdread file handles. */
static int (*charming_proxy_open)(const char *);
void dvdread_charming_set_proxy_open(int (*open_callback)(const char *)) {
    charming_proxy_open = open_callback;
}
static int charming_proxy_try(dvd_input_t dev, const char *target) {
    if (!target || !charming_proxy_open) return 0;
    int fd = charming_proxy_open(target);
    if (fd == -2) return 0;
    if (fd < 0) return -1;
    dev->fd = fd; dev->charming_proxy = 1; dev->charming_position = 0;
    return 1;
}
static int charming_proxy_seek(dvd_input_t dev, int blocks) {
    if (blocks < 0) return -1;
    dev->charming_position = (uint64_t)blocks * DVD_VIDEO_LB_LEN;
    return blocks;
}
static int charming_proxy_read(dvd_input_t dev, void *buffer, int blocks) {
    if (blocks < 0 || blocks > 4096) return -1;
    size_t size = (size_t)blocks * DVD_VIDEO_LB_LEN, done = 0;
    while (done < size) {
        size_t count = size-done; if (count>65536) count=65536;
        ssize_t got = pread64(dev->fd, (unsigned char *)buffer+done, count, dev->charming_position);
        if (got < 0 && errno == EINTR) continue;
        if (got < 0) return -1;
        if (!got) break;
        done += (size_t)got; dev->charming_position += (uint64_t)got;
    }
    return done % DVD_VIDEO_LB_LEN ? -1 : (int)(done/DVD_VIDEO_LB_LEN);
}
