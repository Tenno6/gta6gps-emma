# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 Tenno6
# Stage 10 cave = the 7e cave (stage7e.bin 7dca0309) + ONE block on the normal path (stage10/SPEC-10-duck.md 3.2): while the host's plan runs,
#   the fresh samples of every radio player (station id < 128) are multiplied by the plan's gain. duck_seq == 0 = the 7e cave.
#   Built from a verbatim copy (label renamed). 2026-12-23: the resume rule asks for 0x2000 samples left instead of 0x4000 (one
#   constant, SPEC-9 section 13); with that constant put back the binary is 6728f844. Below: the 7e header.
# Stage 7e cave = the cleared 7d cave (stage7d.bin d929ed21) + ONE change in claim step N4 (stage9/PROPOSAL-cave-resume.md):
#   the held line may be claimed again in its middle, for the player and buffer the host names in resume_wp / resume_buf.
#   With both words zero every path is the 7d path. Built from a verbatim copy (label renamed). Below: the 7d header.
# Stage 7d cave = the cleared 7b cave (stage7b.bin de231755) + the 125-row GPS table (SPEC-7d.md D1-D7): table match,
#   duplicate-pair prefix scan, no normal-path store, table identity, mute end checks + codes. Built from a verbatim copy.
# Stage 7b cave = the cleared 6c cave (stage6c.S, sha fd7d4a58) + cave-owned heartbeat + clip-in-say_seq (SPEC-7b-cave.md). Built from a verbatim copy.
# Stage 6c cave = the cleared 6a cave (stage6.S, sha 4506db76) + HOLD mode (SPEC-6c-cave.md). Built from a verbatim copy.
# Stage 6a -- ABI wrapper + steps 1-10 of SPEC-6a-cave.md (complete cave).
# Entry: stage10_gen ; called with rdi = wp (vtable slot 0). Calls GENF once, keeps its FULL
# 64-bit return in rbp, and returns it unchanged in rax on every path.
#
# Register plan:
#   r13 = wp, rbp = GENF return, rbx = STATE ptr S (CENS+0x08),
#   r12 = row c (first match, 0..127), then the resolved row k before N4; r11 = n (D2 to the return); r14 = slot (u16, zero-extended),
#   r9 = wp's play ENTRY (S + 0x100 + idx*32) from step 5 on.
#   Caller-saved regs are scratch.
#
# ABI: 5 pushes (rbx rbp r12 r13 r14) -> RSP 16-aligned at the call (entry RSP is 8 mod 16);
#   every path reaches .S6ret; no red zone use across the call; no relocations / .data / RIP-rel.

    .text
    .globl stage10_gen
    .type  stage10_gen, @function
stage10_gen:
    pushq   %rbx                      # callee-saved; will hold STATE ptr S
    pushq   %rbp                      # callee-saved; holds GENF's full return
    pushq   %r12                      # callee-saved; will hold clip index c
    pushq   %r13                      # callee-saved; will hold wp
    pushq   %r14                      # callee-saved; will hold slot (u16)
    # 5 pushes -> RSP 16-aligned at the call (entry RSP is 8 mod 16)
    movq    %rdi, %r13                # r13 := wp (kept intact across the call)

    # ---------- H0: Hold entry gate (BEFORE GenerateFrame; held wp only) ----------
    movabs  $0x0EBC6E00, %r9           # r9 := CENS
    cmpl    $0x444C4F48, 0x10(%r9)     # ver == "HOLD"?
    jne     .S6normal                  # not HOLD -> normal path
    movq    0x08(%r9), %rbx            # rbx := S = [CENS+0x08] (STATE ptr)
    testq   %rbx, %rbx
    jz      .S6normal                  # S == 0 -> normal path
    cmpl    $2, 0x2200(%rbx)           # hold_state == HELD?
    jne     .S6normal
    cmpq    %r13, 0x2210(%rbx)         # wp == held_wp?
    jne     .S6normal                  # a different wp -> normal path (these are the only reads for it)

    # ---------- H1: holdpath_calls++, AUDG/OUTG/ob, tick ----------
    lock
    incl    0x2258(%rbx)               # S.holdpath_calls++
    movabs  $0x0EBBB860, %rax          # AUDG holder
    movq    0x0(%rax), %rax            # g = u64 [AUDG]
    testq   %rax, %rax
    jz      .S6h_rel5                  # g == 0 -> release code 5
    movl    0x1548(%rax), %r10d        # r10d := tick = u32 [g+0x1548] (g no longer needed)
    movabs  $0x0E142B98, %rax          # OUTG holder
    movq    0x0(%rax), %rax            # o = u64 [OUTG]
    testq   %rax, %rax
    jz      .S6h_rel5                  # o == 0 -> release code 5
    movq    0x28(%rax), %r14           # r14 := ob = u64 [o+0x28] (kept for H3)
    testq   %r14, %r14
    jz      .S6h_rel5                  # ob == 0 -> release code 5

    # ---------- H2: release checks (first failure wins; code in r8d, field in r11d) ----------
    # codes: 1 host, 2 absolute cap, 3 call cap, 4 identity, 5 AUDG/OUTG missing, 6 heartbeat lost
    cmpl    $0, 0x2220(%rbx)           # host release flag set?
    jne     .S6h_rel1                  # code 1
    movl    0x221C(%rbx), %eax         # hold_max_ticks (host)
    testl   %eax, %eax
    jz      .S6h_hb                    # == 0 -> no absolute cap
    movl    %r10d, %eax                # eax := tick
    subl    0x2218(%rbx), %eax         # eax := tick - hold_deadline (s32)
    testl   %eax, %eax
    jns     .S6h_rel2                  # (s32)(tick-deadline) >= 0 -> code 2
.S6h_hb:
    movl    0x2290(%rbx), %eax         # hb_seq (host)
    cmpl    0x2294(%rbx), %eax         # == hb_seen?
    je      .S6h_hbto                  # same -> timeout check
    movl    %eax, 0x2294(%rbx)         # hb_seen = hb_seq (heartbeat seen)
    movl    %r10d, 0x2298(%rbx)        # hb_tick = tick
    movl    $0, 0x229C(%rbx)           # calls_since_hb = 0
    jmp     .S6h_callcap
.S6h_hbto:
    movl    %r10d, %ecx                # ecx := tick - hb_tick (u32 wrap)
    subl    0x2298(%rbx), %ecx
    cmpl    $1875, %ecx                # > HB_TIMEOUT? (unsigned)
    ja      .S6h_rel6                  # code 6 (heartbeat lost)
