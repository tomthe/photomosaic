#include <jni.h>
#include <chrono>
#include "objects.h"
#include "renderer.h"

using namespace mosaic;
#define ENGINE(name) Java_io_github_tomthe_photomosaic_Engine_##name

// The photos in small, and the pieces that were found in them.
struct Library {
    PhotoStore pictures, areas, objects;
    std::timed_mutex finding;  // held while areas are looked for
    std::unique_ptr<ObjectFinder> finder;
    std::mutex looking;        // guards what is known about the last target
    std::vector<uint32_t> target;
    Subject subject;

    explicit Library(const std::string& path)
        : pictures(path), areas(path + ".areas", PhotoStore::PIECES), objects(path + ".objects", PhotoStore::PIECES) {}
    bool ok() const { return pictures.ok() && areas.ok() && objects.ok(); }
};

static Library* library(jlong h) { return reinterpret_cast<Library*>(h); }

// Calls back to Engine.ProgressListener.
static Progress progress(JNIEnv* env, jobject listener) {
    const jmethodID cb = env->GetMethodID(env->GetObjectClass(listener), "onProgress", "(Ljava/lang/String;F)Z");
    return [=](const char* stage, float f) {
        jstring s = env->NewStringUTF(stage);
        const bool go = env->CallBooleanMethod(listener, cb, s, f);
        env->DeleteLocalRef(s);
        return go && !env->ExceptionCheck();
    };
}

extern "C" JNIEXPORT jlong JNICALL ENGINE(open)(JNIEnv* env, jobject, jstring path) {
    const char* p = env->GetStringUTFChars(path, nullptr);
    auto* s = new Library(p);
    env->ReleaseStringUTFChars(path, p);
    if (!s->ok()) { delete s; return 0; }
    return reinterpret_cast<jlong>(s);
}

extern "C" JNIEXPORT jboolean JNICALL ENGINE(add)(JNIEnv* env, jobject, jlong h, jlong id, jlong mtime, jintArray px,
                                                  jint w, jint hgt) {
    if (!px || env->GetArrayLength(px) < (jlong)w * hgt) return library(h)->pictures.add(id, mtime, nullptr, 0, 0);
    jint* p = env->GetIntArrayElements(px, nullptr);
    bool ok = library(h)->pictures.add(id, mtime, reinterpret_cast<uint32_t*>(p), w, hgt);
    env->ReleaseIntArrayElements(px, p, JNI_ABORT);
    return ok;
}

// Id, modification time and number of pieces of each photo that is known, or that was searched for objects.
extern "C" JNIEXPORT jlongArray JNICALL ENGINE(entries)(JNIEnv* env, jobject, jlong h, jboolean objects) {
    std::vector<jlong> v;
    for (auto& p : (objects ? library(h)->objects : library(h)->pictures).snapshot()->photos())
        for (int64_t x : {p.id, p.mtime, (int64_t)p.tw}) v.push_back(x);
    jlongArray a = env->NewLongArray((jsize)v.size());
    env->SetLongArrayRegion(a, 0, (jsize)v.size(), v.data());
    return a;
}

static std::vector<int64_t> toVector(JNIEnv* env, jlongArray a) {
    std::vector<jlong> v(env->GetArrayLength(a));
    env->GetLongArrayRegion(a, 0, (jsize)v.size(), v.data());
    return {v.begin(), v.end()};
}

static std::unordered_set<int64_t> toSet(JNIEnv* env, jlongArray a) {
    const std::vector<int64_t> v = toVector(env, a);
    return {v.begin(), v.end()};
}

extern "C" JNIEXPORT void JNICALL ENGINE(retain)(JNIEnv* env, jobject, jlong h, jlongArray ids) {
    const auto keep = toSet(env, ids);
    for (PhotoStore* s : {&library(h)->pictures, &library(h)->areas, &library(h)->objects}) s->retain(keep);
}

// Finds the areas of photos that have none yet. False if the listener stopped it, what was found is kept.
extern "C" JNIEXPORT jboolean JNICALL ENGINE(findAreas)(JNIEnv* env, jobject, jlong h, jlongArray ids, jobject listener) {
    const Progress go = progress(env, listener);
    std::unique_lock<std::timed_mutex> lock(library(h)->finding, std::defer_lock);
    while (!lock.try_lock_for(std::chrono::milliseconds(50))) if (!go("Finding segments", 0)) return false;
    return updateAreas(*library(h)->pictures.snapshot(), library(h)->areas, toVector(env, ids), go);
}

// Has to be called once before looking for objects.
extern "C" JNIEXPORT jboolean JNICALL ENGINE(prepare)(JNIEnv* env, jobject, jlong h, jbyteArray model) {
    std::vector<jbyte> m(env->GetArrayLength(model));
    env->GetByteArrayRegion(model, 0, (jsize)m.size(), m.data());
    library(h)->finder = std::make_unique<ObjectFinder>((const uint8_t*)m.data(), m.size());
    return library(h)->finder->ok();
}

