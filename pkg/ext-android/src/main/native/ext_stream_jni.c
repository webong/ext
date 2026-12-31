/* JNI binding for the addon's side of event streams (ext.stream/v2) in the shared C engine:
 * ext_pledge_event_streams_*. The work of a stream runs on a Java thread; the engine keeps the
 * items, answers the host and calls back into EventStreams.Core. A stream's handle is used by
 * EventStream alone, which lets no call in once the work has finished. */
#include <jni.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "ext_pledge_host.h"
#include "ext_pledge_stream.h"

#define CLASS "io/ext/guest/"

typedef struct {
  JavaVM *vm;
  jobject core; /* global reference to the EventStreams.Core, until the set is destroyed */
  jmethodID begin, ready, stop;
  ext_pledge_event_streams *streams;
} set;

static void throw_status(JNIEnv *env, ext_pledge_status status) {
  jclass cls = (*env)->FindClass(env, CLASS "GuestException");
  if (!cls) return;
  jmethodID ctor = (*env)->GetMethodID(env, cls, "<init>", "(I)V");
  if (!ctor) return;
  jobject e = (*env)->NewObject(env, cls, ctor, (jint)status);
  if (e) (*env)->Throw(env, (jthrowable)e);
}

/* A NUL-terminated copy of the bytes and their length; NULL when there is no memory. */
static char *copy_of(JNIEnv *env, jbyteArray bytes, size_t *len) {
  jsize n = (*env)->GetArrayLength(env, bytes);
  char *copy = malloc((size_t)n + 1);
  if (!copy) return NULL;
  if (n) (*env)->GetByteArrayRegion(env, bytes, 0, n, (jbyte *)copy);
  copy[n] = 0;
  *len = (size_t)n;
  return copy;
}

static jbyteArray array_of(JNIEnv *env, const void *data, size_t len) {
  if (len > INT32_MAX) return NULL;
  jbyteArray result = (*env)->NewByteArray(env, (jsize)len);
  if (result && len) (*env)->SetByteArrayRegion(env, result, 0, (jsize)len, data);
  return result;
}

/* Every callback runs inside a native method below, so on a thread of the VM. */
static JNIEnv *env_of(const set *s) {
  JNIEnv *env = NULL;
  return (*s->vm)->GetEnv(s->vm, (void **)&env, JNI_VERSION_1_6) == JNI_OK ? env : NULL;
}

static ext_pledge_status on_open(void *user, const ext_pledge_call_options *options, const uint8_t *parameters,
                                 size_t len, ext_pledge_event_stream *stream, void **work) {
  set *s = user;
  JNIEnv *env = env_of(s);
  if (!env) return EXT_PLEDGE_IO;
  ext_pledge_status status = EXT_PLEDGE_IO;
  jbyteArray text = array_of(env, parameters, len);
  const char *name = ext_pledge_event_stream_id(stream);
  jbyteArray id = text ? array_of(env, name, strlen(name)) : NULL;
  if (id) {
    /* The EventStream, or null when the open failed; it says why in the opening. */
    jobject made = (*env)->CallObjectMethod(env, s->core, s->begin, (jlong)(intptr_t)stream, id, text,
                                            (jobject)options->value);
    if (!(*env)->ExceptionCheck(env) && made) {
      *work = (*env)->NewGlobalRef(env, made);
      /* Its thread runs already: the stream stands even without the reference. */
      status = EXT_PLEDGE_OK;
    }
    if (made) (*env)->DeleteLocalRef(env, made);
  }
  (*env)->ExceptionClear(env);
  if (id) (*env)->DeleteLocalRef(env, id);
  if (text) (*env)->DeleteLocalRef(env, text);
  return status;
}

static void on_stop(void *user, void *work) {
  set *s = user;
  JNIEnv *env = env_of(s);
  if (!env || !work) return;
  (*env)->CallVoidMethod(env, (jobject)work, s->stop);
  (*env)->ExceptionClear(env);
}

