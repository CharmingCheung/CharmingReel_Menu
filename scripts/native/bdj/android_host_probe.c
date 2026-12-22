/* Original Debug-only ART host probe. HotSpot runs on a fresh pthread that is
 * never attached to ART; no JNIEnv or jobject crosses between the two VMs. */
#include <jni.h>
#include <libbluray/bluray.h>
#include <libbluray/overlay.h>
#include <dlfcn.h>
#include <fcntl.h>
#include <limits.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "range_transport.h"
#include "jit_policy.h"

#define BDJ_FUNCTIONS(X) \
    X(bd_mouse_select) X(bd_set_scr) X(bd_init) X(bd_menu_call) X(bd_set_player_setting_str) X(bd_open_disc) X(bd_get_disc_info) \
    X(bd_menu_seekable) X(bd_seek_time_checked) X(bd_read_skip_still) \
    X(bd_register_overlay_proc) X(bd_register_argb_overlay_proc) X(bd_play) X(bd_read_ext) X(bd_user_input) X(bd_close) X(bd_open_stream) X(bd_open_files) \
    X(bd_select_stream_checked) X(bd_get_playlist_info) X(bd_get_titles) X(bd_get_title_info) X(bd_free_title_info) X(bd_set_player_setting)
#define DECLARE(name) static __typeof__(&name) probe_##name;
BDJ_FUNCTIONS(DECLARE)
#undef DECLARE
#define bd_mouse_select (*probe_bd_mouse_select)
#define bd_select_stream_checked (*probe_bd_select_stream_checked)
#define bd_menu_seekable (*probe_bd_menu_seekable)
#define bd_seek_time_checked (*probe_bd_seek_time_checked)
#define bd_read_skip_still (*probe_bd_read_skip_still)
#define bd_set_scr (*probe_bd_set_scr)
#define bd_init (*probe_bd_init)
#define bd_set_player_setting_str (*probe_bd_set_player_setting_str)
#define bd_set_player_setting (*probe_bd_set_player_setting)
#define bd_open_disc (*probe_bd_open_disc)
#define bd_get_disc_info (*probe_bd_get_disc_info)
#define bd_register_argb_overlay_proc (*probe_bd_register_argb_overlay_proc)
#define bd_register_overlay_proc (*probe_bd_register_overlay_proc)
#define bd_play (*probe_bd_play)
#define bd_menu_call (*probe_bd_menu_call)
#define bd_read_ext (*probe_bd_read_ext)
#define bd_user_input (*probe_bd_user_input)
#define bd_close (*probe_bd_close)
#define bd_open_stream (*probe_bd_open_stream)
#define bd_open_files (*probe_bd_open_files)
#define bd_get_playlist_info (*probe_bd_get_playlist_info)
#define bd_get_titles (*probe_bd_get_titles)
#define bd_get_title_info (*probe_bd_get_title_info)
#define bd_free_title_info (*probe_bd_free_title_info)
#define main disc_probe_main
#include "disc_probe.c"
#undef main
#define MENU_DVD_ENABLED 1
#define MENU_DIRECTORY_ENABLED 1
#include "directory_source.h"
static int dvd_menu_main(const char *root, struct range_transport *source, const char *directory);
#include "menu_bridge.h"
#include "menu_dvd.h"

struct invocation { char *root; int result; int menu; struct range_transport source; char storage_key[65]; struct directory_source *directory; };

static int path(char *out, const char *root, const char *suffix) {
    int n = snprintf(out, PATH_MAX, "%s/%s", root, suffix);
    return n > 0 && n < PATH_MAX;
}

static int preload(const char *root, const char *relative) {
    char filename[PATH_MAX];
    if (!path(filename, root, relative)) return 0;
    if (dlopen(filename, RTLD_NOW | RTLD_GLOBAL)) return 1;
    const char *error = dlerror();
    char diagnostic[PATH_MAX];
    if (path(diagnostic, root, "host-native-error.txt")) {
        FILE *out = fopen(diagnostic, "w");
        if (out) {
            fprintf(out, "preload=%s\nerror=%.2048s\n", relative, error ? error : "unknown");
            fclose(out);
        }
    }
    return 0;
}

