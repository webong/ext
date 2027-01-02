/* The stream object of the library interface: the host's side of one ext.stream/v2 stream
 * (docs/adr-event-streams.md), {"object":"stream","host":<handle>,...}. It holds the position, so a
 * binding reads, acknowledges, sends and stops, and writes none of the contract again.
 *
 * A call that fails after it was sent closes the guest's session, so the timeout and the cancellation
 * of a read never reach the guest: they are looked at between calls, and each call has call_timeout_ms
 * for itself. A read that finds nothing asks again when the guest signals `ready`, or after poll_ms;
 * a guest that does not signal is asked with a wait instead, for at most a second at a time. One that
 * cannot wait, as its work runs only while it is asked, answers at once: it is asked again after a
 * pause that grows from 5 to 100 ms, or once it has taken input or a stop.
 *
 * The position moves only when a batch arrives whole. After a failure the same read, on this session
 * or in a new one opened with the id and the position, gets the same items. */
#include "interface_stream.h"
#include "host_signal.h"
#include "interface_host.h"
#include "ext_pledge_stream.h"
#include "progress.h"
#include "sync.h"
#include "wire.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

struct ext_interface_stream {
  ext_pledge_host *host;
  void *token; /* holds a host opened through the interface; NULL for the application's own */
  ext_host_listener ready;
  int listening;
  pthread_mutex_t m;
  pthread_cond_t c;
  uint32_t call_timeout_ms, poll_ms;
  char *parameters;   /* the request of a stream not opened yet */
  char *id;           /* as JSON, escaped; NULL until started */
  char *id_text;
  char lifetime[8];   /* "" when resumed: only an open says it */
  int64_t after, ack; /* the last item read, and the last the binding has kept */
  int64_t input;      /* the last input the guest is known to have taken */
  char *sent;         /* the input after it, when its answer was lost */
  char *final;        /* the answer of every read once the end was read */
  uint64_t signals;   /* `ready` calls for this stream */
  int busy[2];        /* a read, and a start or send, is running */
  int closing;
};
enum { READING, SENDING };
enum { FIRST_PAUSE_MS = 5, LONGEST_PAUSE_MS = 100 };

static int64_t mono_ms(void) { return ext_mono_ns() / 1000000; }
static void wait_for(ext_interface_stream *s, int64_t ms) {
  struct timespec t;
#ifdef __APPLE__
  t.tv_sec = (time_t)(ms / 1000);
  t.tv_nsec = (long)(ms % 1000) * 1000000;
  pthread_cond_timedwait_relative_np(&s->c, &s->m, &t);
#else
  clock_gettime(CLOCK_REALTIME, &t);
  int64_t ns = (int64_t)t.tv_nsec + (ms % 1000) * 1000000;
  t.tv_sec += (time_t)(ms / 1000 + ns / 1000000000);
  t.tv_nsec = (long)(ns % 1000000000);
  pthread_cond_timedwait(&s->c, &s->m, &t);
#endif
}

/* The host calls this with the id of a stream that has something, or NULL when it closes. */
static void on_ready(void *user, const char *id) {
  ext_interface_stream *s = user;
  pthread_mutex_lock(&s->m);
  if (!id || (s->id_text && !strcmp(s->id_text, id))) {
    s->signals++;
    pthread_cond_broadcast(&s->c);
  }
  pthread_mutex_unlock(&s->m);
}

static int number_in(yyjson_val *o, const char *key, int64_t least, int64_t most, int64_t *out) {
  yyjson_val *v = yyjson_obj_get(o, key);
  return !v || (ext_int64(v, out) && *out >= least && *out <= most);
}
static ext_pledge_status set_id(ext_interface_stream *s, yyjson_val *id) {
  if (!yyjson_is_str(id) || !yyjson_get_len(id) || yyjson_get_len(id) > 64 ||
      strlen(yyjson_get_str(id)) != yyjson_get_len(id))
    return EXT_PLEDGE_INVALID;
  char *json = yyjson_val_write(id, 0, NULL), *text = strdup(yyjson_get_str(id));
  if (!json || !text) {
    free(json);
    free(text);
    return EXT_PLEDGE_NOMEM;
  }
  pthread_mutex_lock(&s->m); /* on_ready reads it */
  s->id = json, s->id_text = text;
  pthread_mutex_unlock(&s->m);
  return EXT_PLEDGE_OK;
}

