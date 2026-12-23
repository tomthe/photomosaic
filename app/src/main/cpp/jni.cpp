#include <jni.h>
#include "renderer.h"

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
    for (auto& p : store(h)->snapshot()->photos()) { v.push_back(p.id); v.push_back(p.mtime); }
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
    s.mirror = v[5] > 0; s.maxUses = (int)v[6]; s.style = (int)v[7]; s.lively = v[8]; s.whole = v[9];
    std::vector<jfloat> f(env->GetArrayLength(focus));
    env->GetFloatArrayRegion(focus, 0, (jsize)f.size(), f.data());
    for (size_t i = 0; i + 2 < f.size(); i += 3) s.focus.push_back({f[i], f[i + 1], f[i + 2]});
    std::vector<jint> pixels((size_t)w * hgt);
    env->GetIntArrayRegion(px, 0, (jsize)pixels.size(), pixels.data());
    auto ids = toSet(env, allowed);

    jmethodID cb = env->GetMethodID(env->GetObjectClass(listener), "onProgress", "(Ljava/lang/String;F)Z");
    const auto index = store(h)->snapshot();
    Result r = generate(*index, reinterpret_cast<uint32_t*>(pixels.data()), w, hgt, s, &ids,
                        [&](const char* stage, float fr) {
                            jstring str = env->NewStringUTF(stage);
                            bool go = env->CallBooleanMethod(listener, cb, str, fr);
                            env->DeleteLocalRef(str);
                            return go && !env->ExceptionCheck();
                        });
    if (env->ExceptionCheck() || r.error == "cancelled") return nullptr;
    return env->NewStringUTF(r.error.empty() ? toJson(r, *index).c_str() : ("!" + r.error).c_str());
}

// Layout of the array: ResultTile.pack() in Model.kt.
static Placed unpack(JNIEnv* env, jfloatArray a) {
    std::vector<float> f(env->GetArrayLength(a));
    env->GetFloatArrayRegion(a, 0, (jsize)f.size(), f.data());
    Placed p{f[0], f[1], f[2], f[3], f[4], f[5], f[6], f[7], f[8], f[9] > 0,
             {f[10], f[11], {f[12], f[13], f[14]}, {f[15], f[17], f[19]}, {f[16], f[18], f[20]}}, {}, {}};
    for (size_t i = 21; i + 1 < f.size(); i += 2) p.poly.push_back({f[i], f[i + 1]});
    return p;
}

// Direct access to the pixels of an array. No other JNI calls are allowed while it exists.
class Critical {
public:
    Critical(JNIEnv* env, jintArray a) : env_(env), a_(a), p_(a ? env->GetPrimitiveArrayCritical(a, nullptr) : nullptr) {}
    ~Critical() { if (p_) env_->ReleasePrimitiveArrayCritical(a_, p_, 0); }
    uint32_t* get() const { return (uint32_t*)p_; }

private:
    JNIEnv* env_;
    jintArray a_;
    void* p_;
};

static bool holds(JNIEnv* env, jintArray a, jint w, jint h) {
    if (a && w > 0 && h > 0 && env->GetArrayLength(a) >= (jlong)w * h) return true;
    env->ThrowNew(env->FindClass("java/lang/IllegalArgumentException"), "Not enough pixels");
    return false;
}

extern "C" JNIEXPORT void JNICALL ENGINE(draw)(JNIEnv* env, jobject, jintArray out, jint left, jint top, jint w, jint h, jfloat scale,
                                               jfloatArray tile, jboolean overlap, jintArray photo, jint pw, jint ph) {
    if (!holds(env, out, w, h) || (photo && !holds(env, photo, pw, ph))) return;
    const Placed p = unpack(env, tile);
    const Critical o(env, out), i(env, photo);
    const Pixels px{i.get(), pw, ph};
    if (o.get()) drawTile({o.get(), left, top, w, h, scale}, p, i.get() ? &px : nullptr, overlap);
}

extern "C" JNIEXPORT void JNICALL ENGINE(sketch)(JNIEnv* env, jobject, jlong handle, jintArray out, jint left, jint top, jint w, jint h,
                                                 jfloat scale, jfloatArray tile, jboolean overlap, jlong id) {
    if (!holds(env, out, w, h)) return;
    const Placed p = unpack(env, tile);
    const auto index = store(handle)->snapshot();
    const int i = index->find(id);
    const Critical o(env, out);
    if (o.get()) drawTile({o.get(), left, top, w, h, scale}, p, i < 0 ? Image{} : index->image(i), overlap);
}