static int disc_api(const char *root) {
    void *cxx = dlopen("libc++_shared.so", RTLD_NOW | RTLD_NOLOAD);
    if (!cxx && !preload(root, "native/libc++_shared.so")) return 120;
    if (!preload(root, "native/libudfread.so")) return 121;
    char filename[PATH_MAX];
    if (!path(filename, root, "native/libbluray.so")) return 120;
    void *disc_library = dlopen(filename, RTLD_NOW | RTLD_LOCAL);
    if (!disc_library) return 122;
#define RESOLVE(name) do { *(void **)(&probe_##name) = dlsym(disc_library, #name); if (!probe_##name) return 123; } while (0);
    BDJ_FUNCTIONS(RESOLVE)
#undef RESOLVE
    return 0;
}

static void *invoke(void *value) {
    struct invocation *call = value;
    call->result = 120;
    char output[PATH_MAX];
    if (path(output, call->root, "host-native.log")) {
        int log = open(output, O_WRONLY | O_CREAT | O_TRUNC | O_APPEND, 0600);
        if (log >= 0) { dup2(log, STDOUT_FILENO); dup2(log, STDERR_FILENO); close(log); }
    }
    /* Explicit private runner opt-in: Xlet traces can contain disc metadata.
     * Must be set before libbluray's first log call; never enabled by an intent. */
    if (path(output, call->root, "navigation-trace") && access(output, F_OK) == 0 &&
        setenv("BD_DEBUG_MASK", "0x2800", 1)) { call->result = 127; return NULL; }
    /* OpenJDK 17u's AArch64 JIT embeds 48-bit C-heap inline-cache pointers, so
     * top-byte heap pointer tags abort in InlineCacheBuffer::release_pending_icholders().
     * In this dedicated :disc_menu process only, try disabling Bionic Scudo heap
     * tagging (API 31+) before loading native/JVM libraries, then probe malloc()
     * pointers directly: enable C1-only JIT when pointers are untagged (Android <=10,
     * 32-bit, or Android 12+ after per-process opt-out) and fall back to -Xint when
     * tags remain active (e.g. Android 11 / API 30). */
    struct jit_policy_result jit = {0};
    if (jit_policy_configure(&jit) != 0) { call->result = 126; return NULL; }
    printf("BDJ_JIT_POLICY mode=%s mallopt=%d tagged=%d alloc_failed=%d forced=%d\n",
           jit.enable_c1_jit ? "c1" : "interpreter",
           jit.tagging_disabled_by_mallopt,
           jit.tagged_pointer_observed,
           jit.probe_alloc_failed,
           jit.forced_interpreter);
    fflush(stdout);
    call->result = disc_api(call->root);
    if (call->result) return NULL;
    call->result = 120;
    char filename[PATH_MAX];
    if (!path(filename, call->root, "preload.list")) return NULL;
    FILE *list = fopen(filename, "r");
    if (!list) { call->result = 124; return NULL; }
    char line[PATH_MAX], relative[PATH_MAX];
    while (fgets(line, sizeof(line), list)) {
        line[strcspn(line, "\r\n")] = 0;
        if (strncmp(line, "lib/", 4) || strstr(line, "..") || strchr(line, '\\') ||
            snprintf(relative, sizeof(relative), "jre/%s", line) >= (int)sizeof(relative) ||
            !preload(call->root, relative)) {
            fclose(list); call->result = 125; return NULL;
        }
    }
    fclose(list);
    char disc[PATH_MAX], jre[PATH_MAX], jars[PATH_MAX], storage[PATH_MAX];
    if (!path(disc, call->root, "disc") || !path(jre, call->root, "jre") ||
        !path(jars, call->root, "java/") || !path(storage, call->root, "storage")) return NULL;
    if (call->source.fd >= 0 || call->directory) {
        char relative[80];
        snprintf(relative, sizeof(relative), "storage/%s", call->storage_key);
        if (!path(storage, call->root, relative)) return NULL;
    }
    if (call->directory) {
        if (snprintf(disc,sizeof(disc),"%s",call->directory->root)>=(int)sizeof(disc)) return NULL;
        directory_active=call->directory;
    }
    char *args[] = { "android-host-probe", disc, jre, jars, storage, NULL };
    call->result = call->menu ? menu_main(5, args, call->source.fd >= 0 ? &call->source : NULL) : disc_probe_main(5, args);
    printf("DISC_HOST_RESULT %d\n", call->result); fflush(stdout);
    // JVM libraries stay loaded until the dedicated Android process exits.
    return NULL;
}