ext_pledge_status ext_interface_stream_open(yyjson_val *config, ext_pledge_host *host, ext_interface_stream **out) {
  *out = NULL;
  yyjson_val *parameters = yyjson_obj_get(config, "parameters"), *id = yyjson_obj_get(config, "id");
  int64_t call_timeout = 30000, poll = 5000, after = 0, input = 0;
  if (!EXT_FIELDS(config, "object", "host", "parameters", "id", "after", "input", "call_timeout_ms", "poll_ms") ||
      !parameters == !id || !host == !yyjson_obj_get(config, "host") || (parameters && (yyjson_obj_get(config, "after") || yyjson_obj_get(config, "input"))) ||
      !number_in(config, "call_timeout_ms", 2 * EXT_PLEDGE_EVENT_MAX_WAIT_MS, UINT32_MAX, &call_timeout) ||
      !number_in(config, "poll_ms", 1, UINT32_MAX, &poll) || !number_in(config, "after", 0, INT64_MAX - 1, &after) ||
      !number_in(config, "input", 0, INT64_MAX - 2, &input))
    return EXT_PLEDGE_INVALID;
  ext_interface_stream *s = calloc(1, sizeof *s);
  if (!s)
    return EXT_PLEDGE_NOMEM;
  pthread_mutex_init(&s->m, NULL);
  pthread_cond_init(&s->c, NULL);
  s->call_timeout_ms = (uint32_t)call_timeout;
  s->poll_ms = (uint32_t)poll;
  s->after = after;
  s->input = input;
  ext_pledge_status status = EXT_PLEDGE_OK;
  if (id)
    status = set_id(s, id);
  else if (!(s->parameters = yyjson_val_write(parameters, 0, NULL)))
    status = EXT_PLEDGE_NOMEM;
  s->host = host;
  if (!status && !host) {
    ext_interface_host *owner;
    status = ext_interface_host_borrow(yyjson_obj_get(config, "host"), &owner, &s->token);
    if (!status && !(s->host = ext_interface_host_session(owner)))
      status = EXT_PLEDGE_INVALID; /* a registry */
  }
  if (status) {
    ext_interface_stream_free(s);
    return status;
  }
  s->ready.notify = on_ready;
  s->ready.user = s;
  ext_host_listen(s->host, &s->ready);
  s->listening = 1;
  *out = s;
  return EXT_PLEDGE_OK;
}
void ext_interface_stream_shutdown(ext_interface_stream *s) {
  pthread_mutex_lock(&s->m);
  s->closing = 1;
  pthread_cond_broadcast(&s->c);
  pthread_mutex_unlock(&s->m);
}
void ext_interface_stream_free(ext_interface_stream *s) {
  if (s->listening)
    ext_host_unlisten(s->host, &s->ready);
  if (s->token)
    ext_interface_host_release(s->token);
  pthread_cond_destroy(&s->c);
  pthread_mutex_destroy(&s->m);
  free(s->parameters);
  free(s->id);
  free(s->id_text);
  free(s->sent);
  free(s->final);
  free(s);
}

/* One call of the contract, not under the lock. *doc is the response's document and the result its
 * payload, or the guest's own error. A failure says nothing of whether the guest took the call. */
