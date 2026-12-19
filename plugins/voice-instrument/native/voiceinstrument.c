// Voice Instrument — native part.
//
// Discord records the mic through OpenSL ES. OpenSL objects are reached through tables of
// function pointers (vtables) that libOpenSLES shares between every object of a kind.
// We patch those tables so that, for audio *recorders* only, we see each filled mic buffer
// right before Discord's own callback reads it, and mix our synthesised instrument audio
// into it in place.
//
// Chain: Engine.CreateAudioRecorder -> remember recorder + its PCM format
//        Object.GetInterface(recorder, ANDROIDSIMPLEBUFFERQUEUE) -> patch the buffer queue vtable
//        BufferQueue.Enqueue -> remember which buffers are queued (FIFO)
//        BufferQueue.RegisterCallback -> wrap Discord's callback with ours
//        our callback -> pop oldest buffer (now full of mic audio), mix instrument, call Discord's
//
// The OpenSL ES vtable-patching technique is adapted from jaxman's Voice Changer
// (https://github.com/sugar-stained/valenced-voice-changer, GPL-3.0). The synthesis engine
// (synth.h) and the space/mic model (fx.h) are original to this plugin.

#include <jni.h>
#include <SLES/OpenSLES.h>
#include <SLES/OpenSLES_Android.h>
#include <android/log.h>
#include <math.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

#include "synth.h"
#include "fx.h"

#define TAG "VoiceInstrument"
#define LOGI(...) __android_log_print(ANDROID_LOG_INFO, TAG, __VA_ARGS__)

#define MAX_RECORDERS 8
#define MAX_QUEUED 16

typedef struct {
    SLObjectItf object;
    SLAndroidSimpleBufferQueueItf queue;
    int channels;
    int rate;
    int bits;
    int isFloat;
    slAndroidSimpleBufferQueueCallback appCallback;
    void *appContext;
    const void *buffers[MAX_QUEUED];
    SLuint32 sizes[MAX_QUEUED];
    int head, count;
    int used;
} Recorder;

static Recorder g_rec[MAX_RECORDERS];
static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;

static atomic_int g_created = 0;
static atomic_int g_queues = 0;
static atomic_long g_buffers = 0;
static atomic_int g_version = 1;
static char g_format[96] = "none";
static char g_installError[160] = "";
static int g_installed = 0;

// Original function pointers.
static SLresult (*orig_CreateAudioRecorder)(SLEngineItf, SLObjectItf *, SLDataSource *, SLDataSink *,
                                            SLuint32, const SLInterfaceID *, const SLboolean *);
static SLresult (*orig_GetInterface)(SLObjectItf, const SLInterfaceID, void *);
static void (*orig_Destroy)(SLObjectItf);
static SLresult (*orig_Enqueue)(SLAndroidSimpleBufferQueueItf, const void *, SLuint32);
static SLresult (*orig_Clear)(SLAndroidSimpleBufferQueueItf);
static SLresult (*orig_RegisterCallback)(SLAndroidSimpleBufferQueueItf, slAndroidSimpleBufferQueueCallback, void *);
static struct SLAndroidSimpleBufferQueueItf_ *g_bqVtable = NULL;

static int make_writable(void *addr, size_t len) {
    long page = sysconf(_SC_PAGESIZE);
    uintptr_t start = (uintptr_t)addr & ~(uintptr_t)(page - 1);
    uintptr_t end = ((uintptr_t)addr + len + page - 1) & ~(uintptr_t)(page - 1);
    return mprotect((void *)start, end - start, PROT_READ | PROT_WRITE);
}

static Recorder *find_by_object(SLObjectItf obj) {
    for (int i = 0; i < MAX_RECORDERS; i++)
        if (g_rec[i].used && g_rec[i].object == obj) return &g_rec[i];
    return NULL;
}

static Recorder *find_by_queue(SLAndroidSimpleBufferQueueItf q) {
    for (int i = 0; i < MAX_RECORDERS; i++)
        if (g_rec[i].used && g_rec[i].queue == q) return &g_rec[i];
    return NULL;
}

// ---------------------------------------------------------------- mix ring

// Instrument audio rendered by the Kotlin side (mono floats at the recorder rate) and
// consumed here, mixed into the mic buffer. Single producer / single consumer.
#define MIX_SIZE (1 << 18)
static float g_mix[MIX_SIZE];
static atomic_uint g_mixW = 0, g_mixR = 0;
static atomic_int g_mixVol = 800; // per mille
static atomic_int g_mixRate = 48000;

