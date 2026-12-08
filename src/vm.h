#ifndef TH_VM_H
#define TH_VM_H
#include <stdint.h>
#include "formats.h"

/* What the interpreter needs from the engine. */
typedef struct {
    void *ctx;
    int  (*load_script)(void *ctx, int id, Scn *out);     /* 0 = ok */
    /* media/screen opcodes (3C-48, 61-62 in text, 70-7C, 80-88, A0-A8, B7, BD-C0),
     * shared by bytecode and messages; returns milliseconds the script must wait */
    int  (*cmd)(void *ctx, int op, const uint8_t *args);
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
    int msg_op;
    int op_pos;                 /* position of the message opcode (saved as 0x434D3E) */                 /* 0x69 keeps the text on screen, 0x6A shows the back buffer after it */
    unsigned rnd;
    int wait_ms;
    int nchoices, choice_msg[VM_MAX_CHOICES], choice_target[VM_MAX_CHOICES], choice_slot[VM_MAX_CHOICES];
    int choice_kind;            /* 0x24 or 0x2B */
    char error[128];
} Vm;

int  vm_start(Vm *vm, int scn_id, int entry);
/* Runs until something needs the engine; returns VM_MSG/VM_CHOICE/VM_WAIT/VM_END/VM_ERROR. */
int  vm_run(Vm *vm);
int  vm_resume(Vm *vm, int scn_id, int pos);
void vm_choose(Vm *vm, int index);   /* answer a VM_CHOICE */
void vm_free(Vm *vm);

#endif
