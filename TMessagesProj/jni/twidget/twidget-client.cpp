
// What the client process needs of the widget engine's code, so the client never loads libtwidget.so: that library,
// the JavaScript engine and the renderer, is mapped only into the isolated engine process (WidgetEngineService) and the
// debug runners' in-process engine. Two pieces, neither of which reads widget code: widget-sandbox's gesture policy and
// twidget's CPU filter pass, both in Rust (jni/twidget/client, in the client's libtgrust.a; twidget_client.h); and the
// file gate's stat (WidgetFileGate), for the engine process, which looks at no path itself. This file is the JNI.
// Java: org.telegram.utils.twidget.WidgetClientNative, resolved by name (Java_* is exported, exports.map).
#include "twidget_client.h"

#include <android/bitmap.h>
#include <fcntl.h>
#include <jni.h>
#include <linux/stat.h>
#include <sys/stat.h>
#include <sys/sysmacros.h>
#include <unistd.h>
#include <cerrno>
#include <cstdint>

namespace {
constexpr uint64_t kMaxFilterPixels = 8u * 1024 * 1024;
constexpr jsize kMaxFilterSteps = 64;
}

extern "C" JNIEXPORT jlong JNICALL Java_org_telegram_utils_twidget_WidgetClientNative_arbiterCreate(JNIEnv *, jclass) {
    return twc_arbiter_create();
}

extern "C" JNIEXPORT void JNICALL Java_org_telegram_utils_twidget_WidgetClientNative_arbiterDestroy(JNIEnv *, jclass,
                                                                                                    jlong h) {
    twc_arbiter_destroy(h);
}

extern "C" JNIEXPORT jint JNICALL Java_org_telegram_utils_twidget_WidgetClientNative_arbiterDown(
    JNIEnv *, jclass, jlong h, jdouble t, jdouble x, jdouble y, jboolean claimX, jboolean claimY, jboolean hold,
    jboolean mouse, jint button) {
    return twc_arbiter_down(h, t, x, y, claimX, claimY, hold, mouse, button);
}

extern "C" JNIEXPORT jint JNICALL Java_org_telegram_utils_twidget_WidgetClientNative_arbiterMove(JNIEnv *, jclass,
                                                                                                 jlong h, jdouble t,
                                                                                                 jdouble x, jdouble y) {
    return twc_arbiter_move(h, t, x, y);
}

extern "C" JNIEXPORT jint JNICALL Java_org_telegram_utils_twidget_WidgetClientNative_arbiterTick(JNIEnv *, jclass,
                                                                                                 jlong h, jdouble t) {
    return twc_arbiter_tick(h, t);
}

extern "C" JNIEXPORT jint JNICALL Java_org_telegram_utils_twidget_WidgetClientNative_arbiterUp(JNIEnv *, jclass,
                                                                                               jlong h, jdouble t,
                                                                                               jdouble x, jdouble y) {
    return twc_arbiter_up(h, t, x, y);
}

extern "C" JNIEXPORT void JNICALL Java_org_telegram_utils_twidget_WidgetClientNative_arbiterCancel(JNIEnv *, jclass,
                                                                                                   jlong h) {
    twc_arbiter_cancel(h);
}

extern "C" JNIEXPORT jdouble JNICALL Java_org_telegram_utils_twidget_WidgetClientNative_arbiterHoldDeadline(JNIEnv *,
                                                                                                           jclass,
                                                                                                           jlong h) {
    return twc_arbiter_hold_deadline(h);
}

