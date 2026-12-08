/* Scenario bytecode interpreter (LVNS3.EXE 0x40CA90). See docs/scn.md.
 * Variables live in var[] (0x434D60 in the original). */
#include "vm.h"
#include <stdio.h>
#include <string.h>

/* argument bytes for fixed-length opcodes; -1 = not an opcode */
static const signed char ARGS[256] = {
    [0x20]=0, [0x22]=1, [0x23]=1, [0x25]=0, [0x26]=0, [0x27]=0, [0x28]=3, [0x29]=1, [0x2a]=0,
    [0x2b]=2, [0x2c]=0, [0x2d]=3, [0x2e]=0, [0x2f]=3, [0x30]=0, [0x31]=0, [0x32]=1, [0x33]=1,
    [0x34]=2, [0x35]=2, [0x3c]=1, [0x3d]=1, [0x3e]=0, [0x3f]=1, [0x40]=1, [0x41]=1, [0x42]=1,
    [0x43]=3, [0x44]=2, [0x45]=1, [0x46]=1, [0x47]=1, [0x48]=1, [0x49]=2, [0x4a]=1, [0x4b]=1,
    [0x55]=1, [0x56]=3, [0x57]=3, [0x58]=3, [0x59]=3, [0x5a]=3, [0x5b]=3, [0x5c]=1, [0x5d]=1,
    [0x5e]=3, [0x5f]=3, [0x60]=1, [0x61]=2, [0x62]=2, [0x63]=3, [0x69]=1, [0x6a]=1, [0x6b]=0,
    [0x6c]=1, [0x70]=0, [0x71]=0, [0x72]=1, [0x73]=1, [0x74]=0, [0x75]=0, [0x76]=0, [0x77]=1,
    [0x78]=1, [0x79]=0, [0x7a]=0, [0x7b]=1, [0x7c]=1, [0x7d]=1, [0x80]=1, [0x81]=0, [0x82]=0,
    [0x83]=1, [0x84]=1, [0x85]=0, [0x86]=0, [0x87]=1, [0x88]=1, [0x90]=2, [0x91]=0, [0x92]=1,
    [0x93]=2, [0x94]=0, [0x95]=1, [0x96]=1, [0x97]=0, [0x98]=0, [0x99]=0, [0x9a]=1, [0xa0]=1,
    [0xa1]=0, [0xa2]=2, [0xa3]=0, [0xa4]=1, [0xa5]=1, [0xa6]=0, [0xa7]=2, [0xa8]=0, [0xff]=0,
};
static int valid_op(int op) {
    if (op == 0x20 || op == 0x21 || op == 0x24) return 1;
    return ARGS[op] > 0 || (ARGS[op] == 0 && (op == 0x20 || op == 0x25 || op == 0x26 || op == 0x27 ||
        op == 0x2a || op == 0x2c || op == 0x2e || op == 0x30 || op == 0x31 || op == 0x3e ||
        op == 0x6b || (op >= 0x70 && op <= 0x7a) || op == 0x81 || op == 0x82 || op == 0x85 ||
        op == 0x86 || op == 0x91 || op == 0x94 || (op >= 0x97 && op <= 0x99) || op == 0xa1 ||
        op == 0xa3 || op == 0xa6 || op == 0xa8 || op == 0xff));
}

static void trace(Vm *vm, const char *fmt, int a, int b) {
    if (!vm->host.trace) return;
    char buf[128];
    snprintf(buf, sizeof buf, fmt, a, b);
    vm->host.trace(vm->host.ctx, buf);
}

static const ScnBlock *code(Vm *vm) { return &vm->scn.block[0]; }

static int entry_pos(Vm *vm, int e) {
    const ScnBlock *b = code(vm);
    if (e < 0 || e >= b->nentries) return -1;
    return (int)(b->entry[e] - b->data);
}

static int load(Vm *vm, int id, int entry) {
    Scn s;
    if (vm->host.load_script(vm->host.ctx, id, &s) != 0) {
        snprintf(vm->error, sizeof vm->error, "cannot load script %04X", id);
        return -1;
    }
    scn_free(&vm->scn);
    vm->scn = s;
    vm->scn_id = id;
    vm->call_depth = 0;
    vm->pos = entry_pos(vm, entry);
    if (vm->pos < 0) { snprintf(vm->error, sizeof vm->error, "script %04X has no entry %d", id, entry); return -1; }
    trace(vm, "script %04X entry %d", id, entry);
    return 0;
}