.S6h_callcap:
    movl    0x229C(%rbx), %eax         # calls_since_hb (zero-extended)
    cmpl    $3750, %eax                # >= HB_CALL_CAP? (unsigned)
    jae     .S6h_rel3                  # code 3
    # identity checks (code 4; field = the FIRST failing check, table order)
    movzwl  0x08(%r13), %eax           # slot = u16 [wp+0x08]
    cmpl    0x2288(%rbx), %eax         # == id_slot?
    je      .S6h_id2
    movl    $1, %r11d
    jmp     .S6h_rel4
.S6h_id2:
    movq    0x60(%r13), %rax
    cmpq    0x2260(%rbx), %rax         # == id_obj?
    je      .S6h_id3
    movl    $2, %r11d
    jmp     .S6h_rel4
.S6h_id3:
    movq    0x80(%r13), %rax
    cmpq    0x2268(%rbx), %rax         # == id_buf?
    je      .S6h_id4
    movl    $3, %r11d
    jmp     .S6h_rel4
.S6h_id4:
    movl    0xD0(%r13), %eax
    cmpl    0x2278(%rbx), %eax         # == id_d0?
    je      .S6h_id5
    movl    $4, %r11d
    jmp     .S6h_rel4
.S6h_id5:
    movl    0x68(%r13), %eax
    cmpl    0x227C(%rbx), %eax         # == id_68?
    je      .S6h_id6
    movl    $5, %r11d
    jmp     .S6h_rel4
.S6h_id6:
    movl    0x24(%r13), %eax
    cmpl    0x2280(%rbx), %eax         # == id_24?
    je      .S6h_id7
    movl    $6, %r11d
    jmp     .S6h_rel4
.S6h_id7:
    movl    0x40(%r13), %eax
    cmpl    0x2284(%rbx), %eax         # == id_40?
    je      .S6h_id8
    movl    $7, %r11d
    jmp     .S6h_rel4
.S6h_id8:
    movq    0x00(%r13), %rax
    cmpq    0x2270(%rbx), %rax         # == id_vt?
    je      .S6h_id9
    movl    $8, %r11d
    jmp     .S6h_rel4
.S6h_id9:
    movzwl  0x118(%r13), %eax
    testl   $1, %eax                   # bit 0 set?
    jz      .S6h_idf9                  # (u16 [wp+0x118] & 1) == 0 -> fail
    movzwl  0x78(%r13), %eax
    cmpl    $1, %eax                   # == 1 (mono)?
    je      .S6h_id11
    movl    $10, %r11d
    jmp     .S6h_rel4
.S6h_idf9:
    movl    $9, %r11d
    jmp     .S6h_rel4
.S6h_id11:
    # 7d D5: n re-read (the only read of n on the hold path) with the unsigned 128 clamp; id_c < n (unsigned) and
    # (u32 [wp+0xD8], u32 [wp+0xE0]) == row[id_c]'s pair, else code 4 field 11
    movl    0x3000(%rbx), %eax         # eax := n
    cmpl    $128, %eax
    jbe     1f                         # unsigned
    xorl    %eax, %eax                 # n > 128 -> n = 0
1:
    movl    0x228C(%rbx), %r9d         # r9d := id_c (zero-extended)
    # @M:d5-range-begin
    cmpl    %eax, %r9d
    jae     .S6h_pairf                 # id_c >= n (unsigned) -> field 11
    # @M:d5-range-end
    shlq    $5, %r9
    leaq    0x3100(%rbx,%r9), %r9      # r9 := &row[id_c]
    movl    0xD8(%r13), %ecx
    cmpl    0x0(%r9), %ecx             # samples == row.samples ?
    jne     .S6h_pairf
    movl    0xE0(%r13), %edx
    cmpl    0x4(%r9), %edx             # size == row.size ?
    jne     .S6h_pairf
    jmp     .S6h_serve
.S6h_pairf:
    movl    $11, %r11d
    jmp     .S6h_rel4

    # release code 5 (AUDG/OUTG missing), field 0
.S6h_rel5:
    movl    $5, %r8d
    xorl    %r11d, %r11d
    jmp     .S6h_release
    # code 1 (host release)
.S6h_rel1:
    movl    $1, %r8d
    xorl    %r11d, %r11d
    jmp     .S6h_release
    # code 2 (absolute cap: hold_max_ticks != 0 and (s32)(tick-deadline) >= 0)
.S6h_rel2:
    movl    $2, %r8d
    xorl    %r11d, %r11d
    jmp     .S6h_release
    # code 3 (call cap: calls_since_hb >= 3750)
.S6h_rel3:
    movl    $3, %r8d
    xorl    %r11d, %r11d
    jmp     .S6h_release
    # code 6 (heartbeat lost), field 0
.S6h_rel6:
    movl    $6, %r8d
    xorl    %r11d, %r11d
    jmp     .S6h_release
    # code 4 (identity; field already in r11d)
.S6h_rel4:
    movl    $4, %r8d
.S6h_release:
    # atomic hold_state HELD(2) -> MUTING(3); lost -> normal path
    movl    $2, %eax                   # expected = HELD
    movl    $3, %edx                   # new = MUTING
    lock
    cmpxchgl %edx, 0x2200(%rbx)
    jne     .S6normal                  # lost -> normal path (GenerateFrame runs)
    movl    %r8d, 0x2204(%rbx)         # released_by = code
    movl    %r11d, 0x2208(%rbx)        # release_field = field (0 unless code 4)
    jmp     .S6normal                  # released -> normal path (GenerateFrame runs)

    # ---------- H3: serve the held play (no call to GenerateFrame) ----------
.S6h_serve:
    lock
    incl    0x2238(%rbx)               # S.held_calls++
    lock
    incl    0x229C(%rbx)               # S.calls_since_hb++
    movl    0x2224(%rbx), %eax         # eax := say_seq
    cmpl    0x222C(%rbx), %eax         # == say_seen?
    jne     .S6h_newsay                # new utterance -> starts at block 0
    cmpl    0x2234(%rbx), %r10d        # tick == held_last_tick?
    je      .S6h_block                 # same tick -> same block, no advance
    movl    %r10d, 0x2234(%rbx)        # held_last_tick = tick
    movl    0x22A4(%rbx), %ecx         # t := say_clip_cur
    cmpl    $1, %ecx
    ja      .S6h_block                 # t > 1 -> no advance
    cmpl    $0, %ecx
    jne     .S6h_adv1
    movl    0x90(%rbx), %edx           # len_t = len0 (t == 0)
    jmp     .S6h_adv
.S6h_adv1:
    movl    0x98(%rbx), %edx           # len_t = len1 (t == 1)
.S6h_adv:
    movl    0x2230(%rbx), %eax         # say_pos
    cmpl    %eax, %edx                 # len_t <= say_pos? (unsigned)
    jbe     .S6h_block                 # at/past the end -> no advance
    addl    $256, 0x2230(%rbx)         # say_pos += 256
    jmp     .S6h_block