static void mix_into(Recorder *r, void *buf, SLuint32 size) {
    if (!buf || size == 0) return;
    unsigned rd = atomic_load(&g_mixR), w = atomic_load(&g_mixW);
    if (rd == w) return;
    float vol = atomic_load(&g_mixVol) / 1000.f;
    int ch = r->channels > 0 ? r->channels : 1;
    int isF = r->isFloat && r->bits == 32;
    SLuint32 n = isF ? size / 4 : size / 2;
    for (SLuint32 i = 0; i < n && rd != w; i += ch) {
        float m = g_mix[rd & (MIX_SIZE - 1)] * vol;
        rd++;
        for (int c = 0; c < ch && i + c < n; c++) {
            if (isF) {
                float v = ((float *)buf)[i + c] + m;
                ((float *)buf)[i + c] = v > 1.f ? 1.f : (v < -1.f ? -1.f : v);
            } else {
                float v = ((int16_t *)buf)[i + c] / 32768.f + m;
                if (v > 1.f) v = 1.f; else if (v < -1.f) v = -1.f;
                ((int16_t *)buf)[i + c] = (int16_t)(v * 32767.f);
            }
        }
    }
    atomic_store(&g_mixR, rd);
}

// ---------------------------------------------------------------- monitor ring

// "Hear yourself": the Engine's render loop also pushes here so the Kotlin Monitor can play
// the same rendered audio into headphones without rendering (and advancing voices) twice.
#define MON_SIZE (1 << 16)
static float g_mon[MON_SIZE];
static atomic_uint g_monW = 0, g_monR = 0;
static atomic_int g_monOn = 0;

static inline void monitor_push(const float *stereo, int frames) {
    if (!atomic_load(&g_monOn)) return;
    unsigned w = atomic_load(&g_monW);
    for (int i = 0; i < frames; i++) {
        g_mon[(w + i) & (MON_SIZE - 1)] = (stereo[i * 2] + stereo[i * 2 + 1]) * 0.5f;
    }
    atomic_store(&g_monW, w + (unsigned)frames);
}

// ---------------------------------------------------------------- buffer queue hooks

static void our_callback(SLAndroidSimpleBufferQueueItf q, void *ctx) {
    Recorder *r = (Recorder *)ctx;
    const void *buf = NULL;
    SLuint32 size = 0;
    pthread_mutex_lock(&g_lock);
    if (r->count > 0) {
        buf = r->buffers[r->head];
        size = r->sizes[r->head];
        r->head = (r->head + 1) % MAX_QUEUED;
        r->count--;
    }
    slAndroidSimpleBufferQueueCallback cb = r->appCallback;
    void *appCtx = r->appContext;
    pthread_mutex_unlock(&g_lock);

    if (buf) {
        mix_into(r, (void *)buf, size);
        atomic_fetch_add(&g_buffers, 1);
    }
    if (cb) cb(q, appCtx);
}

static SLresult hook_Enqueue(SLAndroidSimpleBufferQueueItf self, const void *buf, SLuint32 size) {
    pthread_mutex_lock(&g_lock);
    Recorder *r = find_by_queue(self);
    if (r && r->count < MAX_QUEUED) {
        int tail = (r->head + r->count) % MAX_QUEUED;
        r->buffers[tail] = buf;
        r->sizes[tail] = size;
        r->count++;
    }
    pthread_mutex_unlock(&g_lock);
    SLresult res = orig_Enqueue(self, buf, size);
    if (res != SL_RESULT_SUCCESS && r) {
        pthread_mutex_lock(&g_lock);
        if (r->count > 0) r->count--;
        pthread_mutex_unlock(&g_lock);
    }
    return res;
}

static SLresult hook_Clear(SLAndroidSimpleBufferQueueItf self) {
    pthread_mutex_lock(&g_lock);
    Recorder *r = find_by_queue(self);
    if (r) { r->head = 0; r->count = 0; }
    pthread_mutex_unlock(&g_lock);
    return orig_Clear(self);
}

static SLresult hook_RegisterCallback(SLAndroidSimpleBufferQueueItf self, slAndroidSimpleBufferQueueCallback cb, void *ctx) {
    pthread_mutex_lock(&g_lock);
    Recorder *r = find_by_queue(self);
    if (r) { r->appCallback = cb; r->appContext = ctx; }
    pthread_mutex_unlock(&g_lock);
    if (r && cb) return orig_RegisterCallback(self, our_callback, r);
    return orig_RegisterCallback(self, cb, ctx);
}