// Returns the number of objects, or -1 if the photo isn't in the index yet. No pixels: the photo can't be read.
extern "C" JNIEXPORT jint JNICALL ENGINE(findObjects)(JNIEnv* env, jobject, jlong h, jlong id, jlong mtime, jintArray px, jint w, jint hgt) {
    const auto index = library(h)->pictures.snapshot();
    const int i = index->find(id);
    if (i < 0) return -1;
    PackedPieces pieces;
    if (px && env->GetArrayLength(px) >= (jlong)w * hgt) {
        std::vector<jint> pixels((size_t)w * hgt);
        env->GetIntArrayRegion(px, 0, (jsize)pixels.size(), pixels.data());
        pieces = packPieces(index->image(i), library(h)->finder->find((const uint32_t*)pixels.data(), w, hgt));
    }
    library(h)->objects.add(id, mtime, pieces);
    return pieces.count;
}

// Frees memory that is only needed while looking for objects.
extern "C" JNIEXPORT void JNICALL ENGINE(rest)(JNIEnv*, jobject, jlong h) { if (library(h)->finder) library(h)->finder->rest(); }

// Returns the result as JSON, null when cancelled, or a string starting with '!' on errors.
extern "C" JNIEXPORT jstring JNICALL ENGINE(generate)(JNIEnv* env, jobject, jlong h, jintArray px, jint w, jint hgt,
                                                      jfloatArray params, jfloatArray focus, jlongArray allowed,
                                                      jlong own, jobject listener) {
    jfloat v[10];
    env->GetFloatArrayRegion(params, 0, 10, v);
    Settings s;
    s.tiles = (int)v[0]; s.recolor = v[1]; s.lines = v[2]; s.maxTilt = v[3]; s.variation = v[4];
    s.mirror = v[5] > 0; s.maxUses = (int)v[6]; s.style = (int)v[7]; s.lively = v[8]; s.whole = v[9]; s.own = own;
    std::vector<jfloat> f(env->GetArrayLength(focus));
    env->GetFloatArrayRegion(focus, 0, (jsize)f.size(), f.data());
    for (size_t i = 0; i + 2 < f.size(); i += 3) s.focus.push_back({f[i], f[i + 1], f[i + 2]});
    std::vector<jint> pixels((size_t)w * hgt);
    env->GetIntArrayRegion(px, 0, (jsize)pixels.size(), pixels.data());
    auto ids = toSet(env, allowed);

    const auto index = library(h)->pictures.snapshot();
    const auto pieces = s.style == STYLE_SEGMENTS ? library(h)->areas.snapshot() : s.style == STYLE_OBJECTS ? library(h)->objects.snapshot() : nullptr;
    const auto* target = reinterpret_cast<const uint32_t*>(pixels.data());
    Subject subject;
    if (s.style == STYLE_OBJECTS && library(h)->finder) {
        Library& l = *library(h);
        std::lock_guard<std::mutex> lock(l.looking);
        if (l.subject.w != w || l.subject.h != hgt || !std::equal(l.target.begin(), l.target.end(), target)) {
            l.subject = l.finder->subject(target, w, hgt);
            l.finder->rest();
            l.target.assign(target, target + pixels.size());
        }
        subject = l.subject;
    }
    const Result r = generate(*index, target, w, hgt, s, &ids, progress(env, listener), pieces.get(), subject.w ? &subject : nullptr);
    if (env->ExceptionCheck() || r.error == "cancelled") return nullptr;
    return env->NewStringUTF(r.error.empty() ? toJson(r, *index).c_str() : ("!" + r.error).c_str());
}

// Layout of the array: ResultTile.pack() in Model.kt.
static Placed unpack(JNIEnv* env, jfloatArray a) {
    std::vector<float> f(env->GetArrayLength(a));
    env->GetFloatArrayRegion(a, 0, (jsize)f.size(), f.data());
    Placed p{f[0], f[1], f[2], f[3], f[4], f[5], f[6], f[7], f[8], f[9] > 0,
             {f[10], f[11], {f[12], f[13], f[14]}, {f[15], f[17], f[19]}, {f[16], f[18], f[20]}}, {}, {}};
    const size_t end = 22 + 2 * (size_t)f[21];
    for (size_t i = 22; i + 1 < f.size(); i += 2) (i < end ? p.poly : p.clip).push_back({f[i], f[i + 1]});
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
    const auto index = library(handle)->pictures.snapshot();
    const int i = index->find(id);
    const Critical o(env, out);
    if (o.get()) drawTile({o.get(), left, top, w, h, scale}, p, i < 0 ? Image{} : index->image(i), overlap);
}