static jint run_host(JNIEnv *env, jstring root, int menu, int source_fd, uint64_t source_size, const char *storage_key, struct directory_source *directory) {
    const char *utf = (*env)->GetStringUTFChars(env, root, NULL);
    if (!utf) { range_release(source_fd); return 130; }
    struct invocation *call = calloc(1, sizeof(*call));
    if (call) { call->root = strdup(utf); call->result = 131; call->menu = menu; call->source.fd = source_fd;
        call->source.size = source_size; call->directory=directory;
        if (storage_key) memcpy(call->storage_key, storage_key, 65);
    }
    (*env)->ReleaseStringUTFChars(env, root, utf);
    if (!call || !call->root) { range_release(source_fd); free(call); return 130; }
    pthread_attr_t attributes;
    pthread_attr_init(&attributes);
    pthread_attr_setstacksize(&attributes, 8 * 1024 * 1024);
    pthread_t thread;
    int created = pthread_create(&thread, &attributes, invoke, call);
    pthread_attr_destroy(&attributes);
    if (created) { range_release(source_fd); free(call->root); free(call); return 132; }
    if (pthread_join(thread, NULL)) return 133;
    int result = call->result;
    range_release(source_fd);
    free(call->root);
    directory_active=NULL;directory_free(call->directory);
    free(call);
    return result;
}

JNIEXPORT jint JNICALL
Java_app_charmingreel_android_verification_BdjHostBridge_run(JNIEnv *env, jobject self, jstring root) {
    (void)self;
    return run_host(env, root, 0, -1, 0, NULL, NULL);
}

JNIEXPORT jint JNICALL
Java_app_charmingreel_android_verification_BdjHostBridge_runMenu(JNIEnv *env, jobject self, jstring root) {
    (void)self;
    return run_host(env, root, 1, -1, 0, NULL, NULL);
}

/** The only cross-VM source is an owned socket: no ART references or credentials. */
JNIEXPORT jint JNICALL
Java_app_charmingreel_android_feature_playback_disc_DiscMenuNative_runStreamMenu(JNIEnv *env, jobject self, jstring root, jint fd, jlong source_size, jstring storage_key, jboolean stream, jboolean clock) {
    (void)self;
    if (!storage_key || source_size <= 0) return 135;
    const char *key = (*env)->GetStringUTFChars(env, storage_key, NULL);
    if (!key) return 135;
    char checked_key[65] = {0};
    int valid = strlen(key) == 64 && strspn(key, "0123456789abcdef") == 64;
    if (valid) memcpy(checked_key, key, 64);
    (*env)->ReleaseStringUTFChars(env, storage_key, key);
    if (!valid) return 135;
    menu_stream_enabled = stream == JNI_TRUE;
    menu_clock_enabled = clock == JNI_TRUE;
    int owned = dup(fd);
    if (owned < 0) return 134;
    struct timeval timeout = { .tv_sec = 50 };
    if (setsockopt(owned, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout)) ||
        setsockopt(owned, SOL_SOCKET, SO_SNDTIMEO, &timeout, sizeof(timeout))) {
        close(owned); return 134;
    }
    pthread_mutex_lock(&range_active_lock);
    range_active_fd = owned;
    if (atomic_load(&menu_stop)) shutdown(owned, SHUT_RDWR);
    pthread_mutex_unlock(&range_active_lock);
    return run_host(env, root, 1, owned, (uint64_t)source_size, checked_key, NULL);
}

