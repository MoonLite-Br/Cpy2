/* traceback.c - traceback and frame objects, and the printing of uncaught exceptions.
 *
 * Every frame an exception leaves (or is caught in) gets a `traceback` node pushed in front of exc.__traceback__,
 * so the chain runs from the outermost frame (the head) inwards through tb_next, as in CPython. A node's `frame`
 * object records the code, the globals and a snapshot of the locals at that moment, so the variables stay
 * available to a handler (and keep their values alive) for as long as the traceback does. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "types.h"
#include "vm_internal.h"

typedef struct TbLine {
  const char *file;
  int line;
  const char *func;
} TbLine;

static bool is_instance_of(Value v, const Class *cls) { return val_is_obj(v, K_INSTANCE) && ((Instance *)v.u.o)->cls == cls; }

static Dict *inst_dict(Value v) { return ((Instance *)v.u.o)->dict; }

/* ---- building the chain ---- */

/* The bound local, cell and free variables of a function frame, in the order of the code's variable tables. */
static Value locals_snapshot(const Frame *f) {
  Value d = dict_new();
  const Code *co = f->code;
  size_t nvar = co->varnames->n, ncell = co->cellnames->n, nfree = co->freenames->n;
  for (size_t i = 0; i < nvar + ncell + nfree; i++) {
    Value v = f->slots[i];
    if (i >= nvar && val_is_obj(v, K_CELL)) v = ((Cell *)v.u.o)->value;
    if (val_is_err(v)) continue;  /* unbound */
    Value name = i < nvar ? co->varnames->items[i] : i < nvar + ncell ? co->cellnames->items[i - nvar] : co->freenames->items[i - nvar - ncell];
    dict_set_str(as_dict(d), as_str(name), v);
  }
  return d;
}

static Value frame_object_new(VM *vm, const Frame *f, int line, int64_t lasti) {
  Value fo = instance_new(vm->frame_class);
  Dict *d = inst_dict(fo);
  Value locals = f->locals ? val_incref(val_obj(f->locals)) : locals_snapshot(f);
  dict_set_str(d, vm->names[N_f_code], val_obj(f->code));
  dict_set_str(d, vm->names[N_f_globals], f->globals ? val_obj(f->globals) : VAL_NONE);
  dict_set_str(d, vm->names[N_f_builtins], val_obj(vm->builtins));
  dict_set_str(d, vm->names[N_f_locals], locals);
  dict_set_str(d, vm->names[N_f_lineno], val_int(line));
  dict_set_str(d, vm->names[N_f_lasti], val_int(lasti));
  dict_set_str(d, vm->names[N_f_back], VAL_NONE);
  val_decref(locals);
  return fo;
}

void tb_unwind_reset(VM *vm) {
  val_set(&vm->unwind_frame, VAL_NONE);
  vm->unwind_caller = NULL;
}

void vm_error_save(VM *vm, ErrorState *st) {
  st->exc = vm->exc;
  st->unwind_frame = vm->unwind_frame;
  st->unwind_caller = vm->unwind_caller;
  vm->exc = VAL_ERR;
  vm->unwind_frame = VAL_NONE;
  vm->unwind_caller = NULL;
}

void vm_error_restore(VM *vm, const ErrorState *st) {
  tb_unwind_reset(vm);
  vm->exc = st->exc;
  vm->unwind_frame = st->unwind_frame;
  vm->unwind_caller = st->unwind_caller;
}

void tb_add(VM *vm, Frame *f, size_t pc) {
  const Code *co = f->code;
  int line = pc > 0 && pc <= co->ninstr ? (int)co->lines[pc - 1] : co->firstline;
  int64_t lasti = pc > 0 ? (int64_t)pc - 1 : 0;
  Value fo = frame_object_new(vm, f, line, lasti);
  Value node = instance_new(vm->traceback_class);
  /* everything below runs no Python code, so vm->exc and the chain cannot change underneath */
  Value exc = vm->exc;
  if (!val_is_obj(exc, K_INSTANCE)) {
    val_decref(node);
    val_decref(fo);
    return;
  }
  Dict *ed = inst_dict(exc);
  Value old = dict_get_str(ed, vm->names[N_traceback]);
  bool chained = !val_is_err(old) && is_instance_of(old, vm->traceback_class);
  if (chained && vm->unwind_caller == f && is_instance_of(vm->unwind_frame, vm->frame_class)) {
    /* the previous node of this exception belongs to the frame that `f` called: link it back to `f` */
    Value oframe = dict_get_str(inst_dict(old), vm->names[N_tb_frame]);
    if (!val_is_err(oframe) && oframe.u.o == vm->unwind_frame.u.o) dict_set_str(inst_dict(vm->unwind_frame), vm->names[N_f_back], fo);
  }
  Dict *nd = inst_dict(node);
  dict_set_str(nd, vm->names[N_tb_next], chained ? old : VAL_NONE);
  dict_set_str(nd, vm->names[N_tb_frame], fo);
  dict_set_str(nd, vm->names[N_tb_lineno], val_int(line));
  dict_set_str(nd, vm->names[N_tb_lasti], val_int(lasti));
  dict_set_str(ed, vm->names[N_traceback], node);
  val_decref(node);
  val_set(&vm->unwind_frame, fo);  /* keeps fo (and so its owner chain) for the link above */
  vm->unwind_caller = f->back;
}