static ext_pledge_status guest_send(ext_interface_stream *s, const char *op, const char *payload, yyjson_doc **doc,
                                    yyjson_val **result, yyjson_val **error) {
  static const char form[] = "{\"contract\":{\"name\":\"ext.stream\",\"version\":\"v2\"},\"operation\":\"%s\","
                             "\"payload\":%s}";
  *doc = NULL, *result = NULL, *error = NULL;
  size_t size = sizeof form + strlen(op) + strlen(payload);
  char *json = malloc(size);
  if (!json)
    return EXT_PLEDGE_NOMEM;
  int n = snprintf(json, size, form, op, payload);
  ext_pledge_call_options o = {sizeof o, s->call_timeout_ms, NULL, NULL};
  ext_pledge_buffer b = {0};
  ext_pledge_status status =
      ext_pledge_host_call(s->host, (const uint8_t *)json, (size_t)n, &o, &b);
  free(json);
  if (!status && !(*doc = ext_parse(b.data, b.len)))
    status = EXT_PLEDGE_PROTOCOL;
  ext_pledge_buffer_free(&b);
  if (status)
    return status;
  yyjson_val *root = yyjson_doc_get_root(*doc), *answered = yyjson_obj_get(root, "error");
  if (answered && !yyjson_is_null(answered))
    *error = answered;
  else
    *result = yyjson_obj_get(root, "payload");
  return EXT_PLEDGE_OK;
}
/* The same for a stream that is open: what the guest refused is that refusal's status. */
static ext_pledge_status guest_call(ext_interface_stream *s, const char *op, const char *payload, yyjson_doc **doc,
                                    yyjson_val **result, int *refused) {
  static const struct {
    const char *code;
    ext_pledge_status status;
  } codes[] = {{"invalid", EXT_PLEDGE_INVALID},         {"denied", EXT_PLEDGE_DENIED},
               {"not_found", EXT_PLEDGE_NOT_FOUND},     {"stale", EXT_PLEDGE_SEQUENCE},
               {"busy", EXT_PLEDGE_CAPACITY},           {"unsupported", EXT_PLEDGE_UNSUPPORTED}};
  yyjson_val *error;
  *refused = 0;
  ext_pledge_status status = guest_send(s, op, payload, doc, result, &error);
  if (status || !error)
    return status;
  status = EXT_PLEDGE_IO;
  for (size_t i = 0; i < sizeof codes / sizeof codes[0]; i++)
    if (yyjson_equals_str(yyjson_obj_get(error, "code"), codes[i].code))
      status = codes[i].status, *refused = 1;
  yyjson_doc_free(*doc);
  *doc = NULL;
  return status;
}
static ext_pledge_status text_out(const char *json, char **out, size_t *out_len) {
  *out = strdup(json);
  *out_len = strlen(json);
  return *out ? EXT_PLEDGE_OK : EXT_PLEDGE_NOMEM;
}
/* Take the turn of reading or sending, under the lock; 0 when the deadline or the end came first. */
static ext_pledge_status take_turn(ext_interface_stream *s, int turn, int64_t deadline, const ext_pledge_cancel *cancel) {
  for (;;) {
    if (s->closing)
      return EXT_PLEDGE_CLOSED;
    if (ext_pledge_cancel_is_signaled(cancel))
      return EXT_PLEDGE_CANCELED;
    if (!s->busy[turn])
      break;
    int64_t left = deadline - mono_ms();
    if (left <= 0)
      return EXT_PLEDGE_TIMEOUT;
    wait_for(s, left > 50 ? 50 : left);
  }
  s->busy[turn] = 1;
  return EXT_PLEDGE_OK;
}
static void end_turn(ext_interface_stream *s, int turn) {
  s->busy[turn] = 0;
  pthread_cond_broadcast(&s->c);
}

static ext_pledge_status position(ext_interface_stream *s, char **out, size_t *out_len) {
  char json[512];
  pthread_mutex_lock(&s->m);
  snprintf(json, sizeof json, "{\"id\":%s,\"lifetime\":%s%s%s,\"after\":%lld,\"ack\":%lld,\"input\":%lld}",
           s->id ? s->id : "null", *s->lifetime ? "\"" : "", *s->lifetime ? s->lifetime : "null",
           *s->lifetime ? "\"" : "", (long long)s->after, (long long)s->ack, (long long)s->input);
  pthread_mutex_unlock(&s->m);
  return text_out(json, out, out_len);
}

/* {"error":...}: the code and message of the guest, as a failed stream's read has them. */
static ext_pledge_status said(yyjson_val *error, char **out, size_t *out_len) {
  char *json = yyjson_val_write(error, 0, NULL);
  if (!json)
    return EXT_PLEDGE_NOMEM;
  size_t size = strlen(json) + 16;
  if ((*out = malloc(size)))
    *out_len = (size_t)snprintf(*out, size, "{\"error\":%s}", json);
  free(json);
  return *out ? EXT_PLEDGE_OK : EXT_PLEDGE_NOMEM;
}