.S6h_newsay:
    movl    %eax, 0x222C(%rbx)         # say_seen = say_seq
    andl    $0xFF, %eax
    movl    %eax, 0x22A4(%rbx)         # say_clip_cur = say_seq & 0xFF
    movl    $0, 0x2230(%rbx)           # say_pos = 0
    movl    %r10d, 0x2234(%rbx)        # held_last_tick = tick

.S6h_block:
    # dst = ob + id_slot*0x400 (id_slot < 4096 guaranteed by the identity check)
    movl    0x2288(%rbx), %r8d         # id_slot (zero-extended)
    shlq    $10, %r8                   # id_slot * 0x400
    leaq    (%r14,%r8), %rdi           # rdi := dst
    # audio source only if: say_seq != 0, t <= 1, 6a clamp valid, say_pos < len_t, P != 0
    movl    0x2224(%rbx), %eax         # say_seq
    testl   %eax, %eax
    jz      .S6h_zeros
    movl    0x22A4(%rbx), %ecx         # t = say_clip_cur
    cmpl    $1, %ecx
    ja      .S6h_zeros
    cmpl    $0, %ecx
    jne     .S6h_blk1
    movl    0x90(%rbx), %r8d           # len_t = len0
    movl    0x94(%rbx), %r9d           # off_t = off0
    jmp     .S6h_blklod
.S6h_blk1:
    movl    0x98(%rbx), %r8d           # len1
    movl    0x9C(%rbx), %r9d           # off1
.S6h_blklod:
    # @M:h3-limits-begin
    cmpl    $0x80000, %r8d             # len_t <= 0x80000? (same clamp as 6a step 7)
    ja      .S6h_zeros
    cmpl    $0x80000, %r9d             # off_t <= 0x80000?
    ja      .S6h_zeros
    leaq    256(%r8,%r9), %rax         # off_t + len_t + 256 (64-bit; cannot overflow)
    cmpq    $0x84000, %rax
    ja      .S6h_zeros
    # @M:h3-limits-end
    movl    0x2230(%rbx), %r11d        # say_pos (kept for the src computation)
    cmpl    %r8d, %r11d                # len_t <= say_pos? (unsigned)
    jae     .S6h_zeros
    movabs  $0x0EBC6E00, %rax          # CENS (re-load)
    movq    0x0(%rax), %rsi            # rsi := P = [CENS+0x00] (re-check for 0)
    testq   %rsi, %rsi
    jz      .S6h_zeros
    leaq    (%r9,%r11), %rdx           # rdx := off_t + say_pos (both zero-extended)
    leaq    (%rsi,%rdx,4), %rsi        # rsi := src = P + (off_t + say_pos)*4
    cld
    movl    $256, %ecx                 # 256 dwords = 1024 B = 256 floats
    rep movsl                          # copy the block (rsi = src, rdi = dst)
    jmp     .S6h_blkdone
.S6h_zeros:
    cld
    xorl    %eax, %eax
    movl    $256, %ecx
    rep stosl                          # write 256 zero floats to dst
.S6h_blkdone:
    lock
    incl    0x223C(%rbx)               # S.held_blocks++
    movl    0x220C(%rbx), %ebp         # rbp := held_ret (already 0..255)
    jmp     .S6ret                     # return WITHOUT calling GenerateFrame

    # ---------- Normal path: call GenerateFrame (6a steps 1-10) ----------
.S6normal:
    movabs  $0x0A049F0, %r11          # r11 := GENF
    call    *%r11                     # rax = GenerateFrame(wp)
    movq    %rax, %rbp                # rbp := GENF's FULL return (we own rbp here)

    # ---------- Step 1: CENS gate + calls++ + PCM check ----------
    movabs  $0x0EBC6E00, %r9          # r9 := CENS
    movl    0x10(%r9), %eax           # eax := CENS.ver
    cmpl    $0x43505753, %eax         # "SWPC"?
    je      .S6ver_ok
    cmpl    $0x444C4F48, %eax         # "HOLD"?
    jne     .S6ret                    # any other ver: return immediately
.S6ver_ok:
    movq    0x08(%r9), %rbx           # rbx := S = [CENS+0x08] (STATE ptr)
    testq   %rbx, %rbx
    jz      .S6ret                    # S == 0 -> return
    lock
    incl    0x00(%rbx)                # S.calls++ (every armed call)
    movq    0x00(%r9), %rax           # rax := P = [CENS+0x00] (PCM ptr)
    testq   %rax, %rax
    jz      .S6noout                  # P == 0 -> noout++, return
    # (P is not needed past step 4; steps 5-10 re-read CENS as needed)

    # ---------- N2: Mute (HOLD only; the held wp while hold_state == MUTING) ----------
    cmpl    $0x444C4F48, 0x10(%r9)    # ver == "HOLD"?
    jne     .S6step2                  # @M:dk-hold
    # ---------- 10: the radio drop (HOLD only; GenerateFrame has returned, nothing of the 7e path has run yet but calls++) ----------
    # duck_seq u32 S+0x4740: 0 = off, bit 0 = the valid plan copy. Plan (32 bytes, S+0x4700 / S+0x4720, host-written, read only here):
    #   u32 t0, u32 down, u32 t1, u32 up, f32 from, f32 floor, u32 0, u32 0       L = t1 - t0, e = mixer tick - t0
    #   -375 <= e < 0: from;  0 <= e < down: from -> floor;  down <= e < L: floor;  L <= e < L + up: floor -> 1.0;
    #   anything else, or a value outside its limits: the samples are not touched. The gain runs on inside the block, sample by sample.
    # No memory between calls. Every field is read once, checked, then used. Writes: the player's own fresh mixer blocks and one counter,
    # u32 S+0x4800 + 4 * id (id < 128: calls lowered; 128..255: calls seen, not lowered).
    # Live across the block: rbx rbp r13 (r9 too). Scratch: rax rcx rdx rsi rdi r8 r10 r11 r12 r14 xmm0-xmm5 (r12 / r14 are set again in
    # steps 2 / 3 before they are read). No stack, no call, no constant in memory, no alignment assumed.
    movl    0x4740(%rbx), %eax        # duck_seq  # @M:dk-seq
    testl   %eax, %eax
    jz      .S10out                   # off  # @M:dk-off
    testb   %bpl, %bpl
    jz      .S10out                   # GenerateFrame gave no block  # @M:dk-ret
    movzwl  0x34(%r13), %r8d          # r8 := station id (0xFFFF = not radio)  # @M:dk-id
    cmpl    $256, %r8d
    jae     .S10out                   # speech, effects, Emma  # @M:dk-id256
    andl    $1, %eax                  # @M:dk-copy
    shll    $5, %eax
    leaq    0x4700(%rbx,%rax), %rsi   # rsi := the valid plan
    movl    0x04(%rsi), %ecx          # ecx := down
    leal    -1(%rcx), %eax
    cmpl    $374, %eax
    ja      .S10out                   # down not 1..375 (unsigned)  # @M:dk-down
    movl    0x0C(%rsi), %edx          # edx := up
    leal    -1(%rdx), %eax
    cmpl    $374, %eax
    ja      .S10out                   # up not 1..375  # @M:dk-up
    movl    0x00(%rsi), %r10d         # r10 := t0
    movl    0x08(%rsi), %r11d
    subl    %r10d, %r11d              # r11 := L = t1 - t0 (u32 wrap)
    cmpl    %ecx, %r11d
    jb      .S10out                   # L < down  # @M:dk-short
    cmpl    $3000, %r11d
    ja      .S10out                   # L > 3000 (16 s)  # @M:dk-long
    movl    0x10(%rsi), %eax
    movd    %eax, %xmm0               # xmm0 := from
    subl    $0x3D800000, %eax         # 0.0625 .. 1.0 as bits: no NaN, no sign, no infinity gets through
    cmpl    $0x02000000, %eax
    ja      .S10out                   # @M:dk-from
    movl    0x14(%rsi), %eax
    movd    %eax, %xmm1               # xmm1 := floor
    subl    $0x3D800000, %eax
    cmpl    $0x02000000, %eax
    ja      .S10out                   # @M:dk-floor
    movabs  $0x0EBBB860, %rax         # AUDG holder
    movq    0x0(%rax), %rax           # g = u64 [AUDG]
    testq   %rax, %rax
    jz      .S10out                   # @M:dk-audg
    movl    0x1548(%rax), %eax        # tick
    subl    %r10d, %eax               # eax := e (s32)
    leal    375(%rax), %edi           # e + 375 (u32: everything outside the window is a large number)  # @M:dk-window
    leal    375(%r11,%rdx), %esi      # 375 + L + up (<= 3750)
    cmpl    %esi, %edi
    jae     .S10out                   # over, or more than 2 s before t0  # @M:dk-over
    cmpl    $128, %r8d
    jae     .S10count                 # ids 128..255: counted, not touched  # @M:dk-id128
    # gain at the first sample = b + sl * x (b xmm0, numerator of sl xmm1, divisor ecx 1..375, x eax)
    testl   %eax, %eax
    js      .S10flat                  # before t0: from  # @M:dk-before
    cmpl    %ecx, %eax
    jae     .S10notdown               # @M:dk-down-end
    subss   %xmm0, %xmm1              # down: from + (floor - from) * e / down
    jmp     .S10gain
