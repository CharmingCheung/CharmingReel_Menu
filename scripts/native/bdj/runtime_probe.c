/* Original standalone JNI/JRE probe. Kept outside the production native graph.
 * Run only with the source-built private runtime; never receives media URLs. */
#include <dlfcn.h>
#include <jni.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>

static char *option(const char *key, const char *value) {
    char *result = NULL;
    if (asprintf(&result, "%s%s", key, value) < 0) return NULL;
    return result;
}

int main(int argc, char **argv) {
    setvbuf(stdout, NULL, _IONBF, 0);
    if (argc != 3) {
        fputs("Usage: runtime_probe <private-jre-root> <synthetic-probe.jar>\n", stderr);
        return 2;
    }
    char path[PATH_MAX];
    int length = snprintf(path, sizeof(path), "%s/lib/server/libjvm.so", argv[1]);
    if (length < 0 || (size_t)length >= sizeof(path)) return 2;
    void *library = dlopen(path, RTLD_NOW | RTLD_LOCAL);
    if (!library) { fprintf(stderr, "BDJ_PROBE_DLOPEN_FAILED %s\n", dlerror()); return 3; }
    jint (*create)(JavaVM **, void **, void *) = NULL;
    *(void **)(&create) = dlsym(library, "JNI_CreateJavaVM");
    if (!create) { fputs("BDJ_PROBE_ENTRYPOINT_MISSING\n", stderr); return 4; }
    char *home = option("-Djava.home=", argv[1]);
    char *classpath = option("-Djava.class.path=", argv[2]);
    JavaVMOption options[4] = {
        { .optionString = home },
        { .optionString = classpath },
        { .optionString = "-Djava.awt.headless=true" },
        { .optionString = "-Xmx128m" },
    };
    if (!home || !classpath) { free(home); free(classpath); return 5; }
    JavaVMInitArgs args = { .version = JNI_VERSION_1_6, .nOptions = 4,
                            .options = options, .ignoreUnrecognized = JNI_FALSE };
    JavaVM *vm = NULL;
    JNIEnv *env = NULL;
    jint status = create(&vm, (void **)&env, &args);
    free(home);
    free(classpath);
    if (status != JNI_OK || !vm || !env) {
        fprintf(stderr, "BDJ_PROBE_JVM_FAILED %d\n", status);
        return 6;
    }
    puts("BDJ_PROBE_JVM_CREATED");
    jclass probe = (*env)->FindClass(env, "app/charmingreel/bdj/probe/RuntimeProbe");
    jmethodID run = probe ? (*env)->GetStaticMethodID(env, probe, "run", "()Z") : NULL;
    jboolean passed = run ? (*env)->CallStaticBooleanMethod(env, probe, run) : JNI_FALSE;
    if ((*env)->ExceptionCheck(env)) {
        (*env)->ExceptionDescribe(env);
        passed = JNI_FALSE;
    }
    if (probe) (*env)->DeleteLocalRef(env, probe);
    puts(passed ? "BDJ_PROBE_PASSED" : "BDJ_PROBE_FAILED");
    fflush(stdout);
    // HotSpot is a process-lifetime resource. Production needs its own process
    // lifecycle; do not dlclose a JVM with native worker threads still running.
    (*vm)->DestroyJavaVM(vm);
    return passed ? 0 : 7;
}
