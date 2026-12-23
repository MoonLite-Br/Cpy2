/* mod_dictparts.c - `_dictparts`: snapshots of a dict's keys, values and items for the view classes of
 * lib/_dictviews.cpi. */
#include "types.h"
#include "vm_internal.h"

static Value m_part(VM *vm, const CallArgs *a) {
  if (args_count(vm, a, "part", 2, 2) < 0) return VAL_ERR;
  if (!val_is_obj(a->pos[0], K_DICT) || a->pos[1].tag != V_INT) {
    vm_raise(vm, EXC_TypeError, "%s", "part(dict, mode) takes a dict and 0, 1 or 2");
    return VAL_ERR;
  }
  int64_t mode = a->pos[1].u.i;
  if (mode < 0 || mode > 2) {
    vm_raise(vm, EXC_ValueError, "%s", "mode must be 0, 1 or 2");
    return VAL_ERR;
  }
  return dict_snapshot(as_dict(a->pos[0]), (int)mode);
}

Value mod_dictparts_init(VM *vm) {
  Value m = mod_create(vm, "_dictparts");
  mod_def(vm, m, "part", m_part);
  return m;
}