/* ---- the classes ---- */

static bool is_tb_node(VM *vm, Value v) { return is_instance_of(v, vm->traceback_class); }

/* traceback(tb_next, tb_frame, tb_lasti, tb_lineno), like types.TracebackType in CPython. */
static Value tbo_init(VM *vm, const CallArgs *a) {
  if (a->nkw) return vm_raise(vm, EXC_TypeError, "traceback() takes no keyword arguments%s", "");
  if (a->npos != 5 || !is_tb_node(vm, a->pos[0])) return vm_raise(vm, EXC_TypeError, "traceback() takes exactly 4 arguments (%zu given)", a->npos ? a->npos - 1 : 0);
  Value next = a->pos[1], frame = a->pos[2], lasti = a->pos[3], lineno = a->pos[4];
  if (next.tag != V_NONE && !is_tb_node(vm, next)) return vm_raise(vm, EXC_TypeError, "expected traceback object or None, got '%s'", val_type_name(vm, next));
  if (!is_instance_of(frame, vm->frame_class)) return vm_raise(vm, EXC_TypeError, "TracebackType() argument 'tb_frame' must be frame, not %s", val_type_name(vm, frame));
  if (lasti.tag != V_INT || lineno.tag != V_INT) return vm_raise(vm, EXC_TypeError, "an integer is required%s", "");
  Dict *d = inst_dict(a->pos[0]);
  dict_set_str(d, vm->names[N_tb_next], next);
  dict_set_str(d, vm->names[N_tb_frame], frame);
  dict_set_str(d, vm->names[N_tb_lasti], lasti);
  dict_set_str(d, vm->names[N_tb_lineno], lineno);
  return VAL_NONE;
}

static Value tbo_repr(VM *vm, const CallArgs *a) {
  (void)vm;
  char buf[64];
  snprintf(buf, sizeof buf, "<traceback object at %p>", a->npos ? (void *)a->pos[0].u.o : NULL);
  return str_from_cstr(buf);
}

static Value fro_init(VM *vm, const CallArgs *a) {
  (void)a;
  return vm_raise(vm, EXC_TypeError, "cannot create 'frame' instances%s", "");
}

static Value fro_repr(VM *vm, const CallArgs *a) {
  if (a->npos != 1 || !is_instance_of(a->pos[0], vm->frame_class)) return vm_raise(vm, EXC_TypeError, "descriptor '__repr__' requires a 'frame' object%s", "");
  Dict *d = inst_dict(a->pos[0]);
  Value code = dict_get_str(d, vm->names[N_f_code]), line = dict_get_str(d, vm->names[N_f_lineno]);
  char buf[512];
  if (val_is_err(code) || !val_is_obj(code, K_CODE) || val_is_err(line) || line.tag != V_INT) snprintf(buf, sizeof buf, "<frame at %p>", (void *)a->pos[0].u.o);
  else snprintf(buf, sizeof buf, "<frame at %p, file '%.200s', line %lld, code %.100s>", (void *)a->pos[0].u.o, ((Code *)code.u.o)->filename->data, (long long)line.u.i, ((Code *)code.u.o)->name->data);
  return str_from_cstr(buf);
}

/* BaseException.with_traceback(tb): sets __traceback__ and returns the exception. */
static Value exc_with_traceback(VM *vm, const CallArgs *a) {
  if (a->npos != 2 || !val_is_obj(a->pos[0], K_INSTANCE)) return vm_raise(vm, EXC_TypeError, "with_traceback() takes exactly one argument%s", "");
  Value tb = a->pos[1];
  if (tb.tag != V_NONE && !is_tb_node(vm, tb)) return vm_raise(vm, EXC_TypeError, "__traceback__ must be a traceback or None%s", "");
  dict_set_str(inst_dict(a->pos[0]), vm->names[N_traceback], tb);
  return val_incref(a->pos[0]);
}