static void patch_queue_vtable(SLAndroidSimpleBufferQueueItf q) {
    struct SLAndroidSimpleBufferQueueItf_ *vt = (struct SLAndroidSimpleBufferQueueItf_ *)*q;
    if (vt == g_bqVtable) return;
    if (g_bqVtable != NULL) { LOGI("second buffer queue vtable seen, not patched"); return; }
    if (make_writable(vt, sizeof(*vt)) != 0) { LOGI("mprotect bq vtable failed"); return; }
    orig_Enqueue = vt->Enqueue;
    orig_Clear = vt->Clear;
    orig_RegisterCallback = vt->RegisterCallback;
    vt->Enqueue = hook_Enqueue;
    vt->Clear = hook_Clear;
    vt->RegisterCallback = hook_RegisterCallback;
    g_bqVtable = vt;
    LOGI("buffer queue vtable patched");
}

// ---------------------------------------------------------------- object / engine hooks

static SLresult hook_GetInterface(SLObjectItf self, const SLInterfaceID iid, void *pInterface) {
    SLresult res = orig_GetInterface(self, iid, pInterface);
    if (res != SL_RESULT_SUCCESS || pInterface == NULL) return res;
    if (iid == NULL) return res;
    if (iid != SL_IID_ANDROIDSIMPLEBUFFERQUEUE &&
        memcmp(iid, SL_IID_ANDROIDSIMPLEBUFFERQUEUE, sizeof(struct SLInterfaceID_)) != 0) return res;

    pthread_mutex_lock(&g_lock);
    Recorder *r = find_by_object(self);
    if (r) {
        SLAndroidSimpleBufferQueueItf q = *(SLAndroidSimpleBufferQueueItf *)pInterface;
        r->queue = q;
        patch_queue_vtable(q);
        atomic_fetch_add(&g_queues, 1);
    }
    pthread_mutex_unlock(&g_lock);
    return res;
}

static void hook_Destroy(SLObjectItf self) {
    pthread_mutex_lock(&g_lock);
    Recorder *r = find_by_object(self);
    if (r) memset(r, 0, sizeof(*r));
    pthread_mutex_unlock(&g_lock);
    orig_Destroy(self);
}

static SLresult hook_CreateAudioRecorder(SLEngineItf self, SLObjectItf *pRecorder, SLDataSource *src, SLDataSink *sink,
                                         SLuint32 n, const SLInterfaceID *ids, const SLboolean *req) {
    SLresult res = orig_CreateAudioRecorder(self, pRecorder, src, sink, n, ids, req);
    if (res != SL_RESULT_SUCCESS || pRecorder == NULL || *pRecorder == NULL) return res;
    atomic_fetch_add(&g_created, 1);

    int channels = 1, rate = 48000, bits = 16, isFloat = 0;
    if (sink && sink->pFormat) {
        SLuint32 type = *(SLuint32 *)sink->pFormat;
        if (type == SL_DATAFORMAT_PCM) {
            SLDataFormat_PCM *f = (SLDataFormat_PCM *)sink->pFormat;
            channels = (int)f->numChannels; rate = (int)(f->samplesPerSec / 1000); bits = (int)f->bitsPerSample;
        } else if (type == SL_ANDROID_DATAFORMAT_PCM_EX) {
            SLAndroidDataFormat_PCM_EX *f = (SLAndroidDataFormat_PCM_EX *)sink->pFormat;
            channels = (int)f->numChannels; rate = (int)(f->sampleRate / 1000); bits = (int)f->bitsPerSample;
            isFloat = f->representation == SL_ANDROID_PCM_REPRESENTATION_FLOAT;
        }
    }

    pthread_mutex_lock(&g_lock);
    for (int i = 0; i < MAX_RECORDERS; i++) {
        if (!g_rec[i].used) {
            memset(&g_rec[i], 0, sizeof(Recorder));
            g_rec[i].used = 1;
            g_rec[i].object = *pRecorder;
            g_rec[i].channels = channels;
            g_rec[i].rate = rate;
            g_rec[i].bits = bits;
            g_rec[i].isFloat = isFloat;
            break;
        }
    }
    snprintf(g_format, sizeof(g_format), "%dHz x%d %dbit%s", rate, channels, bits, isFloat ? " float" : "");
    pthread_mutex_unlock(&g_lock);
    LOGI("recorder created: %s", g_format);
    return res;
}