.S10notdown:
    movaps  %xmm1, %xmm0              # b = floor
    cmpl    %r11d, %eax
    jb      .S10flat                  # @M:dk-up-begin
    movl    $0x3F800000, %esi
    movd    %esi, %xmm1
    subss   %xmm0, %xmm1              # up: floor + (1 - floor) * (e - L) / up
    movl    %edx, %ecx                # @M:dk-up-div
    subl    %r11d, %eax               # @M:dk-up-x
    jmp     .S10gain
.S10flat:
    xorps   %xmm1, %xmm1              # sl = 0
.S10gain:
    cvtsi2ssl %ecx, %xmm3
    divss   %xmm3, %xmm1              # xmm1 := sl, per block
    cvtsi2ssl %eax, %xmm3
    mulss   %xmm1, %xmm3
    addss   %xmm3, %xmm0              # xmm0 := gain at sample 0  # @M:dk-g0
    movl    $0x3B800000, %esi         # 1/256
    movd    %esi, %xmm3
    mulss   %xmm3, %xmm1              # xmm1 := s, per sample  # @M:dk-per-sample
    # xmm0 := {g, g+s, g+2s, g+3s}, xmm3 := 4s in all lanes
    shufps  $0, %xmm0, %xmm0
    shufps  $0, %xmm1, %xmm1          # {s, s, s, s}
    xorps   %xmm2, %xmm2
    unpcklps %xmm1, %xmm2             # {0, s, 0, s}
    movaps  %xmm1, %xmm3
    addps   %xmm3, %xmm3              # {2s, 2s, 2s, 2s}
    xorps   %xmm4, %xmm4
    movlhps %xmm3, %xmm4              # {0, 0, 2s, 2s}
    addps   %xmm4, %xmm2
    addps   %xmm2, %xmm0              # @M:dk-lanes
    addps   %xmm3, %xmm3              # {4s, 4s, 4s, 4s}
    # the player's channels: 1..8, each slot < 4096, a slot already done in this call is skipped
    movabs  $0x0E142B98, %rax         # OUTG holder
    movq    0x0(%rax), %rax           # o = u64 [OUTG]
    testq   %rax, %rax
    jz      .S10out                   # @M:dk-outg
    movq    0x28(%rax), %rdi          # rdi := ob = u64 [o+0x28]
    testq   %rdi, %rdi
    jz      .S10out                   # @M:dk-ob
    movzwl  0x78(%r13), %r10d         # r10 := channel count
    leal    -1(%r10), %eax
    cmpl    $7, %eax
    ja      .S10out                   # not 1..8  # @M:dk-channels
    xorl    %r11d, %r11d              # r11 := blocks lowered in this call
    xorl    %ecx, %ecx                # rcx := channel
.S10ch:
    movzwl  0x08(%r13,%rcx,2), %eax   # rax := slot, read ONCE for the check and the address
    cmpl    $4096, %eax
    jae     .S10next                  # no slot (0xFFFF) or out of range  # @M:dk-slot
    xorl    %edx, %edx
.S10dup:
    cmpl    %ecx, %edx
    jae     .S10mul
    cmpw    %ax, 0x08(%r13,%rdx,2)
    je      .S10next                  # the same slot as an earlier channel: already done  # @M:dk-dup
    incl    %edx
    jmp     .S10dup
.S10mul:
    shlq    $10, %rax
    addq    %rdi, %rax                # rax := ob + slot * 0x400
    movaps  %xmm0, %xmm4              # every channel starts at the same gain  # @M:dk-restart
    movl    $64, %edx                 # 64 x 4 samples = the 256 of the block  # @M:dk-count
.S10mul4:
    movups  (%rax), %xmm5
    mulps   %xmm4, %xmm5
    movups  %xmm5, (%rax)
    addps   %xmm3, %xmm4              # @M:dk-step
    addq    $16, %rax
    decl    %edx
    jnz     .S10mul4
    incl    %r11d
.S10next:
    incl    %ecx
    cmpl    %r10d, %ecx
    jb      .S10ch
    testl   %r11d, %r11d
    jz      .S10out                   # no block lowered: not counted  # @M:dk-none
.S10count:
    lock incl 0x4800(%rbx,%r8,4)      # radio counter of this id (id < 256)  # @M:dk-counter
