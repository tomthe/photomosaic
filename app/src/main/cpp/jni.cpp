#include <jni.h>
#include "engine.h"

using namespace mosaic;
#define ENGINE(name) Java_io_github_tomthe_photomosaic_Engine_##name

static PhotoStore* store(jlong h) { return reinterpret_cast<PhotoStore*>(h); }

extern "C" JNIEXPORT jlong JNICALL ENGINE(open)(JNIEnv* env, jobject, jstring path) {
    const char* p = env->GetStringUTFChars(path, nullptr);
    auto* s = new PhotoStore(p);
    env->ReleaseStringUTFChars(path, p);
    if (!s->ok()) { delete s; return 0; }
    return reinterpret_cast<jlong>(s);
}

extern "C" JNIEXPORT jboolean JNICALL ENGINE(add)(JNIEnv* env, jobject, jlong h, jlong id, jlong mtime, jintArray px,
                                                  jint w, jint hgt) {
    if (!px || env->GetArrayLength(px) < (jlong)w * hgt) return store(h)->add(id, mtime, nullptr, 0, 0);
    jint* p = env->GetIntArrayElements(px, nullptr);
    bool ok = store(h)->add(id, mtime, reinterpret_cast<uint32_t*>(p), w, hgt);
    env->ReleaseIntArrayElements(px, p, JNI_ABORT);
    return ok;
}

// Alternating id, modification time.
extern "C" JNIEXPORT jlongArray JNICALL ENGINE(entries)(JNIEnv* env, jobject, jlong h) {
    std::vector<jlong> v;
    for (auto& e : store(h)->entries()) { v.push_back(e.first); v.push_back(e.second); }
    jlongArray a = env->NewLongArray((jsize)v.size());
    env->SetLongArrayRegion(a, 0, (jsize)v.size(), v.data());
    return a;
}

static std::unordered_set<int64_t> toSet(JNIEnv* env, jlongArray a) {
    std::vector<jlong> v(env->GetArrayLength(a));
    env->GetLongArrayRegion(a, 0, (jsize)v.size(), v.data());
    return {v.begin(), v.end()};
}

extern "C" JNIEXPORT void JNICALL ENGINE(retain)(JNIEnv* env, jobject, jlong h, jlongArray ids) {
    store(h)->retain(toSet(env, ids));
}

// Returns the result as JSON, null when cancelled, or a string starting with '!' on errors.
extern "C" JNIEXPORT jstring JNICALL ENGINE(generate)(JNIEnv* env, jobject, jlong h, jintArray px, jint w, jint hgt,
                                                      jfloatArray params, jfloatArray focus, jlongArray allowed,
                                                      jobject listener) {
    jfloat v[10];
    env->GetFloatArrayRegion(params, 0, 10, v);
    Settings s;
    s.tiles = (int)v[0]; s.recolor = v[1]; s.lines = v[2]; s.maxTilt = v[3]; s.variation = v[4];
    s.mirror = v[5] > 0; s.maxUses = (int)v[6]; s.zoom = v[7]; s.style = (int)v[8]; s.lively = v[9];
    std::vector<jfloat> f(env->GetArrayLength(focus));
    env->GetFloatArrayRegion(focus, 0, (jsize)f.size(), f.data());
    for (size_t i = 0; i + 2 < f.size(); i += 3) s.focus.push_back({f[i], f[i + 1], f[i + 2]});
    std::vector<jint> pixels((size_t)w * hgt);
    env->GetIntArrayRegion(px, 0, (jsize)pixels.size(), pixels.data());
    auto ids = toSet(env, allowed);

    jmethodID cb = env->GetMethodID(env->GetObjectClass(listener), "onProgress", "(Ljava/lang/String;F)Z");
    Result r = generate(*store(h), reinterpret_cast<uint32_t*>(pixels.data()), w, hgt, s, &ids,
                        [&](const char* stage, float fr) {
                            jstring str = env->NewStringUTF(stage);
                            bool go = env->CallBooleanMethod(listener, cb, str, fr);
                            env->DeleteLocalRef(str);
                            return go && !env->ExceptionCheck();
                        });
    if (env->ExceptionCheck() || r.error == "cancelled") return nullptr;
    return env->NewStringUTF(r.error.empty() ? toJson(r, *store(h)).c_str() : ("!" + r.error).c_str());
}
