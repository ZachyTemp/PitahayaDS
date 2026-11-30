/* SPDX-License-Identifier: GPL-3.0-or-later */
#include <jni.h>
#include "net/MultiplayerRoom.h"
namespace Room = melonDS::MultiplayerRoom;
namespace {
// Use standard UTF-8 for wire names. Java replaces malformed sequences on receive.
std::string utf8(JNIEnv *env, jstring value) {
    if (!value)
        return {};
    auto cls = env->FindClass("java/lang/String");
    auto get = env->GetMethodID(cls, "getBytes", "(Ljava/lang/String;)[B");
    auto charset = env->NewStringUTF("UTF-8");
    auto bytes = static_cast<jbyteArray>(env->CallObjectMethod(value, get, charset));
    if (!bytes || env->ExceptionCheck())
        return {};
    auto len = env->GetArrayLength(bytes);
    std::string text(len, '\0');
    env->GetByteArrayRegion(bytes, 0, len, reinterpret_cast<jbyte *>(text.data()));
    return text;
}
} // namespace
#define ROOM_METHOD(name) Java_me_magnum_melonds_ui_multiplayer_MultiplayerNative_##name
extern "C" {
JNIEXPORT jboolean JNICALL ROOM_METHOD(host)(JNIEnv *e, jobject, jstring b, jint p, jstring n, jstring proofs) {
    return Room::Host(utf8(e, b), p, utf8(e, n), utf8(e, proofs));
}
JNIEXPORT jboolean JNICALL ROOM_METHOD(join)(JNIEnv *e, jobject, jstring a, jint p, jstring n, jstring proofs) {
    return Room::Join(utf8(e, a), p, utf8(e, n), utf8(e, proofs));
}
JNIEXPORT jboolean JNICALL ROOM_METHOD(joinLocal)(JNIEnv *e, jobject, jstring a, jint p, jstring n) {
    return Room::JoinLocal(utf8(e, a), p, utf8(e, n));
}
JNIEXPORT jboolean JNICALL ROOM_METHOD(usesNetSync)(JNIEnv *, jobject) {
    return Room::FrameSyncEnabled();
}
JNIEXPORT void JNICALL ROOM_METHOD(stop)(JNIEnv *, jobject) {
    Room::Stop();
}
JNIEXPORT jboolean JNICALL ROOM_METHOD(isConnected)(JNIEnv *, jobject) {
    return Room::IsConnected();
}
JNIEXPORT jint JNICALL ROOM_METHOD(localPlayerId)(JNIEnv *, jobject) {
    return Room::LocalPlayerId();
}
JNIEXPORT jobjectArray JNICALL ROOM_METHOD(peers)(JNIEnv *env, jobject) {
    const auto names = Room::Peers();
    auto cls = env->FindClass("java/lang/String");
    auto chars = env->NewStringUTF("UTF-8");
    auto ctor = env->GetMethodID(cls, "<init>", "([BLjava/lang/String;)V");
    auto result = env->NewObjectArray(names.size(), cls, nullptr);
    for (size_t i = 0; i < names.size(); ++i) {
        auto bytes = env->NewByteArray(names[i].size());
        env->SetByteArrayRegion(bytes, 0, names[i].size(),
                                reinterpret_cast<const jbyte *>(names[i].data()));
        auto name = env->NewObject(cls, ctor, bytes, chars);
        env->SetObjectArrayElement(result, i, name);
    }
    return result;
}
JNIEXPORT jstring JNICALL ROOM_METHOD(prepareInternet)(JNIEnv *e, jobject, jstring b, jint p,
                                                       jstring stun, jint sp) {
    auto mapped = Room::PrepareInternet(utf8(e, b), p, utf8(e, stun), sp);
    return mapped.empty() ? nullptr : e->NewStringUTF(mapped.c_str());
}
JNIEXPORT jboolean JNICALL ROOM_METHOD(hostPrepared)(JNIEnv *e, jobject, jstring n, jstring proofs) {
    return Room::HostPrepared(utf8(e, n), utf8(e, proofs));
}
JNIEXPORT jboolean JNICALL ROOM_METHOD(joinPrepared)(JNIEnv *e, jobject, jstring a, jint p, jstring n, jstring proofs) {
    return Room::JoinPrepared(utf8(e, a), p, utf8(e, n), utf8(e, proofs));
}
JNIEXPORT jboolean JNICALL ROOM_METHOD(punchInternet)(JNIEnv *e, jobject, jstring a, jint p) {
    return Room::Punch(utf8(e, a), p);
}
}