static const char *install(void) {
    if (g_installed) return "already installed";
    SLObjectItf engineObj = NULL;
    SLresult res = slCreateEngine(&engineObj, 0, NULL, 0, NULL, NULL);
    if (res != SL_RESULT_SUCCESS) {
        snprintf(g_installError, sizeof(g_installError), "slCreateEngine failed (%u)", (unsigned)res);
        return g_installError;
    }
    (*engineObj)->Realize(engineObj, SL_BOOLEAN_FALSE);
    SLEngineItf engine = NULL;
    res = (*engineObj)->GetInterface(engineObj, SL_IID_ENGINE, &engine);
    if (res != SL_RESULT_SUCCESS || engine == NULL) {
        (*engineObj)->Destroy(engineObj);
        snprintf(g_installError, sizeof(g_installError), "GetInterface(ENGINE) failed (%u)", (unsigned)res);
        return g_installError;
    }

    struct SLObjectItf_ *objVt = (struct SLObjectItf_ *)*engineObj;
    struct SLEngineItf_ *engVt = (struct SLEngineItf_ *)*engine;
    void (*destroyOwn)(SLObjectItf) = objVt->Destroy;

    if (make_writable(objVt, sizeof(*objVt)) != 0 || make_writable(engVt, sizeof(*engVt)) != 0) {
        destroyOwn(engineObj);
        snprintf(g_installError, sizeof(g_installError), "mprotect failed");
        return g_installError;
    }
    orig_GetInterface = objVt->GetInterface;
    orig_Destroy = objVt->Destroy;
    orig_CreateAudioRecorder = engVt->CreateAudioRecorder;
    objVt->GetInterface = hook_GetInterface;
    objVt->Destroy = hook_Destroy;
    engVt->CreateAudioRecorder = hook_CreateAudioRecorder;

    // Our temporary engine is no longer needed; the patched tables stay.
    destroyOwn(engineObj);
    g_installed = 1;
    LOGI("OpenSL hooks installed");
    return "ok";
}

// ---------------------------------------------------------------- JNI

JNIEXPORT jstring JNICALL Java_app_voidvo_voiceinstrument_Native_install(JNIEnv *env, jclass cls) {
    (void)cls;
    return (*env)->NewStringUTF(env, install());
}

JNIEXPORT jstring JNICALL Java_app_voidvo_voiceinstrument_Native_status(JNIEnv *env, jclass cls) {
    (void)cls;
    char out[256];
    snprintf(out, sizeof(out), "installed %s, OpenSL recorders %d, queues %d, buffers changed %ld, format %s",
             g_installed ? "yes" : "no", atomic_load(&g_created), atomic_load(&g_queues),
             (long)atomic_load(&g_buffers), g_format);
    return (*env)->NewStringUTF(env, out);
}

JNIEXPORT jint JNICALL Java_app_voidvo_voiceinstrument_Native_recorders(JNIEnv *env, jclass cls) {
    (void)env; (void)cls;
    return atomic_load(&g_created);
}

JNIEXPORT void JNICALL Java_app_voidvo_voiceinstrument_Native_initEngine(JNIEnv *env, jclass cls) {
    (void)env; (void)cls;
    synth_init();
    fx_init();
}

JNIEXPORT void JNICALL Java_app_voidvo_voiceinstrument_Native_setParams(JNIEnv *env, jclass cls,
                                                                         jfloat distance, jfloat room, jfloat mic, jfloat volume) {
    (void)env; (void)cls;
    fx_set_params(distance, room, mic, volume);
}

JNIEXPORT void JNICALL Java_app_voidvo_voiceinstrument_Native_noteOn(JNIEnv *env, jclass cls,
                                                                      jint instrument, jfloat midi, jfloat velocity) {
    (void)env; (void)cls;
    synth_note_on(instrument, midi, velocity);
}

JNIEXPORT void JNICALL Java_app_voidvo_voiceinstrument_Native_noteOff(JNIEnv *env, jclass cls,
                                                                       jint instrument, jfloat midi) {
    (void)env; (void)cls;
    synth_note_off(instrument, midi);
}

JNIEXPORT void JNICALL Java_app_voidvo_voiceinstrument_Native_allOff(JNIEnv *env, jclass cls) {
    (void)env; (void)cls;
    synth_all_off();
}

JNIEXPORT void JNICALL Java_app_voidvo_voiceinstrument_Native_resetFx(JNIEnv *env, jclass cls) {
    (void)env; (void)cls;
    fx_reset();
}

JNIEXPORT jint JNICALL Java_app_voidvo_voiceinstrument_Native_activeVoices(JNIEnv *env, jclass cls) {
    (void)env; (void)cls;
    int n = 0;
    for (int i = 0; i < MAX_VOICES; i++) if (g_synth.voices[i].active) n++;
    return n;
}

