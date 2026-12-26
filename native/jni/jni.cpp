// SPDX-License-Identifier: GPL-2.0-only
#include <android/log.h>
#include <jni.h>
#include <memory>
#include <string>
#include "engine.h"
static JavaVM *g_vm; static jobject g_sink; static jmethodID g_pic; static std::unique_ptr<avrx::Engine> g_e;
struct Env { JNIEnv *e = nullptr; Env() { g_vm->AttachCurrentThread(&e, nullptr); } ~Env() { g_vm->DetachCurrentThread(); } };   // one per native thread, detached when it ends
static std::string str(JNIEnv *e, jstring s) { const char *c = e->GetStringUTFChars(s, nullptr); std::string r(c); e->ReleaseStringUTFChars(s, c); return r; }
extern "C" {
JNIEXPORT jint JNI_OnLoad(JavaVM *vm, void *) { g_vm = vm; return JNI_VERSION_1_6; }
JNIEXPORT void JNICALL Java_com_avatardroid_app_Native_create(JNIEnv *e, jobject, jstring dir, jint threads, jobject sink) {
  if (g_e) return; g_sink = e->NewGlobalRef(sink); g_pic = e->GetMethodID(e->GetObjectClass(sink), "onPicture", "([BZZ)V"); const std::string d = str(e, dir);
  g_e = std::make_unique<avrx::Engine>(avrx::EngineConfig{d + "/tables.bin", d + "/beacons.bin", d + "/commands.bin", threads}, avrx::EngineOut{
    [](const uint8_t *p, size_t n, bool key, bool conf) { thread_local Env t; if (!t.e) return; jbyteArray a = t.e->NewByteArray(jsize(n)); if (!a) { t.e->ExceptionClear(); return; } t.e->SetByteArrayRegion(a, 0, jsize(n), reinterpret_cast<const jbyte *>(p)); t.e->CallVoidMethod(g_sink, g_pic, a, jboolean(key), jboolean(conf)); if (t.e->ExceptionCheck()) t.e->ExceptionClear(); t.e->DeleteLocalRef(a); },
    [](const std::string &s) { __android_log_print(ANDROID_LOG_INFO, "AvatarDROID", "%s", s.c_str()); }});
}
JNIEXPORT jboolean JNICALL Java_com_avatardroid_app_Native_startRadio(JNIEnv *, jobject, jint fd, jint mhz, jint vtx, jboolean bind, jint goggles, jboolean listen) { avrx::RadioTarget t; t.channel_mhz = int(mhz); t.vtx = uint32_t(vtx); t.bind = bool(bind); t.goggles = uint32_t(goggles); t.listen = bool(listen); return g_e && fd >= 0 && g_e->start_radio(fd, t); }
JNIEXPORT jstring JNICALL Java_com_avatardroid_app_Native_channels(JNIEnv *e, jobject) { std::string s; for (const auto &c : avrx::channels()) s += (s.empty() ? "[" : ",") + ("{\"mhz\":" + std::to_string(c.channel_mhz)) + ",\"extra\":" + (c.extra ? "true}" : "false}"); return e->NewStringUTF((s + "]").c_str()); }
JNIEXPORT jboolean JNICALL Java_com_avatardroid_app_Native_startReplay(JNIEnv *e, jobject, jstring path, jboolean loop) { return g_e && g_e->start_replay(str(e, path), loop); }
JNIEXPORT void JNICALL Java_com_avatardroid_app_Native_stop(JNIEnv *, jobject) { if (g_e) g_e->stop(); }
JNIEXPORT jboolean JNICALL Java_com_avatardroid_app_Native_command(JNIEnv *e, jobject, jstring n) { return g_e && g_e->command(str(e, n)); }
JNIEXPORT void JNICALL Java_com_avatardroid_app_Native_power(JNIEnv *, jobject, jint i) { if (g_e) g_e->power(int(i)); }
JNIEXPORT void JNICALL Java_com_avatardroid_app_Native_quality(JNIEnv *, jobject, jboolean m) { if (g_e) g_e->quality(bool(m)); }
JNIEXPORT jshortArray JNICALL Java_com_avatardroid_app_Native_osd(JNIEnv *e, jobject, jint k) { if (!g_e) return nullptr; const auto s = g_e->osd(int(k)); if (s.empty()) return nullptr; jshortArray a = e->NewShortArray(jsize(s.size())); if (a) e->SetShortArrayRegion(a, 0, jsize(s.size()), reinterpret_cast<const jshort *>(s.data())); return a; }
JNIEXPORT jstring JNICALL Java_com_avatardroid_app_Native_status(JNIEnv *e, jobject) { return e->NewStringUTF(g_e ? g_e->status().c_str() : "{}"); }
}