static ext_pledge_status start(ext_interface_stream *s, const ext_pledge_cancel *cancel, char **out, size_t *out_len) {
  pthread_mutex_lock(&s->m);
  ext_pledge_status status = take_turn(s, SENDING, mono_ms() + s->call_timeout_ms, cancel);
  int started = s->id != NULL;
  pthread_mutex_unlock(&s->m);
  if (status)
    return status;
  if (!started) {
    size_t size = strlen(s->parameters) + 32;
    char *payload = malloc(size);
    yyjson_doc *doc = NULL;
    yyjson_val *result, *error = NULL;
    if (payload) {
      snprintf(payload, size, "{\"parameters\":%s}", s->parameters);
      status = guest_send(s, "open", payload, &doc, &result, &error);
    } else
      status = EXT_PLEDGE_NOMEM;
    if (!status && error)
      status = said(error, out, out_len); /* an answer of the addon's own, passed on whole */
    else if (!status) {
      yyjson_val *lifetime = yyjson_obj_get(result, "lifetime");
      if (!EXT_FIELDS(result, "id", "lifetime") ||
          (!yyjson_equals_str(lifetime, "session") && !yyjson_equals_str(lifetime, "process") &&
           !yyjson_equals_str(lifetime, "durable")))
        status = EXT_PLEDGE_PROTOCOL;
      else {
        pthread_mutex_lock(&s->m);
        snprintf(s->lifetime, sizeof s->lifetime, "%s", yyjson_get_str(lifetime));
        pthread_mutex_unlock(&s->m);
        status = set_id(s, yyjson_obj_get(result, "id"));
        if (status == EXT_PLEDGE_INVALID)
          status = EXT_PLEDGE_PROTOCOL;
      }
    }
    yyjson_doc_free(doc);
    free(payload);
  }
  pthread_mutex_lock(&s->m);
  end_turn(s, SENDING);
  pthread_mutex_unlock(&s->m);
  return status || *out ? status : position(s, out, out_len);
}

/* What a batch says: how many items, all in their place after the position, and whether it is the end. */
static ext_pledge_status check_batch(yyjson_val *batch, int64_t after, int64_t limit, int64_t *count, int *final) {
  yyjson_val *items = yyjson_obj_get(batch, "items"), *state = yyjson_obj_get(batch, "state"),
             *error = yyjson_obj_get(batch, "error"), *item;
  int failed = yyjson_equals_str(state, "failed");
  if (!EXT_FIELDS(batch, "items", "state", "error") || !yyjson_is_arr(items) ||
      (int64_t)yyjson_arr_size(items) > limit || failed != (error != NULL) || (error && !ext_error_valid(error)))
    return EXT_PLEDGE_PROTOCOL;
  *final = failed || yyjson_equals_str(state, "done") || yyjson_equals_str(state, "stopped");
  if (!*final && !yyjson_equals_str(state, "running"))
    return EXT_PLEDGE_PROTOCOL;
  size_t i, n;
  yyjson_arr_foreach(items, i, n, item) {
    int64_t seq;
    if (!EXT_FIELDS(item, "seq", "value") || !yyjson_obj_get(item, "value") ||
        !ext_int64(yyjson_obj_get(item, "seq"), &seq) || seq != after + 1 + (int64_t)i)
      return EXT_PLEDGE_PROTOCOL;
  }
  *count = (int64_t)yyjson_arr_size(items);
  return EXT_PLEDGE_OK;
}
/* A final batch without its items: what a read past the end answers. */
static char *ending(yyjson_val *batch) {
  char *error = yyjson_obj_get(batch, "error") ? yyjson_val_write(yyjson_obj_get(batch, "error"), 0, NULL) : NULL;
  if (yyjson_obj_get(batch, "error") && !error)
    return NULL;
  size_t size = (error ? strlen(error) : 0) + 64;
  char *json = malloc(size);
  if (json)
    snprintf(json, size, "{\"items\":[],\"state\":\"%s\"%s%s}", yyjson_get_str(yyjson_obj_get(batch, "state")),
             error ? ",\"error\":" : "", error ? error : "");
  free(error);
  return json;
}
static const char nothing[] = "{\"items\":[],\"state\":\"running\"}";

