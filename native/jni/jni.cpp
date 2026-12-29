// SPDX-License-Identifier: GPL-2.0-only
#include <android/log.h>
#include <jni.h>
#include <memory>
#include <string>
#include <atomic>
#include <vector>
#include "engine.h"
#include "t4u.h"
static void (*g_out)(const uint8_t *, size_t, int, int); static JavaVM *g_vm; static jobject g_sink; static jmethodID g_pic; static std::unique_ptr<avrx::Engine> g_e;
static std::atomic<bool> g_bu{false};   // the adapter in use is an RTL8812BU: t4u.h instead of the engine
// Attached for as long as the thread lives: attaching for each picture costs time on every one of them.
struct Env { JNIEnv *e = nullptr; Env() { g_vm->AttachCurrentThread(&e, nullptr); } ~Env() { g_vm->DetachCurrentThread(); } };   // one per native thread, detached when it ends
static std::string str(JNIEnv *e, jstring s) { const char *c = e->GetStringUTFChars(s, nullptr); std::string r(c); e->ReleaseStringUTFChars(s, c); return r; }
extern "C" {
JNIEXPORT jint JNI_OnLoad(JavaVM *vm, void *) { g_vm = vm; return JNI_VERSION_1_6; }
JNIEXPORT void JNICALL Java_com_avatardroid_app_Native_create(JNIEnv *e, jobject, jstring dir, jint threads, jobject sink) {
  if (g_e) return; g_sink = e->NewGlobalRef(sink); g_pic = e->GetMethodID(e->GetObjectClass(sink), "onPicture", "([BZZ)V"); const std::string d = str(e, dir);
  // No memory for a picture: this one is lost, the next one may work. A pending exception would stop the app at the next call.
  g_out = [](const uint8_t *p, size_t n, int key, int conf) { thread_local Env t; if (!t.e) return; jbyteArray a = t.e->NewByteArray(jsize(n)); if (!a) { t.e->ExceptionClear(); return; } t.e->SetByteArrayRegion(a, 0, jsize(n), reinterpret_cast<const jbyte *>(p)); t.e->CallVoidMethod(g_sink, g_pic, a, jboolean(key), jboolean(conf)); if (t.e->ExceptionCheck()) t.e->ExceptionClear(); t.e->DeleteLocalRef(a); };
  g_e = std::make_unique<avrx::Engine>(avrx::EngineConfig{d + "/tables.bin", d + "/beacons.bin", d + "/commands.bin", threads}, avrx::EngineOut{
    [](const uint8_t *p, size_t n, bool key, bool conf) { g_out(p, n, key, conf); },
    [](const std::string &s) { __android_log_print(ANDROID_LOG_INFO, "AvatarDROID", "%s", s.c_str()); }});
}
JNIEXPORT jboolean JNICALL Java_com_avatardroid_app_Native_startRadio(JNIEnv *, jobject, jint fd, jint mhz, jint vtx, jboolean bind, jint goggles, jboolean listen, jboolean bu) {
  // Both are stopped, whichever ran: the USB adapter can have only one owner.
  if (g_e) g_e->stop(); t4u_stop(); g_bu = bool(bu);
  if (bu) return g_e && fd >= 0 && !bind && t4u_start(int(fd), int(mhz), uint32_t(goggles), uint32_t(vtx), listen, {g_out, [](const char *s) { __android_log_print(ANDROID_LOG_INFO, "AvatarDROID", "%s", s); }});
  avrx::RadioTarget t; t.channel_mhz = int(mhz); t.vtx = uint32_t(vtx); t.bind = bool(bind); t.goggles = uint32_t(goggles); t.listen = bool(listen); return g_e && fd >= 0 && g_e->start_radio(fd, t); }
JNIEXPORT jstring JNICALL Java_com_avatardroid_app_Native_channels(JNIEnv *e, jobject) { std::string s; for (const auto &c : avrx::channels()) s += (s.empty() ? "[" : ",") + ("{\"mhz\":" + std::to_string(c.channel_mhz)) + ",\"extra\":" + (c.extra ? "true}" : "false}"); return e->NewStringUTF((s + "]").c_str()); }
JNIEXPORT jboolean JNICALL Java_com_avatardroid_app_Native_startReplay(JNIEnv *e, jobject, jstring path, jboolean loop) { t4u_stop(); g_bu = false; return g_e && g_e->start_replay(str(e, path), loop); }
JNIEXPORT void JNICALL Java_com_avatardroid_app_Native_stop(JNIEnv *, jobject) { if (g_bu) t4u_stop(); else if (g_e) g_e->stop(); }
JNIEXPORT jboolean JNICALL Java_com_avatardroid_app_Native_command(JNIEnv *e, jobject, jstring n) { return !g_bu && g_e && g_e->command(str(e, n)); }
JNIEXPORT void JNICALL Java_com_avatardroid_app_Native_power(JNIEnv *, jobject, jint i) { t4u_power(int(i)); if (g_e) g_e->power(int(i)); }
JNIEXPORT void JNICALL Java_com_avatardroid_app_Native_quality(JNIEnv *, jobject, jboolean m) { t4u_quality(m); if (g_e) g_e->quality(bool(m)); }
// 3 + 60 x 22: head and the largest OSD screen (osd.h).
JNIEXPORT jshortArray JNICALL Java_com_avatardroid_app_Native_osd(JNIEnv *e, jobject, jint k) { if (!g_e) return nullptr; std::vector<uint16_t> s; if (g_bu) { s.resize(3 + 60 * 22); s.resize(t4u_osd(int(k), s.data(), s.size())); } else s = g_e->osd(int(k)); if (s.empty()) return nullptr; jshortArray a = e->NewShortArray(jsize(s.size())); if (a) e->SetShortArrayRegion(a, 0, jsize(s.size()), reinterpret_cast<const jshort *>(s.data())); return a; }
JNIEXPORT jstring JNICALL Java_com_avatardroid_app_Native_status(JNIEnv *e, jobject) { if (g_bu) { char b[4096]; if (t4u_status(b, sizeof b)) return e->NewStringUTF(b); } return e->NewStringUTF(g_e ? g_e->status().c_str() : "{}"); }
// 700000: more than 1500 lines of the log can need.
JNIEXPORT jstring JNICALL Java_com_avatardroid_app_Native_log(JNIEnv *e, jobject) { std::vector<char> b(700000); return e->NewStringUTF(t4u_log(b.data(), b.size()) ? b.data() : ""); }
// 4000000 above what is there now: the recording goes on between the two calls.
JNIEXPORT jbyteArray JNICALL Java_com_avatardroid_app_Native_weak(JNIEnv *e, jobject) { std::vector<uint8_t> b(t4u_weak(nullptr, 0) + 4000000); const size_t n = t4u_weak(b.data(), b.size()); if (!n || n > b.size()) return nullptr; jbyteArray a = e->NewByteArray(jsize(n)); if (a) e->SetByteArrayRegion(a, 0, jsize(n), reinterpret_cast<const jbyte *>(b.data())); return a; }
JNIEXPORT void JNICALL Java_com_avatardroid_app_Native_note(JNIEnv *e, jobject, jstring s) { t4u_note(str(e, s).c_str()); }
}