void tb_init(VM *vm) {
  static const MethodDef tb_defs[] = {{"__init__", tbo_init}, {"__repr__", tbo_repr}};
  static const MethodDef frame_defs[] = {{"__init__", fro_init}, {"__repr__", fro_repr}};
  static const MethodDef exc_defs[] = {{"with_traceback", exc_with_traceback}};
  register_methods(vm, vm->traceback_class, tb_defs, sizeof tb_defs / sizeof *tb_defs);
  register_methods(vm, vm->frame_class, frame_defs, sizeof frame_defs / sizeof *frame_defs);
  register_methods(vm, vm->exc_class[EXC_BaseException], exc_defs, sizeof exc_defs / sizeof *exc_defs);
}

/* ---- reading the chain ---- */

/* One node: the entry it stands for and the next one. False when the node does not hold what tb_add stores
 * (a hand-built or tampered object). The strings belong to the code object the node keeps alive. */
static bool tb_read(VM *vm, Value node, TbLine *out, Value *next) {
  Dict *d = inst_dict(node);
  Value fr = dict_get_str(d, vm->names[N_tb_frame]);
  Value ln = dict_get_str(d, vm->names[N_tb_lineno]);
  Value nx = dict_get_str(d, vm->names[N_tb_next]);
  if (val_is_err(fr) || !is_instance_of(fr, vm->frame_class) || val_is_err(ln) || ln.tag != V_INT) return false;
  Value code = dict_get_str(inst_dict(fr), vm->names[N_f_code]);
  if (val_is_err(code) || !val_is_obj(code, K_CODE)) return false;
  const Code *co = (const Code *)code.u.o;
  *out = (TbLine){co->filename->data, (int)ln.u.i, co->name->data};
  *next = val_is_err(nx) ? VAL_NONE : nx;
  return true;
}

static Value tb_next_of(VM *vm, Value node) {
  Value nx = dict_get_str(inst_dict(node), vm->names[N_tb_next]);
  return val_is_err(nx) ? VAL_NONE : nx;
}

/* The entries of exc.__traceback__, outermost first (malloc'd; *n of them). A cyclic chain, which only
 * hand-built nodes can make, is cut where it repeats. */
static TbLine *tb_collect(VM *vm, Value exc, size_t *n) {
  size_t cap = 16, cnt = 0;
  TbLine *es = xmalloc(cap * sizeof *es);
  Value node = exc_attr(exc, vm->names[N_traceback]), slow = node;
  for (size_t step = 0; is_tb_node(vm, node);) {
    if (cnt == cap) {
      cap *= 2;
      es = xrealloc(es, cap * sizeof *es);
    }
    Value next;
    if (!tb_read(vm, node, &es[cnt], &next)) break;
    cnt++;
    node = next;
    if (++step % 2 == 0) {
      slow = tb_next_of(vm, slow);
      if (slow.tag == V_OBJ && node.tag == V_OBJ && slow.u.o == node.u.o) break;
    }
  }
  *n = cnt;
  return es;
}

/* ---- printing ---- */

static bool source_line(const char *path, int line, char *buf, size_t cap) {
  FILE *fp = fopen(path, "r");
  if (!fp) return false;
  bool ok = false;
  for (int i = 1; fgets(buf, (int)cap, fp); i++) {
    if (i == line) {
      ok = true;
      break;
    }
  }
  fclose(fp);
  if (!ok) return false;
  size_t n = strlen(buf);
  while (n && (buf[n - 1] == '\n' || buf[n - 1] == '\r')) buf[--n] = 0;
  return true;
}

static void print_tb_header(FILE *out, bool color) { fprintf(out, "%sTraceback (most recent call last):%s\n", color ? "\x1b[1m" : "", color ? "\x1b[0m" : ""); }

#define TB_SOURCE_MAX 200   /* longer source lines are cut (with "...") */
#define TB_MESSAGE_MAX 4000 /* longer exception messages are cut */
#define TB_REPEAT_SHOWN 3   /* identical consecutive frames shown before collapsing */

static void print_tb_line(FILE *out, bool color, const TbLine *e) {
  fprintf(out, "  %sFile \"%s\", line %d, in %s%s\n", color ? "\x1b[36m" : "", e->file, e->line, e->func, color ? "\x1b[0m" : "");
  char buf[512];
  if (source_line(e->file, e->line, buf, sizeof buf)) {
    const char *p = buf;
    while (*p == ' ' || *p == '\t') p++;
    size_t n = strlen(p);
    if (n > TB_SOURCE_MAX) fprintf(out, "    %.*s...\n", TB_SOURCE_MAX, p);
    else fprintf(out, "    %s\n", p);
  }
}