static void on_release(void *user, void *work) {
  JNIEnv *env = env_of(user);
  if (env && work) (*env)->DeleteGlobalRef(env, (jobject)work);
}

static void on_ready(void *user, const char *id) {
  set *s = user;
  JNIEnv *env = env_of(s);
  if (!env) return;
  jbyteArray name = array_of(env, id, strlen(id));
  if (name) {
    (*env)->CallVoidMethod(env, s->core, s->ready, name);
    (*env)->DeleteLocalRef(env, name);
  }
  (*env)->ExceptionClear(env);
}

JNIEXPORT jlong JNICALL Java_io_ext_guest_NativeEngine_streamsCreate(
    JNIEnv *env, jclass cls, jobject core, jclass stream, jint capacity, jint max_items, jint max_inputs,
    jlong max_bytes, jbyteArray lifetime) {
  (void)cls;
  set *s = calloc(1, sizeof *s);
  size_t len;
  char *name = s ? copy_of(env, lifetime, &len) : NULL;
  if (!name) {
    free(s);
    throw_status(env, EXT_PLEDGE_NOMEM);
    return 0;
  }
  jclass type = (*env)->GetObjectClass(env, core);
  s->begin = (*env)->GetMethodID(env, type, "begin", "(J[B[BLjava/lang/Object;)Lio/ext/guest/EventStream;");
  if (s->begin) s->ready = (*env)->GetMethodID(env, type, "ready", "([B)V");
  if (s->ready) s->stop = (*env)->GetMethodID(env, stream, "stop", "()V");
  if (!s->stop || (*env)->GetJavaVM(env, &s->vm) != JNI_OK || !(s->core = (*env)->NewGlobalRef(env, core))) {
    free(name);
    free(s);
    if (!(*env)->ExceptionCheck(env)) throw_status(env, EXT_PLEDGE_NOMEM);
    return 0;
  }
  ext_pledge_event_stream_options options = {0};
  options.struct_size = sizeof options;
  options.capacity = (uint32_t)capacity;
  options.max_items = (uint32_t)max_items;
  options.max_inputs = (uint32_t)max_inputs;
  options.max_bytes = (size_t)max_bytes;
  options.lifetime = name;
  options.user = s;
  options.open = on_open;
  options.stop = on_stop;
  options.release = on_release;
  options.ready = on_ready;
  ext_pledge_status status = ext_pledge_event_streams_create(&options, &s->streams);
  free(name);
  if (status != EXT_PLEDGE_OK) {
    (*env)->DeleteGlobalRef(env, s->core);
    free(s);
    throw_status(env, status);
    return 0;
  }
  return (jlong)(intptr_t)s;
}

/* opening reaches begin; it belongs to this call alone, which runs on this thread. */
JNIEXPORT jbyteArray JNICALL Java_io_ext_guest_NativeEngine_streamsCall(
    JNIEnv *env, jclass cls, jlong handle, jbyteArray scope, jbyteArray operation, jbyteArray payload,
    jint timeout_ms, jobject opening) {
  (void)cls;
  set *s = (set *)(intptr_t)handle;
  size_t scope_len, operation_len, payload_len;
  char *subject = copy_of(env, scope, &scope_len);
  char *name = subject ? copy_of(env, operation, &operation_len) : NULL;
  char *input = name ? copy_of(env, payload, &payload_len) : NULL;
  ext_pledge_buffer out = {0};
  ext_pledge_status status = EXT_PLEDGE_NOMEM;
  if (input) {
    ext_pledge_call_options options = {sizeof options, (uint32_t)timeout_ms, NULL, opening};
    status = ext_pledge_event_streams_call(s->streams, (const uint8_t *)subject, scope_len, name,
                                           (const uint8_t *)input, payload_len, &options, &out);
  }
  free(subject);
  free(name);
  free(input);
  jbyteArray result = status == EXT_PLEDGE_OK ? array_of(env, out.data, out.len) : NULL;
  ext_pledge_buffer_free(&out);
  if (!result && !(*env)->ExceptionCheck(env)) throw_status(env, status == EXT_PLEDGE_OK ? EXT_PLEDGE_NOMEM : status);
  return result;
}