.S10out:
    cmpl    $3, 0x2200(%rbx)          # hold_state == MUTING?
    jne     .S6step2
    cmpq    %r13, 0x2210(%rbx)        # wp == held_wp?
    jne     .S6step2
    # end the mute (7b checks, same order) if (r & 0xFF) == 0, slot >= 4096, id_buf or id_d0 differ; then the 7d D6
    # checks (id_c bound, slot, +0x60, pair). Each end sets its own mute_end_code (eax) before .S6mute_end.
    testb   %bpl, %bpl
    jz      .S6mute_e1
    movzwl  0x08(%r13), %r8d          # r8d := u16 [wp+0x08] (slot) -- read ONCE: every check and the store use it
    cmpl    $4096, %r8d
    jae     .S6mute_e2
    movq    0x80(%r13), %rax
    cmpq    0x2268(%rbx), %rax        # u64 [wp+0x80] == id_buf?
    jne     .S6mute_e4
    # V4-C2: +0xD0 equal -> go on; else paused_seen == 1 -> go on (relaxed after a pause); else +0xD0 == 0xFFFFFFFF ->
    # paused_seen = 1 and go on (a menu seen first through +0xD0); else code 5. Scratch: rax only.
    # @M:c2-d0-begin
    movl    0xD0(%r13), %eax
    cmpl    0x2278(%rbx), %eax        # u32 [wp+0xD0] == id_d0?
    je      2f
    cmpl    $1, 0x460C(%rbx)          # paused_seen == 1?
    je      2f
    cmpl    $0xFFFFFFFF, %eax         # +0xD0 == 0xFFFFFFFF (pause reset)?
    jne     .S6mute_e5
    movl    $1, 0x460C(%rbx)          # paused_seen = 1 (C2 store)
2:
    # @M:c2-d0-end
    # @M:n2-new-begin
    movl    0x228C(%rbx), %ecx        # ecx := id_c -- read ONCE (Opus 7d r1): the bound check and the row address use it
    # @M:n2-idc-begin
    cmpl    $128, %ecx
    jae     .S6mute_e7                # id_c >= 128 (unsigned)
    # @M:n2-idc-end
    # @M:n2-slot-begin
    cmpl    0x2288(%rbx), %r8d        # the slot read once == id_slot?
    jne     .S6mute_e3
    # @M:n2-slot-end
    # @M:n2-obj-begin
    movq    0x60(%r13), %rax
    cmpq    0x2260(%rbx), %rax        # u64 [wp+0x60] == id_obj?
    jne     .S6mute_e6
    # @M:n2-obj-end
    # @M:n2-pair-begin
    shlq    $5, %rcx                  # ecx = id_c (checked < 128 above; n2-slot/n2-obj use rax only)
    leaq    0x3100(%rbx,%rcx), %rcx   # rcx := &row[id_c]
    movl    0xD8(%r13), %eax
    cmpl    0x0(%rcx), %eax           # samples == row.samples?
    jne     .S6mute_e8
    movl    0xE0(%r13), %eax
    cmpl    0x4(%rcx), %eax           # size == row.size?
    jne     .S6mute_e8
    # @M:n2-pair-end
    # @M:n2-new-end
    # V4-C3 replay guard: played >= nb + 8 (64-bit, no subtraction) -> code 9. rcx = &row[id_c] (pair block). Scratch rax rcx rdx.
    # @M:c3-guard-begin
    movl    0x0(%rcx), %ecx           # samples (zero-extended)
    addq    $255, %rcx
    shrq    $8, %rcx                  # nb
    addq    $8, %rcx                  # g = nb + 8
    movl    0x2284(%rbx), %edx
    shrq    $8, %rdx                  # id_40 >> 8
    movl    0x2244(%rbx), %eax        # mute_blocks
    addq    %rax, %rdx                # p = played
    cmpq    %rcx, %rdx
    jae     .S6mute_e9                # played >= nb + 8
    # @M:c3-guard-end
    # otherwise: write 256 zeros to ob + slot*0x400 (o/ob checked for 0 before use)
    movabs  $0x0E142B98, %rax         # OUTG holder
    movq    0x0(%rax), %rax           # o = u64 [OUTG]
    testq   %rax, %rax
    jz      .S6ret                    # o == 0 -> return
    movq    0x28(%rax), %rax          # ob = u64 [o+0x28]
    testq   %rax, %rax
    jz      .S6ret                    # ob == 0 -> return
    movl    %r8d, %edx                # edx := the slot checked above (r8 untouched since)  # @M:n2-store-slot
    shlq    $10, %rdx                 # rdx := slot * 0x400
    leaq    (%rax,%rdx), %rdi         # rdi := dst = ob + slot*0x400
    cld
    xorl    %eax, %eax
    movl    $256, %ecx                # 256 dwords = 1024 B = 256 floats
    rep stosl
    lock
    incl    0x2244(%rbx)              # S.mute_blocks++
    # @M:n2-store-done
    jmp     .S6ret
.S6mute_e1:
    # V4-C1: r & 0xFF == 0. id_c >= 128 -> code 7 (no table read); played + 2 >= nb -> code 1 (finished); slot changed ->
    # code 10; else PAUSED (counter + paused_seen, nothing else). nb = (samples + 255) >> 8, played = (id_40 >> 8) +
    # mute_blocks, all 64-bit, no subtraction. Scratch rax rcx rdx r8; eax is set only on the end paths.
    # @M:e1-begin
    movl    0x228C(%rbx), %ecx        # id_c -- read once
    cmpl    $128, %ecx
    jae     .S6mute_e7                # id_c >= 128 (unsigned)  # @M:e1-idc
    shlq    $5, %rcx
    movl    0x3100(%rbx,%rcx), %ecx   # row[id_c].samples (zero-extended)
    addq    $255, %rcx
    shrq    $8, %rcx                  # rcx := nb
    movl    0x2284(%rbx), %edx
    shrq    $8, %rdx                  # rdx := id_40 >> 8
    movl    0x2244(%rbx), %eax        # mute_blocks
    addq    %rax, %rdx                # rdx := played  # @M:e1-sum
    leaq    2(%rdx), %rax             # rax := played + 2
    cmpq    %rcx, %rax                # @M:e1-done
    jae     1f                        # played + 2 >= nb -> finished (code 1)
    movzwl  0x08(%r13), %r8d
    cmpl    0x2288(%rbx), %r8d        # slot == id_slot?
    jne     .S6mute_e10               # @M:e1-slot
    lock
    incl    0x4608(%rbx)              # mute_paused_calls++
    movl    $1, 0x460C(%rbx)          # paused_seen = 1  # @M:e1-paused
    jmp     .S6ret
1:
    movl    $1, %eax
    jmp     .S6mute_end
.S6mute_e10:
    movl    $10, %eax                 # slot changed while paused
    jmp     .S6mute_end
    # @M:e1-end