extern "C" JNIEXPORT void JNICALL Java_org_telegram_utils_twidget_WidgetClientNative_filterPixels(
    JNIEnv *e, jclass, jobject bitmap, jintArray kinds, jfloatArray amounts, jfloatArray xs, jfloatArray ys,
    jintArray colors, jfloat scale) {
    if (!bitmap || !kinds || !amounts || !xs || !ys || !colors)
        return;

    jsize n = e->GetArrayLength(kinds);
    if (n <= 0 || n > kMaxFilterSteps || e->GetArrayLength(amounts) != n ||
        e->GetArrayLength(xs) != n || e->GetArrayLength(ys) != n ||
        e->GetArrayLength(colors) != n)
        return;

    jint kind[kMaxFilterSteps], color[kMaxFilterSteps];
    jfloat amount[kMaxFilterSteps], x[kMaxFilterSteps], y[kMaxFilterSteps];

    e->GetIntArrayRegion(kinds, 0, n, kind);
    e->GetIntArrayRegion(colors, 0, n, color);
    e->GetFloatArrayRegion(amounts, 0, n, amount);
    e->GetFloatArrayRegion(xs, 0, n, x);
    e->GetFloatArrayRegion(ys, 0, n, y);

    AndroidBitmapInfo info;
    void *pixels = nullptr;

    if (AndroidBitmap_getInfo(e, bitmap, &info) != ANDROID_BITMAP_RESULT_SUCCESS ||
        info.format != ANDROID_BITMAP_FORMAT_RGBA_8888 ||
        uint64_t(info.width) * info.height > kMaxFilterPixels)
        return;

    if (AndroidBitmap_lockPixels(e, bitmap, &pixels) != ANDROID_BITMAP_RESULT_SUCCESS)
        return;

    twc_filter_pixels(static_cast<uint8_t *>(pixels), int32_t(info.width), int32_t(info.height),
                      info.stride, kind, amount, x, y, color, size_t(n), scale);

    AndroidBitmap_unlockPixels(e, bitmap);
}

// WidgetFileGate: Android 10 compatibility.
// Do not call statx directly: Android 10 may block the statx syscall with seccomp.
// Use fstatat and convert its result to the statx structure expected by the engine.
extern "C" JNIEXPORT jbyteArray JNICALL Java_org_telegram_utils_twidget_WidgetClientNative_statPath(
        JNIEnv *env, jclass, jstring path, jint kind, jint flags, jint mask, jintArray error) {

    const char *chars = env->GetStringUTFChars(path, nullptr);
    if (!chars) return nullptr;

    int at = flags & AT_SYMLINK_NOFOLLOW;

    struct stat st = {};
    struct statx sx = {};

    int result = fstatat(AT_FDCWD, chars, &st, at);
    int failure = result != 0 ? errno : 0;

    env->ReleaseStringUTFChars(path, chars);

    if (failure) {
        jint code = failure;
        env->SetIntArrayRegion(error, 0, 1, &code);
        return nullptr;
    }

    const void *source = nullptr;
    size_t size = 0;

    if (kind == 1) {
        (void) mask;

        sx.stx_mask = STATX_BASIC_STATS;
        sx.stx_blksize = static_cast<uint32_t>(st.st_blksize);
        sx.stx_nlink = static_cast<uint32_t>(st.st_nlink);
        sx.stx_uid = st.st_uid;
        sx.stx_gid = st.st_gid;
        sx.stx_mode = st.st_mode;
        sx.stx_ino = st.st_ino;
        sx.stx_size = st.st_size;
        sx.stx_blocks = st.st_blocks;

        sx.stx_atime.tv_sec = st.st_atim.tv_sec;
        sx.stx_atime.tv_nsec = st.st_atim.tv_nsec;

        sx.stx_mtime.tv_sec = st.st_mtim.tv_sec;
        sx.stx_mtime.tv_nsec = st.st_mtim.tv_nsec;

        sx.stx_ctime.tv_sec = st.st_ctim.tv_sec;
        sx.stx_ctime.tv_nsec = st.st_ctim.tv_nsec;

        sx.stx_rdev_major = major(st.st_rdev);
        sx.stx_rdev_minor = minor(st.st_rdev);
        sx.stx_dev_major = major(st.st_dev);
        sx.stx_dev_minor = minor(st.st_dev);

        source = &sx;
        size = sizeof(sx);
    } else {
        source = &st;
        size = sizeof(st);
    }

    jbyteArray bytes = env->NewByteArray(static_cast<jsize>(size));

    if (bytes) {
        env->SetByteArrayRegion(
            bytes,
            0,
            static_cast<jsize>(size),
            reinterpret_cast<const jbyte *>(source)
        );
    }

    return bytes;
}
