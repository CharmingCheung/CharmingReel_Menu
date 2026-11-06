"""Locked libdvdread callback patch migrated from the Android player build."""
from pathlib import Path

def replace(text, old, new):
    if text.count(old) != 1:
        raise ValueError(f"Unexpected locked disc source: {old[:60]}")
    return text.replace(old, new)


def patch_dvdread(root: Path):
    """libdvdread 6.1.3 ignores stream callbacks in its non-libdvdcss backend.

    Supply ordinary seek/read callbacks for unencrypted images, without adding
    a decryption library or transferring ownership of the caller's stream.
    """
    path = root / "src/dvd_input.c"
    text = path.read_text()
    if "charming_dvdread_callback_v1" in text:
        return
    text = replace(text, "  int fd;\n};", "  int fd;\n  /* charming_dvdread_callback_v1 */\n  dvd_reader_stream_cb stream_cb;\n  void *stream;\n};")
    text = replace(text, "  if(target == NULL)\n    return NULL;", """  if(target == NULL) {
    if (!priv || !stream_cb || !stream_cb->pf_seek || !stream_cb->pf_read)
      return NULL;
    dev = dvd_input_New(priv, logcb);
    if (dev) {
      dev->stream = priv;
      dev->stream_cb = *stream_cb;
      dev->fd = -1;
    }
    return dev;
  }""")
    text = replace(text, "  off_t pos;\n\n  pos = lseek", """  off_t pos;
  if (dev->stream) {
    if (blocks < 0 || dev->stream_cb.pf_seek(dev->stream,
          (uint64_t)blocks * DVD_VIDEO_LB_LEN) != 0)
      return -1;
    return blocks;
  }

  pos = lseek""")
    text = replace(text, "    ssize_t ret = read(dev->fd, ((char*)buffer) + bytes, len);", """    ssize_t ret = dev->stream
      ? dev->stream_cb.pf_read(dev->stream, ((char*)buffer) + bytes,
                              len > 65536 ? 65536 : (int)len)
      : read(dev->fd, ((char*)buffer) + bytes, len);
    if (ret > (ssize_t)len)
      return -1;
    if (dev->stream && ret == 0)
      return bytes % DVD_VIDEO_LB_LEN ? -1 : (int)(bytes / DVD_VIDEO_LB_LEN);""")
    text = replace(text, "  ret = close(dev->fd);", "  ret = dev->stream ? 0 : close(dev->fd);")
    path.write_text(text)


DISC_FLUSH = '''// charming_disc_lavf_flush_v1: the parent disc reader owns physical seeking.
static bool cr_disc_flush_for_seek(lavf_priv_t *priv, double seek_pts, int flags)
{
    if (!priv->stream || strcmp(priv->stream->url, "crdisc://video") ||
        !(flags & SEEK_FACTOR) || seek_pts != 0)
        return false;
    avformat_flush(priv->avfc);
    if (priv->avfc->pb) {
        avio_flush(priv->avfc->pb);
        priv->avfc->pb->eof_reached = 0;
        priv->avfc->pb->error = 0;
    }
    return true;
}

'''
