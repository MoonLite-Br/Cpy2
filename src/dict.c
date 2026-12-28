/* dict.c - insertion-ordered hash table used by dict, set, namespaces and instances.
 *
 * `entries` holds items in insertion order; `index` is an open-addressing table of entry numbers.
 * A deleted entry keeps its index slot (its key becomes V_ERR) so probe chains stay intact; the table is
 * compacted and rehashed when it grows. */
#include <stdlib.h>
#include <string.h>

#include "vm.h"

#define IDX_EMPTY (-1)

static Dict *dict_alloc(ObjKind kind) { return obj_alloc(sizeof(Dict), kind); }

Value dict_new(void) { return val_obj(dict_alloc(K_DICT)); }
Value set_new(void) { return val_obj(dict_alloc(K_SET)); }

static size_t probe_start(const Dict *d, int64_t hash) { return (size_t)hash & (d->icap - 1); }

/* False if a large table cannot be allocated; the dict is then unchanged. */
static bool rebuild(Dict *d, size_t min_entries) {
  size_t ecap = 4;  /* most dicts hold an instance's few attributes */
  while (ecap < min_entries) ecap *= 2;
  size_t icap = ecap * 2;
  bool small = ecap * sizeof(DictEntry) < ((size_t)1 << 20);
  DictEntry *entries = small ? xmalloc(ecap * sizeof(DictEntry)) : malloc(ecap * sizeof(DictEntry));
  int32_t *index = !entries ? NULL : small ? xmalloc(icap * sizeof(int32_t)) : malloc(icap * sizeof(int32_t));
  if (!index) {
    free(entries);
    return false;
  }
  size_t n = 0;
  for (size_t i = 0; i < d->nentries; i++) {
    if (d->entries[i].key.tag != V_ERR) entries[n++] = d->entries[i];
  }
  free(d->entries);
  free(d->index);
  d->entries = entries;
  d->ecap = ecap;
  d->icap = icap;
  d->nentries = n;
  d->index = index;
  for (size_t i = 0; i < icap; i++) d->index[i] = IDX_EMPTY;
  for (size_t i = 0; i < n; i++) {
    size_t slot = probe_start(d, entries[i].hash);
    while (d->index[slot] != IDX_EMPTY) slot = (slot + 1) & (icap - 1);
    d->index[slot] = (int32_t)i;
  }
  return true;
}

static bool keys_identical(Value a, Value b) {
  if (a.tag != b.tag) return false;
  switch (a.tag) {
    case V_NONE: return true;
    case V_BOOL: case V_INT: return a.u.i == b.u.i;
    case V_OBJ: return a.u.o == b.u.o;
    default: return false;
  }
}

bool dict_next_held(const Dict *d, size_t *pos, Value *key, Value *value, int64_t *hash) {
  while (*pos < d->nentries) {
    const DictEntry *e = &d->entries[(*pos)++];
    if (e->key.tag == V_ERR) continue;
    *key = val_incref(e->key);
    *value = val_incref(e->value);
    *hash = e->hash;
    return true;
  }
  return false;
}

/* Returns the index slot holding the key, or the empty slot where it would go (found = false). */
static size_t lookup(VM *vm, Dict *d, Value key, int64_t hash, bool *found, bool *err) {
  *found = false;
  *err = false;
  size_t slot;
restart:
  if (d->icap == 0) (void)rebuild(d, 4);  /* first use, or cleared by an __eq__ below: small, cannot fail */
  slot = probe_start(d, hash);
  for (;;) {
    int32_t ix = d->index[slot];
    if (ix == IDX_EMPTY) return slot;
    DictEntry *e = &d->entries[ix];
    if (e->key.tag != V_ERR && e->hash == hash) {
      if (keys_identical(e->key, key)) {
        *found = true;
        return slot;
      }
      if (e->key.tag == V_OBJ && key.tag == V_OBJ && e->key.u.o->kind == K_STR && key.u.o->kind == K_STR &&
          !e->key.u.o->has_sub && !key.u.o->has_sub) {
        if (str_eq(as_str(e->key), as_str(key))) {
          *found = true;
          return slot;
        }
      } else if (e->key.tag != V_INT || key.tag != V_INT) {
        /* __eq__ may change this very dict: hold the key and start over if the table moved. */
        Value held = val_incref(e->key);
        const DictEntry *entries = d->entries;
        const int32_t *index = d->index;
        int eq = val_eq(vm, held, key);
        val_decref(held);
        if (eq >= 0 && (d->entries != entries || d->index != index || d->index[slot] != ix ||
                        d->entries[ix].key.tag != held.tag || d->entries[ix].key.u.o != held.u.o)) {
          goto restart;
        }
        if (eq < 0) {
          *err = true;
          return slot;
        }
        if (eq) {
          *found = true;
          return slot;
        }
      }
    }
    slot = (slot + 1) & (d->icap - 1);
  }
}

