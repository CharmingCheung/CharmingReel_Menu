/* Original client extension to the locked libbluray build. Called on the
 * navigation thread. Keep UO checks, register writes and readback under the
 * same libbluray lock; the upstream void API does not enforce these masks. */
int bd_select_stream_checked(BLURAY *bd, uint32_t type, uint32_t id, uint32_t enable)
{
    int result = 0;
    bd_mutex_lock(&bd->mutex);
    if (type == BLURAY_AUDIO_STREAM && !bd->uo_mask.primary_audio_change &&
        ((id >= 1 && id <= 32) || id == 0xff)) {
        bd_psr_write(bd->regs, PSR_PRIMARY_AUDIO_ID, id);
        result = (bd_psr_read(bd->regs, PSR_PRIMARY_AUDIO_ID) & 0xff) == id;
    } else if (type == BLURAY_PG_TEXTST_STREAM &&
               ((id >= 1 && id <= 255) || id == 0xfff) && enable <= 1) {
        uint32_t old = bd_psr_read(bd->regs, PSR_PG_STREAM);
        uint32_t next = (enable << 31) | id;
        if ((!bd->uo_mask.pg_change || (old & 0xfff) == id) &&
            (!bd->uo_mask.pg_enable_disable || (old >> 31) == enable)) {
            bd_psr_write_bits(bd->regs, PSR_PG_STREAM, next, 0x80000fff);
            result = (bd_psr_read(bd->regs, PSR_PG_STREAM) & 0x80000fff) == next;
        }
    }
    bd_mutex_unlock(&bd->mutex);
    return result;
}

int bd_menu_seekable(BLURAY *bd)
{
    bd_mutex_lock(&bd->mutex);
    /* User-directed timeline seeking must work during studio logos/First Play.
     * Ignore only the authoring time-search prohibition. Keep title validity,
     * timestamp bounds and the host epoch/STN checks; other UO masks still apply. */
    int result = bd->title && bd->title->duration;
    bd_mutex_unlock(&bd->mutex);
    return result;
}

int bd_seek_time_checked(BLURAY *bd, uint64_t tick)
{
    int result = 0;
    bd_mutex_lock(&bd->mutex);
    if (bd->title && !(tick >> 33) && tick / 2 < bd->title->duration) {
        /* libbluray itself uses this recursive lock for BD-J seek. */
        bd_seek_time(bd, tick);
        result = 1;
    }
    bd_mutex_unlock(&bd->mutex);
    return result;
}