/* The wire's code for a status, or null. */
JNIEXPORT jbyteArray JNICALL Java_io_ext_guest_NativeEngine_streamsError(JNIEnv *env, jclass cls, jint status) {
  (void)cls;
  const char *code = ext_pledge_event_stream_error(status);
  return code ? array_of(env, code, strlen(code)) : NULL;
}

JNIEXPORT void JNICALL Java_io_ext_guest_NativeEngine_streamsClose(JNIEnv *env, jclass cls, jlong handle) {
  (void)env;
  (void)cls;
  ext_pledge_event_streams_close(((set *)(intptr_t)handle)->streams);
}

/* Whether the set is gone; false while work still runs. */
JNIEXPORT jboolean JNICALL Java_io_ext_guest_NativeEngine_streamsDestroy(JNIEnv *env, jclass cls, jlong handle) {
  (void)cls;
  set *s = (set *)(intptr_t)handle;
  if (ext_pledge_event_streams_destroy(s->streams) != EXT_PLEDGE_OK) return JNI_FALSE;
  (*env)->DeleteGlobalRef(env, s->core);
  free(s);
  return JNI_TRUE;
}

static ext_pledge_event_stream *stream_of(jlong handle) { return (ext_pledge_event_stream *)(intptr_t)handle; }

JNIEXPORT jint JNICALL Java_io_ext_guest_NativeEngine_streamWrite(
    JNIEnv *env, jclass cls, jlong handle, jbyteArray value, jint wait_ms) {
  (void)cls;
  size_t len;
  char *json = copy_of(env, value, &len);
  if (!json) return EXT_PLEDGE_NOMEM;
  ext_pledge_status status =
      ext_pledge_event_stream_write(stream_of(handle), (const uint8_t *)json, len, (uint32_t)wait_ms);
  free(json);
  return status;
}

/* The input, or null with why in status[0]. */
JNIEXPORT jbyteArray JNICALL Java_io_ext_guest_NativeEngine_streamInput(
    JNIEnv *env, jclass cls, jlong handle, jint wait_ms, jintArray status) {
  (void)cls;
  ext_pledge_buffer out = {0};
  jint got = ext_pledge_event_stream_input(stream_of(handle), (uint32_t)wait_ms, &out);
  jbyteArray result = got == EXT_PLEDGE_OK ? array_of(env, out.data, out.len) : NULL;
  ext_pledge_buffer_free(&out);
  if (result || !(*env)->ExceptionCheck(env)) (*env)->SetIntArrayRegion(env, status, 0, 1, &got);
  return result;
}

JNIEXPORT jboolean JNICALL Java_io_ext_guest_NativeEngine_streamStopping(JNIEnv *env, jclass cls, jlong handle) {
  (void)env;
  (void)cls;
  return ext_pledge_event_stream_stopping(stream_of(handle)) ? JNI_TRUE : JNI_FALSE;
}

/* code and message may be null. INVALID leaves the stream unfinished. */
JNIEXPORT jint JNICALL Java_io_ext_guest_NativeEngine_streamFinish(
    JNIEnv *env, jclass cls, jlong handle, jbyteArray code, jbyteArray message) {
  (void)cls;
  if (!code) return ext_pledge_event_stream_finish(stream_of(handle), NULL, NULL);
  size_t len, told;
  char *name = copy_of(env, code, &len);
  char *text = name ? copy_of(env, message, &told) : NULL;
  /* A NUL would cut the text short, and without memory for it the caller falls back too. */
  ext_pledge_status status = EXT_PLEDGE_INVALID;
  if (text && strlen(name) == len && strlen(text) == told)
    status = ext_pledge_event_stream_finish(stream_of(handle), name, text);
  free(name);
  free(text);
  return status;
}
