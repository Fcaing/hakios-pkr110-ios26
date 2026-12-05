_Head:
  adr   x1, _Payload    /* Set _Entry address */
  b     _Start          /* Jump to the real code */

#if REQUIRES_KERNEL_HEADER == 1
_StackBase:
  .quad FD_BASE         /* Text Offset */

_StackSize:
  .quad FD_SIZE          /* the UEFI image: what mkboot.py and uefi { fd-size } agree on */
  .quad 0               /* Flags */
  .quad 0               /* Reserved */
  .quad 0               /* Reserved */
  .quad 0               /* Reserved */
  .ascii "ARM\x64"      /* ARM64 Magic */
  .long 0               /* Reserved */
#endif

_Start:
  mov   x4, x1
  ldr   x5, =FD_BASE
  cmp   x4, x5
  beq   _Entry
  ldr   x6,  =FD_SIZE

_CopyLoop:
  ldp   x2, x3, [x4], #16
  stp   x2, x3, [x5], #16
  subs  x6, x6, #16
  b.ne  _CopyLoop
  ldr   x5, =FD_BASE

/*
 * The payload (an XNUP container) sits right after the UEFI image in what the bootloader loaded: move it to
 * the address the loader looks for it at (PAYLOAD_BASE). No payload: the magic says so, and the UEFI runs
 * on its own.
 */
_CopyPayload:
  adr   x0, _Payload
  ldr   x1, =FD_SIZE
  add   x0, x0, x1
  ldr   w2, [x0]
  ldr   w3, =0x50554E58          /* "XNUP" */
  cmp   w2, w3
  b.ne  _Entry
  ldr   w4, [x0, #4]             /* the payload body size */
  ldr   x5, =PAYLOAD_BASE
  add   x6, x4, #23              /* align_up(8 + body, 16) */
  and   x6, x6, #~15
_PayloadLoop:
  ldp   x7, x8, [x0], #16
  stp   x7, x8, [x5], #16
  subs  x6, x6, #16
  b.hi  _PayloadLoop
  ldr   x5, =FD_BASE

_Entry:
  /* Publish the copied instructions before executing them. */
  dsb   sy
  mrs   x9, ctr_el0
  ubfx  x9, x9, #16, #4
  mov   x10, #4
  lsl   x9, x10, x9
  sub   x10, x9, #1
  bic   x8, x5, x10
  ldr   x7, =FD_SIZE
  add   x7, x5, x7

_CleanLoop:
  dc    cvac, x8
  add   x8, x8, x9
  cmp   x8, x7
  b.lo  _CleanLoop
  dsb   sy
  ic    iallu
  dsb   sy
  isb
  br    x5

_Dead:
  b     _Dead

.text
.ltorg
.align 4

_Payload:
