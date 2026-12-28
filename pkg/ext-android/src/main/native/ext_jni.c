/* JNI binding for the guest half of the shared C engine. The engine validates the
 * ext.io.pc/v1 envelope and serves the descriptor; Java supplies the handler. */
#include <jni.h>
#include <limits.h>
#include <stdlib.h>
#include <string.h>

#include "ext_pledge_author.h"

/* The Android AAR keeps its existing guest and store footprint. Only desktop
 * JNI on the platforms with same-user native peers references the object API. */
#if !defined(__ANDROID__) && (defined(__APPLE__) || defined(__linux__))
#define EXT_JNI_PEERS 1
#endif

#define CLASS "io/ext/guest/"

typedef struct {
  JavaVM *vm;
  jobject self;       /* global reference to the Guest */
  jmethodID dispatch; /* byte[] dispatch(byte[] request, int remainingMs, Object state) */
} binding;

static JNIEnv *attach(JavaVM *vm, int *attached) {
  JNIEnv *env = NULL;
  *attached = 0;
  jint s = (*vm)->GetEnv(vm, (void **)&env, JNI_VERSION_1_6);
  if (s == JNI_OK) return env;
  if (s != JNI_EDETACHED) return NULL;
#ifdef __ANDROID__
  if ((*vm)->AttachCurrentThread(vm, &env, NULL) != JNI_OK) return NULL;
#else
  if ((*vm)->AttachCurrentThread(vm, (void **)&env, NULL) != JNI_OK) return NULL;
#endif
  *attached = 1;
  return env;
}

static void throw_status(JNIEnv *env, ext_pledge_status status) {
  jclass cls = (*env)->FindClass(env, CLASS "GuestException");
  if (!cls) return;
  jmethodID ctor = (*env)->GetMethodID(env, cls, "<init>", "(I)V");
  if (!ctor) return;
  jobject e = (*env)->NewObject(env, cls, ctor, (jint)status);
  if (e) (*env)->Throw(env, (jthrowable)e);
}

/* Dispatch returns one kind byte (0 payload, 1 public error) then JSON. Any
 * exception or null result is a private failure, which the engine sanitizes. */
static ext_pledge_status handle(void *user, void *call_user, const uint8_t *request,
                         size_t len, uint32_t remaining_ms, ext_pledge_guest_emit emit,
                         void *sink) {
  binding *b = user;
  int attached;
  JNIEnv *env = attach(b->vm, &attached);
  if (!env) return EXT_PLEDGE_IO;
  ext_pledge_status status = EXT_PLEDGE_IO;
  jbyteArray in = (*env)->NewByteArray(env, (jsize)len);
  if (in) {
    (*env)->SetByteArrayRegion(env, in, 0, (jsize)len, (const jbyte *)request);
    /* call_user is the global reference invoke made to the call's state, or NULL. */
    jbyteArray out = (jbyteArray)(*env)->CallObjectMethod(env, b->self, b->dispatch, in,
                                                          (jint)remaining_ms, (jobject)call_user);
    if ((*env)->ExceptionCheck(env)) {
      (*env)->ExceptionClear(env);
    } else if (out) {
      jsize n = (*env)->GetArrayLength(env, out);
      if (n >= 1) {
        uint8_t *copy = malloc((size_t)n);
        if (copy) {
          (*env)->GetByteArrayRegion(env, out, 0, n, (jbyte *)copy);
          status = emit(sink, copy[0], copy + 1, (size_t)n - 1);
          free(copy);
        } else {
          status = EXT_PLEDGE_NOMEM;
        }
      }
      (*env)->DeleteLocalRef(env, out);
    }
    (*env)->DeleteLocalRef(env, in);
  }
  if (attached) (*b->vm)->DetachCurrentThread(b->vm);
  return status;
}

/* One Java Guest: the engine guest plus the binding its handler callback uses. */
typedef struct {
  ext_pledge_guest *guest;
  binding b;
} session;

JNIEXPORT jlong JNICALL Java_io_ext_guest_NativeEngine_create(
    JNIEnv *env, jclass cls, jbyteArray descriptor, jint max_call_ms, jobject guest) {
  (void)cls;
  jsize n = (*env)->GetArrayLength(env, descriptor);
  uint8_t *text = malloc(n ? (size_t)n : 1);
  session *s = calloc(1, sizeof *s);
  if (!text || !s) {
    free(text);
    free(s);
    throw_status(env, EXT_PLEDGE_NOMEM);
    return 0;
  }
  (*env)->GetByteArrayRegion(env, descriptor, 0, n, (jbyte *)text);
  jclass guest_class = (*env)->GetObjectClass(env, guest);
  s->b.dispatch = (*env)->GetMethodID(env, guest_class, "dispatch", "([BILjava/lang/Object;)[B");
  s->b.self = (*env)->NewGlobalRef(env, guest);
  if (!s->b.dispatch || !s->b.self || (*env)->GetJavaVM(env, &s->b.vm) != JNI_OK) {
    if (s->b.self) (*env)->DeleteGlobalRef(env, s->b.self);
    free(text);
    free(s);
    return 0; /* a pending Java exception, if any, propagates */
  }
  ext_pledge_guest_options options = {EXT_PLEDGE_HOST_ABI_VERSION, sizeof options, text, (size_t)n,
                               (uint32_t)max_call_ms, &s->b, handle};
  ext_pledge_status status = ext_pledge_guest_create(&options, &s->guest);
  free(text); /* the engine snapshots the descriptor */
  if (status != EXT_PLEDGE_OK) {
    (*env)->DeleteGlobalRef(env, s->b.self);
    free(s);
    throw_status(env, status);
    return 0;
  }
  return (jlong)(intptr_t)s;
}

static ext_pledge_guest *guest_of(jlong handle) { return ((session *)(intptr_t)handle)->guest; }

JNIEXPORT jbyteArray JNICALL Java_io_ext_guest_NativeEngine_descriptor(
    JNIEnv *env, jclass cls, jlong handle) {
  (void)cls;
  ext_pledge_buffer out = {0};
  ext_pledge_status status = ext_pledge_guest_descriptor(guest_of(handle), &out);
  if (status != EXT_PLEDGE_OK) {
    throw_status(env, status);
    return NULL;
  }
  jbyteArray result = (*env)->NewByteArray(env, (jsize)out.len);
  if (result) (*env)->SetByteArrayRegion(env, result, 0, (jsize)out.len, (const jbyte *)out.data);
  ext_pledge_buffer_free(&out);
  return result;
}

JNIEXPORT jbyteArray JNICALL Java_io_ext_guest_NativeEngine_invoke(
    JNIEnv *env, jclass cls, jlong handle, jbyteArray request, jint timeout_ms, jobject state) {
  (void)cls;
  jsize n = (*env)->GetArrayLength(env, request);
  uint8_t *in = malloc(n ? (size_t)n : 1);
  if (!in) {
    throw_status(env, EXT_PLEDGE_NOMEM);
    return NULL;
  }
  (*env)->GetByteArrayRegion(env, request, 0, n, (jbyte *)in);
  ext_pledge_buffer out = {0};
  /* The state outlives this call's frames on every thread the engine might run the handler on. */
  jobject call_state = state ? (*env)->NewGlobalRef(env, state) : NULL;
  ext_pledge_status status = ext_pledge_guest_invoke(guest_of(handle), in, (size_t)n, (uint32_t)timeout_ms, call_state, &out);
  if (call_state) (*env)->DeleteGlobalRef(env, call_state);
  free(in);
  if (status != EXT_PLEDGE_OK) {
    ext_pledge_buffer_free(&out);
    throw_status(env, status);
    return NULL;
  }
  jbyteArray result = (*env)->NewByteArray(env, (jsize)out.len);
  if (result) (*env)->SetByteArrayRegion(env, result, 0, (jsize)out.len, (const jbyte *)out.data);
  ext_pledge_buffer_free(&out);
  return result;
}

JNIEXPORT jint JNICALL Java_io_ext_guest_NativeEngine_validateJson(
    JNIEnv *env, jclass cls, jbyteArray data) {
  (void)cls;
  jsize n = (*env)->GetArrayLength(env, data);
  uint8_t *in = malloc(n ? (size_t)n : 1);
  if (!in) return EXT_PLEDGE_NOMEM;
  (*env)->GetByteArrayRegion(env, data, 0, n, (jbyte *)in);
  ext_pledge_status status = ext_pledge_host_validate_json(in, (size_t)n);
  free(in);
  return status;
}

JNIEXPORT jint JNICALL Java_io_ext_guest_NativeEngine_endpoint(
    JNIEnv *env, jclass cls, jstring operation, jbyteArray data) {
  (void)cls;
  const char *op = (*env)->GetStringUTFChars(env, operation, NULL);
  if (!op) return EXT_PLEDGE_NOMEM;
  jsize n = (*env)->GetArrayLength(env, data);
  uint8_t *in = malloc(n ? (size_t)n : 1);
  if (!in) {
    (*env)->ReleaseStringUTFChars(env, operation, op);
    return EXT_PLEDGE_NOMEM;
  }
  (*env)->GetByteArrayRegion(env, data, 0, n, (jbyte *)in);
  ext_pledge_buffer out = {0};
  ext_pledge_status status = ext_pledge_services_call(op, in, (size_t)n, &out);
  ext_pledge_buffer_free(&out);
  free(in);
  (*env)->ReleaseStringUTFChars(env, operation, op);
  return status;
}

JNIEXPORT jbyteArray JNICALL Java_io_ext_guest_NativeEngine_service(
    JNIEnv *env, jclass cls, jstring operation, jbyteArray data) {
  (void)cls;
  const char *op = (*env)->GetStringUTFChars(env, operation, NULL);
  if (!op) {
    throw_status(env, EXT_PLEDGE_NOMEM);
    return NULL;
  }
  jsize n = (*env)->GetArrayLength(env, data);
  uint8_t *in = malloc(n ? (size_t)n : 1);
  if (!in) {
    (*env)->ReleaseStringUTFChars(env, operation, op);
    throw_status(env, EXT_PLEDGE_NOMEM);
    return NULL;
  }
  (*env)->GetByteArrayRegion(env, data, 0, n, (jbyte *)in);
  ext_pledge_buffer out = {0};
  ext_pledge_status status = ext_pledge_services_call(op, in, (size_t)n, &out);
  free(in);
  (*env)->ReleaseStringUTFChars(env, operation, op);
  if (status != EXT_PLEDGE_OK) {
    ext_pledge_buffer_free(&out);
    throw_status(env, status);
    return NULL;
  }
  jbyteArray result = NULL;
  if (out.len <= INT_MAX) {
    result = (*env)->NewByteArray(env, (jsize)out.len);
    if (result && out.len) {
      (*env)->SetByteArrayRegion(env, result, 0, (jsize)out.len, (const jbyte *)out.data);
    }
  } else {
    throw_status(env, EXT_PLEDGE_NOMEM);
  }
  ext_pledge_buffer_free(&out);
  return result;
}

JNIEXPORT void JNICALL Java_io_ext_guest_NativeEngine_destroy(
    JNIEnv *env, jclass cls, jlong handle) {
  (void)cls;
  session *s = (session *)(intptr_t)handle;
  if (!s) return;
  ext_pledge_guest_destroy(s->guest);
  (*env)->DeleteGlobalRef(env, s->b.self);
  free(s);
}

#ifdef EXT_JNI_PEERS
static char *peer_input(JNIEnv *env, jbyteArray input, jsize *size) {
  *size = (*env)->GetArrayLength(env, input);
  char *copy = malloc(*size ? (size_t)*size : 1);
  if (!copy) {
    throw_status(env, EXT_PLEDGE_NOMEM);
    return NULL;
  }
  (*env)->GetByteArrayRegion(env, input, 0, *size, (jbyte *)copy);
  if ((*env)->ExceptionCheck(env)) {
    free(copy);
    return NULL;
  }
  return copy;
}
#endif

JNIEXPORT jlong JNICALL Java_io_ext_guest_NativeEngine_peerOpen(
    JNIEnv *env, jclass cls, jbyteArray configuration) {
  (void)cls;
#ifdef EXT_JNI_PEERS
  jsize size;
  char *input = peer_input(env, configuration, &size);
  if (!input) return 0;
  uint64_t handle = 0;
  ext_pledge_status status = ext_pledge_open(input, (size_t)size, &handle);
  free(input);
  if (status != EXT_PLEDGE_OK) throw_status(env, status);
  return (jlong)handle;
#else
  (void)configuration;
  throw_status(env, EXT_PLEDGE_UNSUPPORTED);
  return 0;
#endif
}

JNIEXPORT jbyteArray JNICALL Java_io_ext_guest_NativeEngine_peerCall(
    JNIEnv *env, jclass cls, jlong handle, jstring operation, jbyteArray args) {
  (void)cls;
#ifdef EXT_JNI_PEERS
  const char *op = (*env)->GetStringUTFChars(env, operation, NULL);
  if (!op) return NULL;
  jsize size;
  char *input = peer_input(env, args, &size);
  if (!input) {
    (*env)->ReleaseStringUTFChars(env, operation, op);
    return NULL;
  }
  char *output = NULL;
  size_t output_size = 0;
  ext_pledge_status status = ext_pledge_call((uint64_t)handle, op, input, (size_t)size, &output, &output_size);
  free(input);
  (*env)->ReleaseStringUTFChars(env, operation, op);
  jbyteArray result = NULL;
  if (status == EXT_PLEDGE_OK && output_size <= INT_MAX) {
    result = (*env)->NewByteArray(env, (jsize)output_size);
    if (result && output_size) {
      (*env)->SetByteArrayRegion(env, result, 0, (jsize)output_size, (const jbyte *)output);
    }
  } else {
    throw_status(env, status == EXT_PLEDGE_OK ? EXT_PLEDGE_NOMEM : status);
  }
  ext_pledge_free(output);
  return result;
#else
  (void)handle;
  (void)operation;
  (void)args;
  throw_status(env, EXT_PLEDGE_UNSUPPORTED);
  return NULL;
#endif
}

JNIEXPORT void JNICALL Java_io_ext_guest_NativeEngine_peerClose(
    JNIEnv *env, jclass cls, jlong handle) {
  (void)cls;
#ifdef EXT_JNI_PEERS
  ext_pledge_status status = ext_pledge_close((uint64_t)handle);
  if (status != EXT_PLEDGE_OK && status != EXT_PLEDGE_NOT_FOUND) throw_status(env, status);
#else
  (void)handle;
  throw_status(env, EXT_PLEDGE_UNSUPPORTED);
#endif
}