.S6mute_e2:
    movl    $2, %eax                  # slot >= 4096
    jmp     .S6mute_end
.S6mute_e3:
    movl    $3, %eax                  # slot != id_slot
    jmp     .S6mute_end
.S6mute_e4:
    movl    $4, %eax                  # id_buf
    jmp     .S6mute_end
.S6mute_e5:
    movl    $5, %eax                  # id_d0
    jmp     .S6mute_end
.S6mute_e6:
    movl    $6, %eax                  # +0x60 != id_obj
    jmp     .S6mute_end
.S6mute_e7:
    movl    $7, %eax                  # id_c >= 128
    jmp     .S6mute_end
.S6mute_e8:
    movl    $8, %eax                  # pair != row[id_c]
    jmp     .S6mute_end
.S6mute_e9:
    movl    $9, %eax                  # replay guard
.S6mute_end:
    movl    %eax, 0x4604(%rbx)        # mute_end_code (first)  # @M:mute-code-store
    movl    $1, 0x2240(%rbx)          # mute_done = 1 (before DONE: a fast host never sees DONE with a stale mute_done)  # @M:mute-done-store
    movl    $4, 0x2200(%rbx)          # hold_state = DONE  # @M:mute-state-store
    jmp     .S6ret

    # ---------- Step 2 (7d D2): table row match -> c, pairhits_r[c]++ ----------
.S6step2:
    movl    0xD8(%r13), %eax          # eax := u32 [wp+0xD8] (samples)
    testl   %eax, %eax
    jz      .S6ret                    # samples == 0 -> return (early-out; zero rows inert)
    movl    0xE0(%r13), %ecx          # ecx := u32 [wp+0xE0] (size)
    movl    0x3000(%rbx), %r11d       # r11d := n (the only read of n on the normal path; kept until the return)
    # @M:d2-clamp-begin
    cmpl    $128, %r11d
    jbe     1f                        # unsigned
    xorl    %r11d, %r11d              # n > 128 -> n = 0
1:
    # @M:d2-clamp-end
    xorl    %r12d, %r12d              # r := 0
    leaq    0x3100(%rbx), %r8         # r8 := &row[0]
.S6d2loop:
    cmpl    %r11d, %r12d
    jae     .S6ret                    # r >= n (unsigned): no match -> return  # @M:d2-loop-bound
    cmpl    0x0(%r8), %eax            # row.samples == samples ?
    jne     .S6d2next
    cmpl    0x4(%r8), %ecx            # row.size == size ?
    je      .S6d2hit
.S6d2next:
    incl    %r12d
    addq    $32, %r8
    jmp     .S6d2loop
.S6d2hit:                             # c := r12 (first match)
    lock
    incl    0x4200(%rbx,%r12,4)       # S.pairhits_r[c]++

    # ---------- Step 3: ordered per-check gates (each failure -> counter++, return) ----------
    testb   %bpl, %bpl                # low byte of GENF's return (%al) == 0 ?
    jz      .S6inactive               # inactive
    # N3: ret histogram (all modes), after the active check, before the mono check
    movzbl  %bpl, %eax                # eax := r & 0xFF (caller-saved scratch)
    cmpl    $1, %eax
    jne     .S6hist_other
    lock
    incl    0x2248(%rbx)              # S.ret_one++
    jmp     .S6hist_last
.S6hist_other:
    lock
    incl    0x224C(%rbx)              # S.ret_other++
.S6hist_last:
    movl    %eax, 0x2250(%rbx)        # S.last_ret = r & 0xFF (plain store)
    movzwl  0x78(%r13), %eax          # eax := u16 [wp+0x78] (channel count)
    cmpl    $1, %eax
    jne     .S6notmono                # not mono
    movq    0x60(%r13), %rax          # rax := u64 [wp+0x60] (object ptr)
    testq   %rax, %rax
    jz      .S6noobj                  # no object
    movzwl  0x08(%r13), %r14d         # r14 := slot = u16 [wp+0x08] (zero-extended; read once)
    cmpl    $4096, %r14d              # unsigned: covers 0xFFFF (65535) and slot >= 4096
    jae     .S6noslot
    jmp     .S6step4

.S6inactive:
    lock
    incl    0x10(%rbx)                # S.pair_inactive++
    jmp     .S6ret
.S6notmono:
    lock
    incl    0x14(%rbx)                # S.pair_notmono++
    jmp     .S6ret
.S6noobj:
    lock
    incl    0x18(%rbx)                # S.pair_noobj++
    jmp     .S6ret
.S6noslot:
    lock
    incl    0x1C(%rbx)                # S.pair_noslot++
    jmp     .S6ret

    # ---------- Step 4: AUDG holder -> g, tick ----------
.S6step4:
    movabs  $0x0EBBB860, %rax         # rax := AUDG holder
    movq    0x00(%rax), %r8           # r8 := g = u64 [AUDG]
    testq   %r8, %r8
    jz      .S6noout                  # g == 0 -> noout++, return
    movl    0x1548(%r8), %r10d        # r10d := tick = u32 [g+0x1548] (kept for step 5+)
    # r13 = wp, rbp = GENF return, rbx = S, r12 = c, r14 = slot, r10d = tick

    # ---------- Step 5: find/claim wp's entry (256-entry table at S+0x100, 16-probe window) ----------
    movabs  $0x9E3779B97F4A7C15, %rax  # 64-bit Fibonacci multiplier
    imulq   %r13, %rax                 # rax := (u64)(wp * K); 2-operand form, rdx untouched
    shrq    $56, %rax                  # rax := h = top 8 bits -> 0..255
    movl    %eax, %r8d                 # r8 := base index h
    movl    $0, %ecx                   # ecx := i (probe counter)
.S6loop:
    movl    %r8d, %eax                 # eax := h
    addl    %ecx, %eax                 # eax := h + i
    andl    $0xFF, %eax                # eax := idx = (h+i) & 0xFF -> 0..255 (always in bounds)
    shlq    $5, %rax                   # rax := idx * 32 (entry byte offset)
    leaq    0x100(%rbx,%rax), %rsi     # rsi := entry = S + 0x100 + idx*32
    movq    0x0(%rsi), %rax            # rax := entry.key (0 = empty)
    cmpq    %r13, %rax                 # entry.key == wp ?
    je      .S6found                   # our wp already has this row -> use it
    testq   %rax, %rax                 # entry.key == 0 ?  (slot still empty)
    je      .S6claim                   # empty slot -> try an atomic claim
    # occupied by a DIFFERENT wp -> next probe position
    incl    %ecx                       # i++
    cmpl    $15, %ecx                  # cap at 16 probes (i = 0..15)
    jle     .S6loop
    lock
    incl    0x2C(%rbx)                 # S.full++ (16 probes exhausted)
    jmp     .S6ret
