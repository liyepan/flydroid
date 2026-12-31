/* JNI bridge for the flydroid app. SPDX-License-Identifier: Apache-2.0 */
#include "fd.h"

#include <jni.h>
#include <stdlib.h>
#include <string.h>

static void throw_io(JNIEnv *env, const char *msg) {
    jclass cls = (*env)->FindClass(env, "java/io/IOException");
    if (cls) (*env)->ThrowNew(env, cls, msg);
}

typedef struct {
    JNIEnv *env;
    jobject cb;
    jmethodID mid;
} jprogress;

static void on_progress(const char *stage, int percent, const char *detail, void *user) {
    jprogress *p = user;
    if (!p || !p->cb) return;
    jstring js = (*p->env)->NewStringUTF(p->env, stage ? stage : "");
    jstring jd = (*p->env)->NewStringUTF(p->env, detail ? detail : "");
    (*p->env)->CallVoidMethod(p->env, p->cb, p->mid, js, percent, jd);
    (*p->env)->DeleteLocalRef(p->env, js);
    (*p->env)->DeleteLocalRef(p->env, jd);
}

JNIEXPORT void JNICALL
Java_com_flydroid_app_Native_unpack(JNIEnv *env, jclass cls, jstring zip, jstring out, jobject cb) {
    (void)cls;
    const char *z = (*env)->GetStringUTFChars(env, zip, NULL);
    const char *o = (*env)->GetStringUTFChars(env, out, NULL);
    jprogress p = {0};
    if (cb) {
        p.env = env;
        p.cb = cb;
        jclass c = (*env)->GetObjectClass(env, cb);
        p.mid = (*env)->GetMethodID(env, c, "onProgress", "(Ljava/lang/String;ILjava/lang/String;)V");
    }
    char err[1024] = {0};
    int rc = fd_unpack_update_zip(z, o, cb ? on_progress : NULL, &p, err, sizeof(err));
    (*env)->ReleaseStringUTFChars(env, zip, z);
    (*env)->ReleaseStringUTFChars(env, out, o);
    if (rc) throw_io(env, err[0] ? err : "unpack failed");
}

JNIEXPORT void JNICALL
Java_com_flydroid_app_Native_prepare(JNIEnv *env, jclass cls, jstring root) {
    (void)cls;
    const char *r = (*env)->GetStringUTFChars(env, root, NULL);
    char err[1024] = {0};
    int rc = fd_prepare_guest(r, err, sizeof(err));
    (*env)->ReleaseStringUTFChars(env, root, r);
    if (rc) throw_io(env, err[0] ? err : "prepare failed");
}

JNIEXPORT void JNICALL
Java_com_flydroid_app_Native_setDisplay(JNIEnv *env, jclass cls, jstring root, jint w, jint h, jint density) {
    (void)cls;
    const char *r = (*env)->GetStringUTFChars(env, root, NULL);
    fd_set_display(r, w, h, density);
    (*env)->ReleaseStringUTFChars(env, root, r);
}

JNIEXPORT void JNICALL
Java_com_flydroid_app_Native_blit(JNIEnv *env, jclass cls, jstring root, jint w, jint h, jbyteArray rgba) {
    (void)cls;
    const char *r = (*env)->GetStringUTFChars(env, root, NULL);
    jsize n = rgba ? (*env)->GetArrayLength(env, rgba) : 0;
    jbyte *px = rgba ? (*env)->GetByteArrayElements(env, rgba, NULL) : NULL;
    if (px) {
        fd_fb_write(r, w, h, px, (size_t)n);
        (*env)->ReleaseByteArrayElements(env, rgba, px, JNI_ABORT);
    }
    (*env)->ReleaseStringUTFChars(env, root, r);
}

JNIEXPORT void JNICALL
Java_com_flydroid_app_Native_boot(JNIEnv *env, jclass cls, jstring root, jstring runtime, jstring allow) {
    (void)cls;
    const char *r = (*env)->GetStringUTFChars(env, root, NULL);
    const char *rt = (*env)->GetStringUTFChars(env, runtime, NULL);
    const char *al = allow ? (*env)->GetStringUTFChars(env, allow, NULL) : NULL;
    char err[1024] = {0};
    int rc = fd_boot_guest(r, rt, al, err, sizeof(err));
    (*env)->ReleaseStringUTFChars(env, root, r);
    (*env)->ReleaseStringUTFChars(env, runtime, rt);
    if (allow && al) (*env)->ReleaseStringUTFChars(env, allow, al);
    if (rc) throw_io(env, err[0] ? err : "boot failed");
}

JNIEXPORT jstring JNICALL
Java_com_flydroid_app_Native_status(JNIEnv *env, jclass cls, jstring root) {
    (void)cls;
    const char *r = (*env)->GetStringUTFChars(env, root, NULL);
    char buf[16384];
    fd_boot_status(r, buf, sizeof(buf));
    (*env)->ReleaseStringUTFChars(env, root, r);
    return (*env)->NewStringUTF(env, buf);
}

JNIEXPORT void JNICALL
Java_com_flydroid_app_Native_stop(JNIEnv *env, jclass cls, jstring root) {
    (void)cls;
    const char *r = (*env)->GetStringUTFChars(env, root, NULL);
    fd_boot_stop(r);
    (*env)->ReleaseStringUTFChars(env, root, r);
}

JNIEXPORT jintArray JNICALL
Java_com_flydroid_app_Native_fbInfo(JNIEnv *env, jclass cls, jstring root) {
    (void)cls;
    const char *r = (*env)->GetStringUTFChars(env, root, NULL);
    int w = 0, h = 0, s = 0;
    int rc = fd_fb_info(r, &w, &h, &s);
    (*env)->ReleaseStringUTFChars(env, root, r);
    if (rc) return NULL;
    jintArray arr = (*env)->NewIntArray(env, 3);
    jint v[3] = { w, h, s };
    (*env)->SetIntArrayRegion(env, arr, 0, 3, v);
    return arr;
}

JNIEXPORT jbyteArray JNICALL
Java_com_flydroid_app_Native_fbCopy(JNIEnv *env, jclass cls, jstring root) {
    (void)cls;
    const char *r = (*env)->GetStringUTFChars(env, root, NULL);
    int w = 0, h = 0, s = 0;
    if (fd_fb_info(r, &w, &h, &s)) {
        (*env)->ReleaseStringUTFChars(env, root, r);
        return NULL;
    }
    size_t n = (size_t)w * (size_t)h * 4;
    uint8_t *buf = malloc(n);
    int rc = buf ? fd_fb_copy(r, buf, n) : -1;
    (*env)->ReleaseStringUTFChars(env, root, r);
    if (rc) { free(buf); return NULL; }
    jbyteArray arr = (*env)->NewByteArray(env, (jsize)n);
    (*env)->SetByteArrayRegion(env, arr, 0, (jsize)n, (const jbyte *)buf);
    free(buf);
    return arr;
}

JNIEXPORT void JNICALL
Java_com_flydroid_app_Native_touch(JNIEnv *env, jclass cls, jstring root, jint action, jint x, jint y, jint id) {
    (void)cls;
    const char *r = (*env)->GetStringUTFChars(env, root, NULL);
    fd_touch(r, action, x, y, id);
    (*env)->ReleaseStringUTFChars(env, root, r);
}