DictEntry *dict_find(VM *vm, Dict *d, Value key, int64_t hash, bool *err) {
  *err = false;
  if (d->used == 0) return NULL;
  bool found;
  size_t slot = lookup(vm, d, key, hash, &found, err);
  if (*err || !found) return NULL;
  return &d->entries[d->index[slot]];
}

Value dict_get(VM *vm, Dict *d, Value key) {
  int64_t h;
  if (val_hash(vm, key, &h) < 0) return VAL_ERR;
  bool err;
  DictEntry *e = dict_find(vm, d, key, h, &err);
  if (err) return VAL_ERR;
  return e ? e->value : VAL_ERR;
}

uint64_t class_epoch = 1;

static void changed(const Dict *d) {
  if (d->watched) class_epoch++;
}

static int insert(VM *vm, Dict *d, Value key, int64_t hash, Value value) {
  changed(d);  /* before the old value goes: its __del__ may look attributes up */
  if (d->icap == 0) (void)rebuild(d, 4);  /* small: cannot fail */
  bool found, err;
  size_t slot = lookup(vm, d, key, hash, &found, &err);
  if (err) return -1;
  if (found) {
    DictEntry *e = &d->entries[d->index[slot]];
    Value old = e->value;
    e->value = val_incref(value);
    val_decref(old);
    return 0;
  }
  if (d->nentries == d->ecap) {
    if (!rebuild(d, d->used + d->used / 2 + 1)) {
      vm_raise(vm, EXC_MemoryError, "out of memory");
      return -1;
    }
    slot = probe_start(d, hash);
    while (d->index[slot] != IDX_EMPTY) slot = (slot + 1) & (d->icap - 1);
  }
  DictEntry *e = &d->entries[d->nentries];
  e->hash = hash;
  e->key = val_incref(key);
  e->value = val_incref(value);
  d->index[slot] = (int32_t)d->nentries;
  d->nentries++;
  d->used++;
  return 0;
}

int dict_set(VM *vm, Dict *d, Value key, Value value) {
  int64_t h;
  if (val_hash(vm, key, &h) < 0) return -1;
  return insert(vm, d, key, h, value);
}

int dict_del(VM *vm, Dict *d, Value key) {
  int64_t h;
  if (val_hash(vm, key, &h) < 0) return -1;
  if (d->used == 0) return 1;
  bool found, err;
  size_t slot = lookup(vm, d, key, h, &found, &err);
  if (err) return -1;
  if (!found) return 1;
  DictEntry *e = &d->entries[d->index[slot]];
  Value k = e->key, v = e->value;
  e->key = VAL_ERR;
  e->value = VAL_NONE;
  d->used--;
  changed(d);
  val_decref(k);
  val_decref(v);
  return 0;
}

Value dict_get_str(Dict *d, Str *key) {
  if (d->used == 0) return VAL_ERR;
  int64_t h = str_hash(key);
  size_t slot = probe_start(d, h);
  for (;;) {
    int32_t ix = d->index[slot];
    if (ix == IDX_EMPTY) return VAL_ERR;
    DictEntry *e = &d->entries[ix];
    if (e->key.tag == V_OBJ && e->hash == h && e->key.u.o->kind == K_STR && str_eq(as_str(e->key), key)) {
      return e->value;
    }
    slot = (slot + 1) & (d->icap - 1);
  }
}

int dict_set_str(Dict *d, Str *key, Value value) {
  return insert(NULL, d, val_obj(key), str_hash(key), value);
}

void dict_clear(Dict *d) {
  changed(d);
  DictEntry *entries = d->entries;
  size_t n = d->nentries;
  free(d->index);
  d->entries = NULL;
  d->index = NULL;
  d->used = d->nentries = d->ecap = d->icap = 0;
  for (size_t i = 0; i < n; i++) {  /* the dict is already empty when a __del__ runs */
    val_decref(entries[i].key);
    val_decref(entries[i].value);
  }
  free(entries);
}

Value dict_get_cstr(Dict *d, const char *key) {
  Value k = str_from_cstr(key);
  Value v = dict_get_str(d, as_str(k));
  val_decref(k);
  return v;
}
