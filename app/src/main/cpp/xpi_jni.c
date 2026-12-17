/* JNI wrapper: org.xpi.os.MainActivity <-> core.c.  Every native call comes from the Android UI thread. */
#include <jni.h>
#include <android/bitmap.h>
#include "core.h"

static JNIEnv *cur_env;
static jobject cur_obj;
static jmethodID m_play, m_vol, m_pcm;

static void play_cb(int id) { if (cur_env && m_play) (*cur_env)->CallVoidMethod(cur_env, cur_obj, m_play, (jint)id); }
static void vol_cb(int level) { if (cur_env && m_vol) (*cur_env)->CallVoidMethod(cur_env, cur_obj, m_vol, (jint)level); }
static void pcm_cb(const int16_t *st, int frames, int rate) {
    if (!cur_env || !m_pcm || frames <= 0) return;
    jshortArray arr = (*cur_env)->NewShortArray(cur_env, frames * 2);
    if (!arr) return;
    (*cur_env)->SetShortArrayRegion(cur_env, arr, 0, frames * 2, (const jshort *)st);
    (*cur_env)->CallVoidMethod(cur_env, cur_obj, m_pcm, arr, (jint)rate);
    (*cur_env)->DeleteLocalRef(cur_env, arr);
}
#define ENTER() do { cur_env = env; cur_obj = self; } while (0)

JNIEXPORT jint JNICALL Java_org_xpi_os_MainActivity_nativeInit(JNIEnv *env, jobject self, jstring path, jobject assets, jint tod) {
    ENTER();
    jclass cls = (*env)->GetObjectClass(env, self);
    m_play = (*env)->GetMethodID(env, cls, "playSound", "(I)V");
    m_vol = (*env)->GetMethodID(env, cls, "setSoundVolume", "(I)V");
    const char *p = (*env)->GetStringUTFChars(env, path, 0);
    const void *a = (*env)->GetDirectBufferAddress(env, assets);
    jlong n = (*env)->GetDirectBufferCapacity(env, assets);
    int r = core_init(p, a, (long)n, (int)tod, play_cb, vol_cb);
    (*env)->ReleaseStringUTFChars(env, path, p);
    return r;
}
JNIEXPORT jint JNICALL Java_org_xpi_os_MainActivity_nativeInitEmu(JNIEnv *env, jobject self, jstring path, jobject img, jint len, jint tod) {
    ENTER();
    jclass cls = (*env)->GetObjectClass(env, self);
    m_pcm = (*env)->GetMethodID(env, cls, "playPcm", "([SI)V");
    const char *p = (*env)->GetStringUTFChars(env, path, 0);
    void *a = (*env)->GetDirectBufferAddress(env, img);
    jlong cap = (*env)->GetDirectBufferCapacity(env, img);
    int r = (a && len > 0 && len <= cap) ? core_init_emu(p, a, (long)len, (int)tod, pcm_cb) : -3;
    (*env)->ReleaseStringUTFChars(env, path, p);
    return r;
}
JNIEXPORT jboolean JNICALL Java_org_xpi_os_MainActivity_nativeChanged(JNIEnv *env, jobject self) { (void)env; (void)self; return core_changed() ? JNI_TRUE : JNI_FALSE; }
JNIEXPORT jstring JNICALL Java_org_xpi_os_MainActivity_nativeError(JNIEnv *env, jobject self) {
    (void)self; const char *e = core_error(); return e ? (*env)->NewStringUTF(env, e) : 0;
}
JNIEXPORT void JNICALL Java_org_xpi_os_MainActivity_nativeFlush(JNIEnv *env, jobject self) { (void)env; (void)self; core_flush(); }
JNIEXPORT jint JNICALL Java_org_xpi_os_MainActivity_nativeWidth(JNIEnv *env, jobject self) { (void)env; (void)self; return core_width(); }
JNIEXPORT jint JNICALL Java_org_xpi_os_MainActivity_nativeHeight(JNIEnv *env, jobject self) { (void)env; (void)self; return core_height(); }
JNIEXPORT void JNICALL Java_org_xpi_os_MainActivity_nativeBootFrame(JNIEnv *env, jobject self, jint n) { ENTER(); core_boot_frame(n); }
JNIEXPORT void JNICALL Java_org_xpi_os_MainActivity_nativeShowDesktop(JNIEnv *env, jobject self) { ENTER(); core_show_desktop(); }
JNIEXPORT void JNICALL Java_org_xpi_os_MainActivity_nativeTick(JNIEnv *env, jobject self, jint s) { ENTER(); core_tick(s); }
JNIEXPORT void JNICALL Java_org_xpi_os_MainActivity_nativePoll(JNIEnv *env, jobject self) { ENTER(); core_poll(); }
JNIEXPORT void JNICALL Java_org_xpi_os_MainActivity_nativePointer(JNIEnv *env, jobject self, jint x, jint y) { ENTER(); core_pointer(x, y); }
JNIEXPORT void JNICALL Java_org_xpi_os_MainActivity_nativeButton(JNIEnv *env, jobject self, jint d) { ENTER(); core_button(d); }
JNIEXPORT void JNICALL Java_org_xpi_os_MainActivity_nativeRButton(JNIEnv *env, jobject self, jint d) { ENTER(); core_rbutton(d); }
JNIEXPORT void JNICALL Java_org_xpi_os_MainActivity_nativeKey(JNIEnv *env, jobject self, jint k) { ENTER(); core_key(k); }
JNIEXPORT void JNICALL Java_org_xpi_os_MainActivity_nativeWheel(JNIEnv *env, jobject self, jint dz) { ENTER(); core_wheel(dz); }
JNIEXPORT jboolean JNICALL Java_org_xpi_os_MainActivity_nativeIsOff(JNIEnv *env, jobject self) { (void)env; (void)self; return core_is_off() ? JNI_TRUE : JNI_FALSE; }
JNIEXPORT void JNICALL Java_org_xpi_os_MainActivity_nativeRender(JNIEnv *env, jobject self, jobject bitmap) {
    (void)self;
    AndroidBitmapInfo info;
    void *px;
    if (AndroidBitmap_getInfo(env, bitmap, &info) < 0 || info.format != ANDROID_BITMAP_FORMAT_RGBA_8888) return;
    if ((int)info.width != core_width() || (int)info.height != core_height()) return;
    if (AndroidBitmap_lockPixels(env, bitmap, &px) < 0) return;
    core_render((uint32_t *)px, (int)(info.stride / 4));
    AndroidBitmap_unlockPixels(env, bitmap);
}
