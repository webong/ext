/* Loads Ext's shared ledger, Agenda and pledge globally, then a library with its own static
 * copies, and checks that the two neither export nor take each other's symbols. */
#include <dlfcn.h>
#include <stdint.h>
#include <stdio.h>

typedef struct {
  const void *ledger_code_name;
  const void *agenda_code_name;
  const void *pledge_abi_version;
} ext_embed_functions;
typedef const char *(*embed_check)(ext_embed_functions *);

static int failures = 0;

static void fail(const char *what, const char *detail) {
  fprintf(stderr, "embed: %s%s%s\n", what, detail ? ": " : "", detail ? detail : "");
  failures++;
}

static void *load(const char *path, int mode) {
  void *lib = dlopen(path, RTLD_NOW | mode);
  if (lib == NULL) fail("load", dlerror());
  return lib;
}

static void *find(void *lib, const char *name) {
  dlerror();
  return dlsym(lib, name);
}

int main(void) {
  void *ledger = load(EXT_EMBED_LEDGER, RTLD_GLOBAL);
  void *agenda = load(EXT_EMBED_AGENDA, RTLD_GLOBAL);
  void *pledge = load(EXT_EMBED_PLEDGE, RTLD_GLOBAL);
  void *consumer = load(EXT_EMBED_CONSUMER, RTLD_LOCAL);
  if (failures) return 1;

  static const char *const hidden[] = {"ext_ledger_store_open_memory", "ext_ledger_code_name",
                                       "ext_agenda_abi_version", "ext_agenda_code_name",
                                       "ext_pledge_host_abi_version", "ext_pledge_cancel_create"};
  for (size_t i = 0; i < sizeof hidden / sizeof hidden[0]; i++) {
    void *own = find(consumer, hidden[i]);
    void *shared = find(RTLD_DEFAULT, hidden[i]);
    if (shared == NULL) fail("Ext's shared library does not export", hidden[i]);
    /* dlsym on a handle also searches its dependencies; the consumer has none of Ext's. */
    if (own != NULL) fail("the consumer exports", hidden[i]);
  }

  embed_check check = (embed_check)(uintptr_t)find(consumer, "ext_embed_check");
  if (check == NULL) {
    fail("the consumer does not export ext_embed_check", NULL);
    return 1;
  }
  ext_embed_functions bound = {0};
  const char *err = check(&bound);
  if (err != NULL) fail("embedded call failed", err);
  if (bound.ledger_code_name == find(ledger, "ext_ledger_code_name")) fail("the consumer called Ext's shared ledger", NULL);
  if (bound.agenda_code_name == find(agenda, "ext_agenda_code_name")) fail("the consumer called Ext's shared Agenda", NULL);
  if (bound.pledge_abi_version == find(pledge, "ext_pledge_host_abi_version")) fail("the consumer called Ext's shared pledge", NULL);

  typedef const char *(*code_name)(int);
  code_name shared_name = (code_name)(uintptr_t)find(ledger, "ext_ledger_code_name");
  if (shared_name == NULL || shared_name(0) == NULL) fail("Ext's shared ledger stopped working", NULL);

  dlclose(consumer);
  dlclose(pledge);
  dlclose(agenda);
  dlclose(ledger);
  if (failures) return 1;
  puts("embed: the consumer exports only its own API and uses its own copy of Ext");
  return 0;
}