.S6claim:
    # 64-bit atomic claim: rax == 0 (the empty key just read); r13 == wp (key to store).
    # On success stores r13 and sets ZF; on failure rax := the key found in the slot.
    xorl    %eax, %eax                 # expected = 0
    lock
    cmpxchgq %r13, (%rsi)              # if *(rsi)==0: *(rsi)=wp ; ZF -> claimed
    je      .S6found                   # won the claim -> use it
    lock
    incl    0x28(%rbx)                 # lost_claim++ (slot was taken by another thread/wp)
    cmpq    %r13, %rax                 # did it become our wp in the meantime?
    je      .S6found                   # yes -> use it
    # different wp -> probe on
    incl    %ecx
    cmpl    $15, %ecx
    jle     .S6loop
    lock
    incl    0x2C(%rbx)                 # S.full++ (16 probes exhausted)
    jmp     .S6ret
.S6found:
    movq    %rsi, %r9                  # r9 := wp's play ENTRY (kept for step 6+)

    # ---------- Step 6: NEW PLAY vs SAME PLAY on the entry ----------
    # entry: +0x08 u64 buf, +0x10 u32 clip (c+1), +0x14 u32 last_tick, +0x18 u32 k (7d: resolved row; was pos), +0x1C u32 blocks
    movq    0x80(%r13), %rdi           # rdi := buf = u64 [wp+0x80]
    leal    1(%r12), %edx              # edx := c + 1
    cmpq    %rdi, 0x08(%r9)            # entry.buf == buf ?
    jne     .S6new                     # different buffer -> new play
    cmpl    %edx, 0x10(%r9)            # entry.clip == c+1 ?
    jne     .S6new                     # different clip -> new play
    movl    %r10d, %eax                # (u32)(tick - last_tick) > 20 -> new play
    subl    0x14(%r9), %eax
    cmpl    $20, %eax
    ja      .S6new
    jmp     .S6same

.S6new:
    # buf validation (host contract: buf_lo/buf_hi at S+0x80/S+0x88; unsigned checks)
    cmpq    $0, 0x80(%rbx)             # buf_lo == 0 ? (range not discovered yet)
    je      .S6rejbuf
    testq   %rdi, %rdi                 # buf == 0 ?
    jz      .S6rejbuf
    testq   $0xF, %rdi                 # buf not 16-byte aligned ?
    jnz     .S6rejbuf
    cmpq    0x80(%rbx), %rdi           # buf < buf_lo ?
    jb      .S6rejbuf
    movq    %rdi, %rax                 # rax := buf
    addq    $16, %rax                  # buf + 16; CF set on 64-bit wrap -> reject
    jc      .S6rejbuf
    cmpq    0x88(%rbx), %rax           # buf + 16 > buf_hi ?
    ja      .S6rejbuf
    # prefix check (7d D3): u64 [buf], [buf+8] vs row[c].q0/q1; on a mismatch scan rows c+1..n-1 (r11d = n) for a
    # row with the same (samples, size) as row[c] whose q0/q1 match. k (resolved row) ends in r8d.
    movl    %r12d, %esi
    shlq    $5, %rsi
    leaq    0x3100(%rbx,%rsi), %rsi    # rsi := &row[c] (reference: pair and q0/q1)
    movl    %r12d, %r8d                # r8d := k = c
    movq    0x8(%rsi), %rax
    cmpq    (%rdi), %rax               # row[c].q0 == u64 [buf] ?
    jne     .S6d3scan
    movq    0x10(%rsi), %rax
    cmpq    8(%rdi), %rax              # row[c].q1 == u64 [buf+8] ?
    je      .S6d3ok
.S6d3scan:
    # @M:d3-scan-entry
.S6d3loop:
    incl    %r8d                       # next candidate row
    cmpl    %r11d, %r8d                # @M:d3-bound
    jae     .S6rejpre                  # (unsigned) no other row with this pair matches -> rej_prefix
    movl    %r8d, %ecx
    shlq    $5, %rcx
    leaq    0x3100(%rbx,%rcx), %rcx    # rcx := &row[r8]
    movl    0x0(%rcx), %eax
    cmpl    0x0(%rsi), %eax            # same samples as row[c] ?
    jne     .S6d3loop
    movl    0x4(%rcx), %eax
    cmpl    0x4(%rsi), %eax            # same size as row[c] ?
    jne     .S6d3loop
    movq    0x8(%rcx), %rax
    cmpq    (%rdi), %rax               # q0 ?
    jne     .S6d3loop
    movq    0x10(%rcx), %rax
    cmpq    8(%rdi), %rax              # q1 ?
    jne     .S6d3loop
.S6d3ok:                               # accept: r8d = k
    movq    %rdi, 0x08(%r9)            # entry.buf = buf
    movl    %edx, 0x10(%r9)            # entry.clip = c + 1 (first-match row: the same-play key)  # @M:d3-entry-clip
    movl    %r8d, 0x18(%r9)            # entry+0x18 = k (host-readable only)  # @M:d3-k-store
    movl    $0, 0x1C(%r9)              # entry.blocks = 0
    lock
    incl    0x4400(%rbx,%r8,4)         # plays_r[k]++
    movl    %r8d, %r12d                # r12 := k (N4 stores id_c = r12)
    # ---------- N4: Claim (HOLD only, hold_state 0 -> 1 -> 2, at the new-play accept point) ----------
    # scratch: rax rcx rdx r8 rdi; r9 (entry) kept until entry.last_tick is stored
    movabs  $0x0EBC6E00, %r8           # r8 := CENS
    cmpl    $0x444C4F48, 0x10(%r8)     # ver == "HOLD"?
    jne     .S6lasttick                # not HOLD -> normal path (7d: counters only)
    cmpl    $0, 0x2200(%rbx)           # hold_state == IDLE?
    jne     .S6lasttick                # already claimed/muting/done -> normal path (7d: counters only)
    # clean start: ((u32 [wp+0x24] >> 16) & 0xFF) == 2 and (u32 [wp+0x40] < 0x800, or 7e: the resume rule below)
    movl    0x24(%r13), %eax
    shrl    $16, %eax
    andl    $0xFF, %eax
    cmpl    $2, %eax
    jne     .S6claim_refused
    movl    0x40(%r13), %eax           # position in samples (zero-extended)
    cmpl    $0x800, %eax
    jb      .S6n4start                 # unsigned: a start, as in 7d  # @M:n4r-start
    # 7e resume rule: the player and the buffer the host named (u64 resume_wp S+0x22A8, u64 resume_buf S+0x22B0; host-written
    # in DONE, read only here), and at least 0x2000 samples of row k left. wp was dereferenced and buf passed the "buf == 0"
    # check in step 6, so neither can equal a zero word. rdi = buf since step 6; r12 = k < n <= 128. Scratch: rax rcx.
    # Why 0x2000: while a player is held the game's decoder still fills its spare buffer. It is never more than two chunks of 3840
    # samples ahead of the position, so with 8192 left it cannot reach the end of the line, and the held player stays what it is
    # in the middle of any line. Below 7680 it can be at its end while held: not proven harmless.
    cmpq    0x22A8(%rbx), %r13         # wp == resume_wp ?  # @M:n4r-wp
    jne     .S6claim_refused
    cmpq    0x22B0(%rbx), %rdi         # buf == resume_buf ?  # @M:n4r-buf
    jne     .S6claim_refused
    movl    %r12d, %ecx
    shlq    $5, %rcx                   # @M:n4r-row
    movl    0x3100(%rbx,%rcx), %ecx    # row[k].samples (zero-extended)
    addq    $0x2000, %rax              # position + 0x2000 (64-bit: no wrap)  # @M:n4r-margin
    cmpq    %rcx, %rax                 # @M:n4r-cmp
    ja      .S6claim_refused           # fewer than 0x2000 samples left  # @M:n4r-left