/** Renders `frames` stereo frames (interleaved L,R) of the synth + space/mic model into out. */
JNIEXPORT jint JNICALL Java_app_voidvo_voiceinstrument_Native_render(JNIEnv *env, jclass cls, jfloatArray out, jint frames) {
    (void)cls;
    if (frames <= 0) return 0;
    jsize max = (*env)->GetArrayLength(env, out);
    if (frames * 2 > max) frames = max / 2;
    if (frames <= 0) return 0;
    jfloat *p = (*env)->GetFloatArrayElements(env, out, NULL);
    if (!p) return 0;
    synth_render(p, frames);
    fx_process(p, frames);
    monitor_push(p, frames);
    (*env)->ReleaseFloatArrayElements(env, out, p, 0);
    return frames;
}

JNIEXPORT void JNICALL Java_app_voidvo_voiceinstrument_Native_setMonitor(JNIEnv *env, jclass cls, jboolean on) {
    (void)env; (void)cls;
    atomic_store(&g_monR, atomic_load(&g_monW));
    atomic_store(&g_monOn, on ? 1 : 0);
}

/** Copies the newest rendered audio (mono, 48 kHz) into out. Drops old audio to stay live. */
JNIEXPORT jint JNICALL Java_app_voidvo_voiceinstrument_Native_readMonitor(JNIEnv *env, jclass cls, jfloatArray out, jint maxBacklog) {
    (void)cls;
    jsize max = (*env)->GetArrayLength(env, out);
    unsigned w = atomic_load(&g_monW), r = atomic_load(&g_monR);
    if (w - r > (unsigned)maxBacklog) r = w - (unsigned)maxBacklog;
    unsigned avail = w - r;
    if ((jsize)avail > max) avail = (unsigned)max;
    if (avail == 0) return 0;
    jfloat *p = (*env)->GetFloatArrayElements(env, out, NULL);
    if (!p) return 0;
    for (unsigned i = 0; i < avail; i++) p[i] = g_mon[(r + i) & (MON_SIZE - 1)];
    (*env)->ReleaseFloatArrayElements(env, out, p, 0);
    atomic_store(&g_monR, r + avail);
    return (jint)avail;
}

/** Queues mono instrument samples (at the recorder rate) to be mixed into the call. */
JNIEXPORT jint JNICALL Java_app_voidvo_voiceinstrument_Native_mixPush(JNIEnv *env, jclass cls, jfloatArray in, jint n) {
    (void)cls;
    unsigned w = atomic_load(&g_mixW), r = atomic_load(&g_mixR);
    unsigned space = MIX_SIZE - (w - r);
    if ((unsigned)n > space) n = (jint)space;
    if (n <= 0) return 0;
    jfloat *p = (*env)->GetFloatArrayElements(env, in, NULL);
    if (!p) return 0;
    for (jint i = 0; i < n; i++) g_mix[(w + (unsigned)i) & (MIX_SIZE - 1)] = p[i];
    (*env)->ReleaseFloatArrayElements(env, in, p, JNI_ABORT);
    atomic_store(&g_mixW, w + (unsigned)n);
    return n;
}

JNIEXPORT jint JNICALL Java_app_voidvo_voiceinstrument_Native_mixPending(JNIEnv *env, jclass cls) {
    (void)env; (void)cls;
    return (jint)(atomic_load(&g_mixW) - atomic_load(&g_mixR));
}

JNIEXPORT void JNICALL Java_app_voidvo_voiceinstrument_Native_mixClear(JNIEnv *env, jclass cls) {
    (void)env; (void)cls;
    atomic_store(&g_mixR, atomic_load(&g_mixW));
}

JNIEXPORT void JNICALL Java_app_voidvo_voiceinstrument_Native_mixVolume(JNIEnv *env, jclass cls, jfloat vol) {
    (void)env; (void)cls;
    int v = (int)(vol * 1000.f);
    atomic_store(&g_mixVol, v < 0 ? 0 : (v > 2000 ? 2000 : v));
}

JNIEXPORT void JNICALL Java_app_voidvo_voiceinstrument_Native_setMixRate(JNIEnv *env, jclass cls, jint rate) {
    (void)env; (void)cls;
    if (rate >= 8000 && rate <= 48000) atomic_store(&g_mixRate, rate);
}

JNIEXPORT jint JNICALL Java_app_voidvo_voiceinstrument_Native_mixRate(JNIEnv *env, jclass cls) {
    (void)env; (void)cls;
    return atomic_load(&g_mixRate);
}