static ext_pledge_status read_items(ext_interface_stream *s, yyjson_val *in, const ext_pledge_cancel *cancel,
                                    char **out, size_t *out_len) {
  int64_t timeout = 30000, limit = EXT_PLEDGE_EVENT_MAX_BATCH;
  if (!EXT_FIELDS(in, "timeout_ms", "limit") || !number_in(in, "timeout_ms", 0, UINT32_MAX, &timeout) ||
      !number_in(in, "limit", 1, EXT_PLEDGE_EVENT_MAX_BATCH, &limit))
    return EXT_PLEDGE_INVALID;
  int64_t deadline = mono_ms() + timeout;
  int signaled = ext_host_signals(s->host); /* then a read need not wait in the guest */
  int64_t pause = 0;
  pthread_mutex_lock(&s->m);
  ext_pledge_status status = take_turn(s, READING, deadline, cancel);
  if (status) {
    pthread_mutex_unlock(&s->m);
    return status == EXT_PLEDGE_TIMEOUT ? text_out(nothing, out, out_len) : status;
  }
  while (!status && !*out) {
    if (s->final) {
      status = text_out(s->final, out, out_len);
      break;
    }
    int64_t left = deadline - mono_ms();
    int64_t wait = signaled || left < 0 ? 0 : left < EXT_PLEDGE_EVENT_MAX_WAIT_MS ? left : EXT_PLEDGE_EVENT_MAX_WAIT_MS;
    int64_t after = s->after;
    uint64_t seen = s->signals;
    char payload[640];
    snprintf(payload, sizeof payload, "{\"id\":%s,\"after\":%lld,\"ack\":%lld,\"limit\":%lld,\"wait_ms\":%lld}", s->id,
             (long long)after, (long long)s->ack, (long long)limit, (long long)wait);
    pthread_mutex_unlock(&s->m);
    int64_t asked = mono_ms();
    yyjson_doc *doc;
    yyjson_val *batch;
    int refused, final = 0;
    int64_t count = 0;
    char *text = NULL, *end = NULL;
    size_t len = 0;
    status = guest_call(s, "read", payload, &doc, &batch, &refused);
    if (!status)
      status = check_batch(batch, after, limit, &count, &final);
    if (!status && (!(text = yyjson_val_write(batch, 0, &len)) || (final && !(end = ending(batch)))))
      status = EXT_PLEDGE_NOMEM;
    yyjson_doc_free(doc);
    pthread_mutex_lock(&s->m);
    if (status) {
      free(text);
      free(end);
      break;
    }
    s->after += count;
    s->final = end;
    left = deadline - mono_ms();
    if (count || final || left <= 0) {
      *out = text, *out_len = len;
      break;
    }
    free(text);
    /* Nothing yet. A guest that signals is asked again when it does; the timer covers a lost signal. */
    int64_t now = mono_ms();
    if (signaled || now - asked >= (wait + 1) / 2) /* rounded up: with 1 ms left an answer at once is no wait */
      pause = 0;
    else
      pause = !pause || s->signals != seen ? FIRST_PAUSE_MS : pause * 2 < LONGEST_PAUSE_MS ? pause * 2 : LONGEST_PAUSE_MS;
    int64_t again = now + (signaled ? s->poll_ms : pause);
    for (;;) {
      if (s->closing)
        status = EXT_PLEDGE_CLOSED;
      else if (ext_pledge_cancel_is_signaled(cancel))
        status = EXT_PLEDGE_CANCELED;
      left = (again < deadline ? again : deadline) - mono_ms();
      if (status || s->signals != seen || left <= 0)
        break;
      wait_for(s, cancel && left > 50 ? 50 : left);
    }
    if (!status && s->signals == seen && deadline <= mono_ms())
      status = text_out(nothing, out, out_len);
  }
  end_turn(s, READING);
  pthread_mutex_unlock(&s->m);
  return status;
}

static ext_pledge_status acknowledge(ext_interface_stream *s, yyjson_val *in, char **out, size_t *out_len) {
  int64_t seq = 0;
  if (!EXT_FIELDS(in, "seq") || !yyjson_obj_get(in, "seq") || !number_in(in, "seq", 0, INT64_MAX - 1, &seq))
    return EXT_PLEDGE_INVALID;
  pthread_mutex_lock(&s->m);
  ext_pledge_status status = seq > s->after ? EXT_PLEDGE_INVALID : EXT_PLEDGE_OK;
  if (!status && seq > s->ack)
    s->ack = seq;
  pthread_mutex_unlock(&s->m);
  return status ? status : text_out("null", out, out_len);
}

/* The guest took something, so its work may have something to say: a read that pauses asks now. */
static void nudge(ext_interface_stream *s) {
  if (ext_host_signals(s->host)) /* not under the lock: the host holds its own when it calls on_ready */
    return;
  pthread_mutex_lock(&s->m);
  s->signals++;
  pthread_cond_broadcast(&s->c);
  pthread_mutex_unlock(&s->m);
}

/* Send the input after the last one taken. *settled: the guest answered, either way. */
static ext_pledge_status send_one(ext_interface_stream *s, const char *value, int *settled) {
  size_t size = strlen(value) + strlen(s->id) + 80;
  char *payload = malloc(size);
  *settled = 1;
  if (!payload)
    return EXT_PLEDGE_NOMEM;
  snprintf(payload, size, "{\"id\":%s,\"input\":%lld,\"value\":%s}", s->id, (long long)(s->input + 1), value);
  yyjson_doc *doc;
  yyjson_val *result;
  int refused;
  ext_pledge_status status = guest_call(s, "send", payload, &doc, &result, &refused);
  yyjson_doc_free(doc);
  free(payload);
  *settled = !status || refused;
  if (!status) {
    pthread_mutex_lock(&s->m); /* only the sender writes it; position reads it */
    s->input++;
    pthread_mutex_unlock(&s->m);
    nudge(s);
  }
  return status;
}
static ext_pledge_status send_input(ext_interface_stream *s, yyjson_val *in, const ext_pledge_cancel *cancel, char **out,
                                    size_t *out_len) {
  yyjson_val *given = yyjson_obj_get(in, "value");
  if (!EXT_FIELDS(in, "value") || !given)
    return EXT_PLEDGE_INVALID;
  char *value = yyjson_val_write(given, 0, NULL);
  if (!value)
    return EXT_PLEDGE_NOMEM;
  pthread_mutex_lock(&s->m);
  ext_pledge_status status = take_turn(s, SENDING, mono_ms() + s->call_timeout_ms, cancel);
  pthread_mutex_unlock(&s->m);
  if (status) {
    free(value);
    return status;
  }
  int settled, done = 0;
  if (s->sent) {
    /* The guest may hold this one: its number is settled before another is used. The same value
     * again is the binding repeating it, so that is all there is to send. */
    done = !strcmp(s->sent, value);
    status = send_one(s, s->sent, &settled);
    if (settled) {
      free(s->sent);
      s->sent = NULL;
    }
  }
  if (!status && !done) {
    status = send_one(s, value, &settled);
    if (!settled) {
      s->sent = value;
      value = NULL;
    }
  }
  free(value);
  pthread_mutex_lock(&s->m);
  end_turn(s, SENDING);
  pthread_mutex_unlock(&s->m);
  return status ? status : position(s, out, out_len);
}

static ext_pledge_status end_stream(ext_interface_stream *s, const char *op, char **out, size_t *out_len) {
  char payload[512];
  snprintf(payload, sizeof payload, "{\"id\":%s}", s->id);
  yyjson_doc *doc;
  yyjson_val *result;
  int refused;
  ext_pledge_status status = guest_call(s, op, payload, &doc, &result, &refused);
  yyjson_doc_free(doc);
  if (!status)
    nudge(s);
  return status ? status : text_out("null", out, out_len);
}

ext_pledge_status ext_interface_stream_call(ext_interface_stream *s, const char *op, yyjson_val *in,
                                            const ext_pledge_cancel *cancel, char **out, size_t *out_len) {
  if (!strcmp(op, "start"))
    return start(s, cancel, out, out_len);
  if (!strcmp(op, "position"))
    return position(s, out, out_len);
  int reads = !strcmp(op, "read"), acks = !strcmp(op, "ack"), sends = !strcmp(op, "send"), ends = !strcmp(op, "stop") || !strcmp(op, "close");
  if (!reads && !acks && !sends && !ends)
    return EXT_PLEDGE_UNSUPPORTED;
  pthread_mutex_lock(&s->m);
  int started = s->id != NULL; /* set once, so it is read freely from here on */
  pthread_mutex_unlock(&s->m);
  if (!started)
    return EXT_PLEDGE_INVALID;
  return reads  ? read_items(s, in, cancel, out, out_len)
         : acks ? acknowledge(s, in, out, out_len)
         : sends ? send_input(s, in, cancel, out, out_len)
                 : end_stream(s, op, out, out_len);
}