.S6n4start:
    # atomic claim: hold_state 0 -> 1 (CLAIMING); lost -> normal path (7d: counters only)
    xorl    %eax, %eax                 # expected = 0
    movl    $1, %ecx                   # new = CLAIMING
    lock
    cmpxchgl %ecx, 0x2200(%rbx)
    jne     .S6lasttick
    # won: store identity + hold bookkeeping
    movl    %r14d, 0x2288(%rbx)        # id_slot = slot (u16 read in step 3)
    movq    0x60(%r13), %rax
    movq    %rax, 0x2260(%rbx)         # id_obj = u64 [wp+0x60]
    movq    0x80(%r13), %rax
    movq    %rax, 0x2268(%rbx)         # id_buf = u64 [wp+0x80]
    movq    0x00(%r13), %rax
    movq    %rax, 0x2270(%rbx)         # id_vt = u64 [wp+0x00]
    movl    0xD0(%r13), %eax
    movl    %eax, 0x2278(%rbx)         # id_d0 = u32 [wp+0xD0]
    movl    0x68(%r13), %eax
    movl    %eax, 0x227C(%rbx)         # id_68 = u32 [wp+0x68]
    movl    0x24(%r13), %eax
    movl    %eax, 0x2280(%rbx)         # id_24 = u32 [wp+0x24]
    movl    0x40(%r13), %eax
    movl    %eax, 0x2284(%rbx)         # id_40 = u32 [wp+0x40]
    movl    %r12d, 0x228C(%rbx)        # id_c = c
    movzbl  %bpl, %eax
    movl    %eax, 0x220C(%rbx)         # held_ret = r & 0xFF
    movl    0x221C(%rbx), %eax         # hold_max_ticks (host)
    addl    %r10d, %eax                # deadline = tick + hold_max_ticks (u32 wrap)
    movl    %eax, 0x2218(%rbx)         # hold_deadline
    movl    %r10d, 0x2234(%rbx)        # held_last_tick = tick
    movl    0x2224(%rbx), %eax
    movl    %eax, 0x222C(%rbx)         # say_seen = say_seq
    movl    $0, 0x2230(%rbx)           # say_pos = 0
    movl    $0, 0x2238(%rbx)           # held_calls = 0
    movl    $0, 0x223C(%rbx)           # held_blocks = 0
    movl    $0, 0x460C(%rbx)           # paused_seen = 0 (V4)  # @M:n4-paused-clear
    movl    0x2290(%rbx), %eax         # hb_seq (host)
    movl    %eax, 0x2294(%rbx)         # hb_seen = hb_seq
    movl    %r10d, 0x2298(%rbx)        # hb_tick = tick
    movl    $0, 0x229C(%rbx)           # calls_since_hb = 0
    movl    %r10d, 0x22A0(%rbx)        # claim_tick = tick
    movl    0x222C(%rbx), %eax         # say_seen (stored above from say_seq)
    andl    $0xFF, %eax
    movl    %eax, 0x22A4(%rbx)         # say_clip_cur = say_seq & 0xFF
    sfence
    movq    %r13, 0x2210(%rbx)         # held_wp = wp
    sfence
    movl    $2, 0x2200(%rbx)           # hold_state = HELD (plain store)
    movl    %r10d, 0x14(%r9)           # entry.last_tick = tick (this path skips .S6lasttick)
    # this call writes 256 zeros to ob + slot*0x400, then returns r
    movabs  $0x0E142B98, %r8           # OUTG holder
    movq    0x0(%r8), %r8              # o = u64 [OUTG]
    testq   %r8, %r8
    jz      .S6ret                     # o == 0 -> return (no store)
    movq    0x28(%r8), %rdi            # ob = u64 [o+0x28]
    testq   %rdi, %rdi
    jz      .S6ret                     # ob == 0 -> return (no store)
    movq    %r14, %rdx                 # rdx := slot (copy; r14 untouched)
    shlq    $10, %rdx                  # slot * 0x400 (slot < 4096 -> < 2^22)
    addq    %rdx, %rdi                 # rdi := dst = ob + slot*0x400
    cld
    xorl    %eax, %eax
    movl    $256, %ecx                 # 256 dwords = 1024 B = 256 floats
    rep stosl
    jmp     .S6ret
.S6claim_refused:
    lock
    incl    0x2254(%rbx)               # claims_refused++
    jmp     .S6lasttick
.S6rejbuf:
    movl    %r12d, 0x4600(%rbx)        # last_rej_c = c (step-2 row)
    lock
    incl    0x20(%rbx)                 # rej_buf++
    movq    %rdi, 0x58(%rbx)           # last_rej_buf = buf (host learns the rejected buffer)
    jmp     .S6ret
.S6rejpre:                             # @M:rejpre-label
    movl    %r12d, 0x4600(%rbx)        # last_rej_c = c (step-2 row)
    lock
    incl    0x24(%rbx)                 # rej_prefix++
    jmp     .S6ret

.S6same:
    # same play (7d D4: no pos advance; it only fed the removed SWAP source)
.S6lasttick:
    movl    %r10d, 0x14(%r9)           # entry.last_tick = tick (both paths)
    # ---------- 7d D4: steps 7-9 removed (no normal-path store); blocks++, entry.blocks++, return ----------
    lock
    incl    0x3C(%rbx)                 # S.blocks++
    incl    0x1C(%r9)                  # entry.blocks++ (plain: single writer)
    jmp     .S6ret

.S6noout:
    lock
    incl    0x50(%rbx)                # S.noout++
.S6ret:
    movq    %rbp, %rax                # restore GENF's FULL return to rax
    popq    %r14
    popq    %r13
    popq    %r12
    popq    %rbp
    popq    %rbx
    ret
    .size   stage10_gen, .-stage10_gen