int vm_start(Vm *vm, int scn_id, int entry) {
    VmHost h = vm->host;
    memset(vm, 0, sizeof *vm);
    vm->host = h;
    return load(vm, scn_id, entry);
}

void vm_free(Vm *vm) { scn_free(&vm->scn); }

/* continue a saved game: script id at byte position pos of its code block (0x40FD10) */
int vm_resume(Vm *vm, int scn_id, int pos) {
    if (load(vm, scn_id, 1) != 0) return -1;
    vm->pos = pos;
    return 0;
}

void vm_choose(Vm *vm, int i) {
    if (i < 0 || i >= vm->nchoices) i = 0;
    if (vm->choice_kind == 0x24) vm->var[0x90] = (uint8_t)i;           /* 0x434DF0 */
    else vm->var[0xB0] = (uint8_t)vm->choice_slot[i];                    /* 0x434E10 */
    vm->pos = vm->choice_target[i];
}

#define ERR(...) do { snprintf(vm->error, sizeof vm->error, __VA_ARGS__); return VM_ERROR; } while (0)

int vm_run(Vm *vm) {
    for (int guard = 0; guard < 200000; guard++) {
        const ScnBlock *b = code(vm);
        if (vm->pos < 0 || vm->pos >= b->len) ERR("position %d out of script %04X", vm->pos, vm->scn_id);
        const uint8_t *p = b->data + vm->pos;
        int op = p[0];
        if (!valid_op(op)) ERR("unknown opcode %02X at %04X:%04X", op, vm->scn_id, vm->pos);
        int len = 1 + (ARGS[op] > 0 ? ARGS[op] : 0);
        if (op == 0x21) {
            static const int SUB[9] = {0, 3, 3, 0, 0, 0, 0, 0, 4};
            len = 2 + (p[1] < 9 ? SUB[p[1]] : 0);
        } else if (op == 0x24) len = 3 + 2 * p[2];
        if (vm->pos + len > b->len) ERR("truncated opcode %02X", op);
        const uint8_t *a = p + 1;
        int next = vm->pos + len;
        vm->pos = next;

        switch (op) {
        case 0x20: case 0xFF:                          /* end of this level */
            if (vm->call_depth > 0) { vm->pos = vm->call_stack[--vm->call_depth]; break; }
            return VM_END;
        case 0x21:
            if (a[0] == 0) return VM_END;
            if (a[0] == 8) {
                vm->wait_ms = a[1] | a[2] << 8 | a[3] << 16 | a[4] << 24;
                return VM_WAIT;
            }
            if (a[0] >= 1 && a[0] <= 3) {
                int ms = vm->host.cmd(vm->host.ctx, 0x21, a);
                if (ms > 0) { vm->wait_ms = ms; return VM_WAIT; }
            }
            break;
        case 0x22: {
            int t = entry_pos(vm, a[0]);
            if (t < 0) ERR("call to missing entry %d", a[0]);
            if (vm->call_depth < 16) vm->call_stack[vm->call_depth++] = next;
            vm->pos = t;
            break;
        }
        case 0x24: {                                   /* choice: msg n {text, rel}*n */
            vm->op_pos = next - len;
            vm->choice_kind = 0x24; vm->msg = a[0]; vm->nchoices = 0;
            for (int i = 0; i < a[1] && i < VM_MAX_CHOICES; i++) {
                vm->choice_msg[i] = a[2 + i * 2];
                vm->choice_target[i] = next + (int8_t)a[3 + i * 2];
                vm->choice_slot[i] = i;
                vm->nchoices++;
            }
            return VM_CHOICE;
        }
        case 0x28:
            if (load(vm, a[0] << 8 | a[1], a[2]) != 0) return VM_ERROR;
            break;
        case 0x29: {
            int t = entry_pos(vm, a[0]);
            if (t < 0) ERR("goto missing entry %d", a[0]);
            vm->pos = t;
            break;
        }
        case 0x2A:                                     /* next day: script 0x31 + day */
            if (load(vm, vm->var[0xAB] + 1 + 0x30, 1) != 0) return VM_ERROR;
            break;
        case 0x2B: {                                   /* place choice */
            vm->op_pos = next - len;
            vm->choice_kind = 0x2B; vm->msg = a[1]; vm->nchoices = 0;
            for (int k = 0; k < 12; k++) {
                if (!vm->var[0xB1 + k]) continue;
                int i = vm->nchoices++;
                vm->choice_msg[i] = vm->var[0xB1 + k];
                vm->choice_target[i] = next + vm->var[0xBD + k] * a[0];
                vm->choice_slot[i] = k;
            }
            if (!vm->nchoices) ERR("place choice without candidates");
            return VM_CHOICE;
        }
        case 0x2C: memset(&vm->var[0xB1], 0, 24); break;
        case 0x2D: case 0x2F: {
            int s = op == 0x2D ? 0 : 1;
            vm->ret_scn[s] = a[0] << 8 | a[1]; vm->ret_entry[s] = a[2];
            break;
        }
        case 0x2E: case 0x30: {
            int s = op == 0x2E ? 0 : 1;
            int id = vm->ret_scn[s], e = vm->ret_entry[s];
            vm->ret_scn[s] = vm->ret_entry[s] = 0;
            if (load(vm, id, e) != 0) return VM_ERROR;
            break;
        }
        case 0x23: {                                   /* wait_ticks(n): until more than n*10 ms (GetTickCount) */
            if (!a[0]) break;
            int ms = (a[0] * 10 * 64 / 1000 + 1) * 1000 / 64;
            vm->wait_ms = ms;
            return VM_WAIT;
        }
        case 0x26: vm->op_pos = next; vm->host.cmd(vm->host.ctx, 0x26, a); break;
        case 0x27: {
            int ms = vm->host.cmd(vm->host.ctx, 0x27, a);
            if (ms > 0) { vm->wait_ms = ms; return VM_WAIT; }
            break;
        }
        case 0x31: vm->host.cmd(vm->host.ctx, 0x31, a); break;   /* sets 0x43BDFC (can skip) */
        case 0x34: { int v = vm->var[a[0]] + a[1]; vm->var[a[0]] = (uint8_t)(v > 255 ? 255 : v); break; }   /* 0x40CB80 */
        case 0x35: vm->var[a[0]] = vm->var[a[0]] <= a[1] ? 0 : (uint8_t)(vm->var[a[0]] - a[1]); break;
        case 0x6C: break;                              /* argument skipped */
        case 0x93: {                                   /* var a = random(0..b-1) (0x403860) */
            vm->rnd = vm->rnd * 1103515245u + 12345u;
            vm->var[a[0]] = a[1] ? (uint8_t)(((vm->rnd >> 16) & 0xFF) * a[1] >> 8) : 0;
            break;
        }
        case 0x55: vm->pos = next + (int8_t)a[0]; break;
        case 0x56: case 0x57: case 0x58: case 0x59: case 0x5A: case 0x5B: {
            int v = vm->var[a[0]], c = a[1], t;
            switch (op) {
            case 0x56: t = v == c; break;
            case 0x57: t = v != c; break;
            case 0x58: t = v > c; break;
            case 0x59: t = v < c; break;
            case 0x5A: t = v >= c; break;
            default:   t = v <= c; break;
            }
            if (t) vm->pos = next + (int8_t)a[2];
            break;
        }
        case 0x5C: break;                              /* 0x410240(...) is not analysed: treat as false */
        case 0x5D: vm->pos = next + (int8_t)a[0]; break;
        case 0x5E: if (vm->var[a[0]] & (1 << (a[1] & 7))) vm->pos = next + (int8_t)a[2]; break;
        case 0x5F: if (!(vm->var[a[0]] & (1 << (a[1] & 7)))) vm->pos = next + (int8_t)a[2]; break;
        case 0x60: break;                              /* key held: never */
        case 0x61: vm->var[a[0]] = a[1]; break;
        case 0x62: vm->var[a[0]] += a[1]; break;
        case 0x63:
            if (a[2]) vm->var[a[0]] |= (uint8_t)(1 << (a[1] & 7));
            else vm->var[a[0]] &= (uint8_t)~(1 << (a[1] & 7));
            break;
        case 0x69: case 0x6A: vm->msg = a[0]; vm->msg_op = op; vm->op_pos = next - len; return VM_MSG;   /* 6A: show_back afterwards */
        default:                                       /* media / screen: handled by the engine */
            if ((op >= 0x3C && op <= 0x4B) || (op >= 0x70 && op <= 0x7D) || (op >= 0x80 && op <= 0x88) || (op >= 0xA0 && op <= 0xA8) ||
                op == 0x6B || op == 0x25 || op == 0x32 || op == 0x33 || (op >= 0x90 && op <= 0x9A)) {
                int ms = vm->host.cmd(vm->host.ctx, op, a);
                if (ms > 0) { vm->wait_ms = ms; return VM_WAIT; }
            }
            break;
        }
    }
    ERR("interpreter loop guard hit");
}