/* Prints frames outermost first; runs of identical frames collapse like CPython's "[Previous line repeated N more times]". */
static void print_tb_entries(FILE *out, bool color, const TbLine *es, size_t n) {
  size_t run = 0;
  for (size_t i = 0; i < n; i++) {
    bool same = i && es[i].line == es[i - 1].line && !strcmp(es[i].file, es[i - 1].file) && !strcmp(es[i].func, es[i - 1].func);
    run = same ? run + 1 : 1;
    if (run <= TB_REPEAT_SHOWN) {
      print_tb_line(out, color, &es[i]);
    } else if (i + 1 == n || es[i + 1].line != es[i].line || strcmp(es[i + 1].file, es[i].file) || strcmp(es[i + 1].func, es[i].func)) {
      size_t extra = run - TB_REPEAT_SHOWN;
      fprintf(out, "  [Previous line repeated %zu more time%s]\n", extra, extra == 1 ? "" : "s");
    }
  }
}

/* Prints `exc` with the chain that led to it; each exception shows its own __traceback__. */
static void print_exc(VM *vm, FILE *out, bool color, Value exc, int depth) {
  if (depth < 32 && val_is_obj(exc, K_INSTANCE)) {
    Value cause = exc_attr(exc, vm->names[N_cause]);
    Value ctx = exc_attr(exc, vm->names[N_context]);
    Value suppress = exc_attr(exc, vm->names[N_suppress_context]);
    if (val_is_obj(cause, K_INSTANCE)) {
      print_exc(vm, out, color, cause, depth + 1);
      fprintf(out, "\nThe above exception was the direct cause of the following exception:\n\n");
    } else if (val_is_obj(ctx, K_INSTANCE) && !(suppress.tag == V_BOOL && suppress.u.i)) {
      print_exc(vm, out, color, ctx, depth + 1);
      fprintf(out, "\nDuring handling of the above exception, another exception occurred:\n\n");
    }
  }
  size_t n = 0;
  TbLine *es = tb_collect(vm, exc, &n);
  if (n) {
    print_tb_header(out, color);
    print_tb_entries(out, color, es, n);
  }
  free(es);
  char *msg = NULL;
  Value keep = val_incref(exc);
  Value saved = vm->exc;
  vm->exc = VAL_ERR;
  vm_exc_message(vm, keep, &msg);
  vm->exc = saved;
  size_t mlen = strlen(msg);
  if (mlen > TB_MESSAGE_MAX) fprintf(out, "%s%.*s... [%zu more characters]%s\n", color ? "\x1b[1;31m" : "", TB_MESSAGE_MAX, msg, mlen - TB_MESSAGE_MAX, color ? "\x1b[0m" : "");
  else fprintf(out, "%s%s%s\n", color ? "\x1b[1;31m" : "", msg, color ? "\x1b[0m" : "");
  free(msg);
  if (val_is_obj(exc, K_INSTANCE) && ((Instance *)exc.u.o)->dict) {
    Value notes = dict_get_cstr(((Instance *)exc.u.o)->dict, "__notes__");
    for (size_t i = 0; val_is_obj(notes, K_LIST) && i < as_list(notes)->n; i++) {
      if (val_is_str(as_list(notes)->items[i])) fprintf(out, "%s\n", as_str(as_list(notes)->items[i])->data);
    }
  }
  val_decref(keep);
}

static bool is_group(Value exc) {
  return val_is_obj(exc, K_INSTANCE) && !val_is_err(instance_field((const Instance *)exc.u.o, "_exceptions"));
}

/* An exception group is a tree; lib/traceback.cpi draws it. False if that failed, so that the plain form is shown. */
static bool print_group(VM *vm) {
  Value exc = val_incref(vm->exc);
  vm_clear_error(vm);
  bool done = false;
  Value mod = import_name(vm, "traceback", 0, VAL_NONE, NULL);
  if (!val_is_err(mod)) {
    Value fn = dict_get_cstr(((ModuleObj *)mod.u.o)->dict, "print_exception");
    if (!val_is_err(fn)) {
      Value r = vm_call1(vm, fn, exc);
      done = !val_is_err(r);
      val_decref(r);
    }
    val_decref(mod);
  }
  vm_clear_error(vm);
  val_set(&vm->exc, exc);  /* the caller still looks at it */
  return done;
}

void vm_print_traceback(VM *vm, FILE *out) {
  if (out == stderr) fflush(stdout);  /* keep what print() wrote ahead of the traceback */
  bool color = isatty(fileno(out));
  if (val_is_err(vm->exc)) {
    fprintf(out, "%sUnknown error%s\n", color ? "\x1b[1;31m" : "", color ? "\x1b[0m" : "");
    return;
  }
  if (out == stderr && is_group(vm->exc) && print_group(vm)) return;
  print_exc(vm, out, color, vm->exc, 0);
}
