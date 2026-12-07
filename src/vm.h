#ifndef TH_VM_H
#define TH_VM_H
#include <stdint.h>
#include "formats.h"

/* What the interpreter needs from the engine. */
typedef struct {
    void *ctx;
    int  (*load_script)(void *ctx, int id, Scn *out);     /* 0 = ok */
    void (*bg)(void *ctx, int n);                         /* 3C */
    void (*bg_erase)(void *ctx, int mode);                /* 3D */
    void (*fill)(void *ctx, int color);                   /* 3F */
    void (*cg)(void *ctx, int kind, int n);               /* 41 'H' / 42 'V' */
    void (*chr)(void *ctx, int slot, int id);             /* 43 */
    void (*show)(void *ctx, int effect);                  /* 45 */
    void (*cd)(void *ctx, int op, int arg);               /* 80-88 */
    void (*se)(void *ctx, int op, int a, int b);          /* A0-A7 */
    void (*trace)(void *ctx, const char *msg);
} VmHost;

enum { VM_RUN, VM_MSG, VM_CHOICE, VM_WAIT, VM_END, VM_ERROR };

#define VM_MAX_CHOICES 12
typedef struct {
    VmHost host;
    uint8_t var[256];
    Scn scn;
    int scn_id;
    int pos;                    /* byte offset in block 0 */
    int call_stack[16], call_depth;
    int ret_scn[2], ret_entry[2];
    /* result of the last stop */
    int msg;                    /* VM_MSG / VM_CHOICE: message index */
    int wait_ms;
    int nchoices, choice_msg[VM_MAX_CHOICES], choice_target[VM_MAX_CHOICES], choice_slot[VM_MAX_CHOICES];
    int choice_kind;            /* 0x24 or 0x2B */
    char error[128];
} Vm;

int  vm_start(Vm *vm, int scn_id, int entry);
/* Runs until something needs the engine; returns VM_MSG/VM_CHOICE/VM_WAIT/VM_END/VM_ERROR. */
int  vm_run(Vm *vm);
void vm_choose(Vm *vm, int index);   /* answer a VM_CHOICE */
void vm_free(Vm *vm);

#endif