JNIEXPORT jint JNICALL
Java_app_charmingreel_android_feature_playback_disc_DiscMenuNative_runDirectoryMenu(JNIEnv *env,jobject self,jstring root,jstring directory,jobjectArray names,jintArray fds,jstring key,jboolean clock) {
    (void)self;
    if(!root||!directory||!names||!fds||!key)return 135;
    int count=(*env)->GetArrayLength(env,names);
    if(count<1||count>8192||(*env)->GetArrayLength(env,fds)!=count)return 135;
    struct directory_source *s=calloc(1,sizeof(*s));if(!s)return 130;
    const char *text=(*env)->GetStringUTFChars(env,directory,NULL);
    if(text){s->root=strdup(text);(*env)->ReleaseStringUTFChars(env,directory,text);}
    s->count=count;s->files=calloc((size_t)count,sizeof(*s->files));
    jint *values=calloc((size_t)count,sizeof(*values));
    if(!s->root||!s->files||!values){free(values);directory_free(s);return 130;}
    (*env)->GetIntArrayRegion(env,fds,0,count,values);
    for(int i=0;i<count;i++) {
        jstring name=(*env)->GetObjectArrayElement(env,names,i);
        const char *path=name?(*env)->GetStringUTFChars(env,name,NULL):NULL;
        if(path && directory_safe(path,0)) s->files[i].path=strdup(path);
        if(path)(*env)->ReleaseStringUTFChars(env,name,path);
        if(name)(*env)->DeleteLocalRef(env,name);
        struct stat64 info;
        if(!s->files[i].path||values[i]<0||fstat64(values[i],&info)||info.st_size<0){free(values);directory_free(s);return 135;}
        s->files[i].fd=values[i];s->files[i].size=info.st_size;
    }
    free(values);
    const char *storage=(*env)->GetStringUTFChars(env,key,NULL);char checked[65]={0};
    int valid=storage&&strlen(storage)==64&&strspn(storage,"0123456789abcdef")==64;
    if(valid)memcpy(checked,storage,64);
    if(storage)(*env)->ReleaseStringUTFChars(env,key,storage);
    if(!valid){directory_free(s);return 135;}
    menu_stream_enabled=1;menu_clock_enabled=clock==JNI_TRUE;
    return run_host(env,root,1,-1,0,checked,s);
}

struct metadata_reader { JNIEnv *env; jobject reader; jmethodID read; int failed; };

static int blocks(void *opaque, void *buffer, int lba, int count) {
    struct metadata_reader *state = opaque;
    if (state->failed || lba < 0 || count < 1 || count > 4096) return 0;
    int bytes = count * 2048, offset = 0;
    while (offset < bytes) {
        int length = bytes - offset > 65536 ? 65536 : bytes - offset;
        jobject target = (*state->env)->NewDirectByteBuffer(state->env, (uint8_t *)buffer + offset, length);
        if (!target) { state->failed = 1; return 0; }
        int n = (*state->env)->CallIntMethod(state->env, state->reader, state->read,
                    (jlong)lba * 2048 + offset, target, length);
        (*state->env)->DeleteLocalRef(state->env, target);
        if ((*state->env)->ExceptionCheck(state->env)) {
            (*state->env)->ExceptionClear(state->env);
            state->failed = 1;
            return 0;
        }
        if (n != length) { state->failed = 1; return 0; }
        offset += n;
    }
    return count;
}

/** Metadata only: no bd_play, main-title selection, JVM creation or playback report. */
JNIEXPORT jlongArray JNICALL
Java_app_charmingreel_android_verification_BdjHostBridge_inspect(JNIEnv *env, jobject self, jstring root, jobject reader) {
    (void)self;
    const char *utf = (*env)->GetStringUTFChars(env, root, NULL);
    if (!utf) return NULL;
    int loaded = disc_api(utf);
    (*env)->ReleaseStringUTFChars(env, root, utf);
    struct metadata_reader state = { .env = env, .reader = reader };
    jclass type = (*env)->GetObjectClass(env, reader);
    state.read = type ? (*env)->GetMethodID(env, type, "readAt", "(JLjava/nio/ByteBuffer;I)I") : NULL;
    if (type) (*env)->DeleteLocalRef(env, type);
    if (!state.read) return NULL;
    BLURAY *disc = loaded ? NULL : probe_bd_init();
    int opened = disc && probe_bd_open_stream(disc, &state, blocks);
    const BLURAY_DISC_INFO *info = opened ? probe_bd_get_disc_info(disc) : NULL;
    jlong values[6] = {0};
    if (info) {
        values[0] = info->bluray_detected; values[1] = info->bdj_detected;
        values[2] = info->num_bdj_titles; values[3] = info->num_hdmv_titles;
        values[4] = info->aacs_detected; values[5] = info->bdplus_detected;
    }
    if (disc) probe_bd_close(disc);
    if (!info || state.failed) {
        if (!(*env)->ExceptionCheck(env)) {
            jclass error = (*env)->FindClass(env, "java/io/IOException");
            if (error) (*env)->ThrowNew(env, error, "Disc metadata probe failed");
        }
        return NULL;
    }
    jlongArray result = (*env)->NewLongArray(env, 6);
    if (result) (*env)->SetLongArrayRegion(env, result, 0, 6, values);
    return result;
}
