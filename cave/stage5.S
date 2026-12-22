# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 Tenno6
# Stage 5 -- ABI-correct wrapper + ver gate + 2048-ENTRY HASH TABLE (bounded linear probe),
#   keyed on the FULL 64-bit wave-player pointer (wp).
#
# Derived from the cleared stage2 (the sha 9faa4666... is the stage2.bin sha). Stages 0..3 are CLOSED: their .S/.bin/
#   probe are never rebuilt or edited. Stage 4 only changes WHICH field is the table key and the
#   slot-claim discipline; it keeps stage2.S's ABI wrapper, CENS gate/layout, and every "keep what
#   passed" rule in stage4/BRIEF.md section 1.
#
# Why a new key (stage3 NULL FINDING): stage2/stage3 keyed the table on the u16 at wp+0x34. That
#   field is the RADIO STATION id (ingame-audio/ref/vipatch_ri.c:4,7,23), not a sound id, so every
#   non-radio sound (speech included) collapsed into the single 0xFFFF placeholder. One GPS voice
#   was ~14x below that cluster's noise. Stage 4 keys on wp itself: each wave player gets its own
#   row, so a GPS cue shows up as a player that starts within ~1 s of the cue and runs ~1-3 s.
#
# Entry: stage5_gen ; called with rdi = wave-player ptr (installed at vtable slot 0).
#
# Table (32 B per entry, 2048 entries, NENT*ENTB = 0x10000 bytes):
#   +0x00 u64 key    = wp            (full 64-bit wave-player ptr; 0 == empty; wp != 0 on this path)
#   +0x08 u32 calls  GenerateFrame calls for this wp  (lock inc EVERY call)
#   +0x0C u32 active calls for this wp with GENF's al != 0  (lock inc)
#   +0x10 u16 id     wp + 0x34  radio station id (last writer wins)         0xFFFF = not radio
#   +0x12 u16 ch     wp + 0x78  channel count  (last writer wins)
#   +0x14 u16 slot0  wp + 0x08  first mixer slot id (last writer wins)
#   +0x16 u16 tapn   records tapped for this wp since the last restart (written by the tap; reset to 0 on a tick gap)
#   +0x18 u32 lasttick mixer tick of the last tapped block (u32, wraps; written by the tap; drives the gap check)
#   +0x1C u32 pad    never written
#   (0x10/0x12/0x14 are last-writer-wins diagnostics, NOT a census key.)
#
# ABI discipline (identical to the PASSED stage2.S / Stage 1):
#   - callee-saved regs touched: EXACTLY rbx, rbp, r13 (3 push / 3 pop, reverse order). Every path
#     (gate-off, null-table, claim, update, overflow) reaches the single .S5ret pop sequence.
#     No other callee-saved reg is clobbered, so no extra save/restore is needed anywhere.
#   - r13 := wp, kept UNTOUCHED across `call *%r11` and used as: the entry.key, the compare source
#     (cmpq %r13,%rax), and the cmpxchg claim source. Only caller-saved regs are repurposed after
#     the call (full list below); the call clobbers all caller-saved regs, so none are read back
#     from the old value after it.
#   - rbp := GENF's FULL 64-bit return (we own it here); rax := rbp (GENF's saved return); the
#     saved rbp is popped below.
#   - rbx := CENS.table, the table base for the whole probe.
#   - RSP at entry is 8 mod 16; the three pushes put RSP at 0 mod 16 immediately before
#     `call *%r11`. After the return, RSP is 24, and it only drops by 24 (to 0) at .S5ret.
#   - after the single call (no further call) the code uses ONLY caller-saved regs: rax, rcx, rdx,
#     rsi, rdi, r8, r9, r10, r11 (r11 holds GENF only until the call; r8 = base hash index h;
#     r9 = CENS; rcx = probe counter i; rsi = entry ptr; the tap then reuses rax/rcx/rdx/rdi/r10).
#   - hashing (64-bit Fibonacci):
#         h = (u64)(wp * 0x9E3779B97F4A7C15) >> 53     # top 11 bits -> 0..2047
#     (2-operand `imulq %r13,%rax` leaves rdx untouched; the high 32 bits of rax are the top
#      bits of the 64-bit product, which select the base index.)
#   - only dereferenced pointers are host-guaranteed valid: wp (+0x08,+0x34,+0x78), CENS (state),
#     CENS.table (the table), the ring at CENS+0x00, [AUDG]=0x0EBBB860 -> g and g+0x1548 (tick),
#     [OUTG]=0x0E142B98 -> o and o+0x28 -> ob, and ob+slot*0x400 (the tapped block). Probe index
#     and ring index are always masked & 0x7FF -> in bounds.
#   - no relocations, no .rodata, no RIP-relative refs, immediates only (execute-only page safe).
#   - slot claim is a 64-bit `lock cmpxchg` (stage2/REVIEW.md option (b)): an empty slot (key==0) is
#     claimed atomically, so one wp can never end up in two slots. If cmpxchg loses, the slot was
#     taken by another thread or another wp; re-read the key, jump to update if it is now this wp,
#     otherwise probe on. (A plain store -- stage2's choice -- could mis-attribute counts or
#     duplicate a key; stage2/REVIEW.md accepted that for a small u16 key but not for a full 64-bit
#     pointer key where a lost probe must not leave the wp untracked.)
#   - all stores are aligned to their size: the 8 B key at entry+0x00, the 4 B calls/active at
#     +0x08/+0x0C, the 2 B id/ch/slot0 at +0x10/+0x12/+0x14; the u16 reads from wp are at +0x08,
#     +0x34, +0x78 (all even-aligned); CENS fields sit at +0x10/+0x18/+0x1C within the host-aligned
#     0x20 B CENS block.
#
# Known constants (game 01.002.001, base 0x400000 -- verified live, unchanged from Stage 2):
#   GENF  = 0x0A049F0
#   CENS  = 0x0EBC6E00 (+0x00 ring ptr, +0x08 table ptr, +0x10 ver, +0x14 ring write counter,
#                       +0x18 calls, +0x1C full;  the tap writes +0x00 (read) and +0x14 (lock xadd))
#   MAGIC = 0x534E4543 ("CENS")
#   NENT  = 2048, ENTB = 32, PROBE = 16 (i = 0..15 inclusive), TABLEB = 0x10000 (2048*32)
#   hash  = (u64)(wp * 0x9E3779B97F4A7C15) >> 53   (top 11 bits -> base index 0..2047)
#
# HOST CONTRACT: the table must be exactly 2048 x 32 = 0x10000 bytes and the ring at least
#   2048 x 0x420 = 0x210000 bytes. The 0x7FF masks (probe + ring index) and the 0x420 record
#   stride are hard-coded, so a smaller table or ring needs a new cave.
#
    .text
    .globl stage5_gen
    .type  stage5_gen, @function
stage5_gen:
    pushq   %rbx                      # callee-saved; will hold CENS.table (table base)
    pushq   %rbp                      # callee-saved; holds GENF's full return
    pushq   %r13                      # callee-saved; will hold wp across the call
    movq    %rdi, %r13                # r13 := wp (kept intact; the call clobbers caller-saved)
    movabs  $0x0A049F0, %r11          # r11 := GENF
    call    *%r11                     # rax = GenerateFrame(wp)   [RSP 16-aligned: 3 pushes]
    movq    %rax, %rbp                # stash GENF's FULL return (we own rbp here)

    # ---------- CENS preamble (identical to the PASSED stage2.S) ----------
    movabs  $0x0EBC6E00, %r9          # r9 := CENS
    movl    0x10(%r9), %eax          # eax := CENS.ver
    cmpl    $0x534E4543, %eax        # != MAGIC -> just restore + ret
    jne     .S5ret
    lock
    incl    0x18(%r9)                # CENS.calls++  (every armed call, keyed or not)
    movq    0x8(%r9), %rbx           # rbx := CENS.table (host set pre-arm)
    testq   %rbx, %rbx
    jz      .S5ret                   # defensive: host-driven, normally always set

    # ---------- key + base hash: key = wp (r13, intact); h = (u64)(wp * 0x9E3779B97F4A7C15) >> 53 ----------
    movabs  $0x9E3779B97F4A7C15, %rax   # 64-bit Fibonacci multiplier
    imulq   %r13, %rax                  # rax := (u64)(wp * K); 2-operand form, rdx untouched
    shrq    $53, %rax                   # rax := top 11 bits -> base index 0..2047
    movl    %eax, %r8d                  # r8 := base index h

    # ---------- entry = table + ((h+i) & 0x7FF) * 32 ; bounded linear probe (i = 0..15) ----------
    movl    $0, %ecx                 # rcx := i (probe counter, zero-extended)

.S5loop:
    movl    %r8d, %eax               # eax := h (base index)
    addl    %ecx, %eax               # eax := h + i
    andl    $0x7FF, %eax             # eax := idx (0..2047) -> ALWAYS in bounds
    movq    %rax, %rsi               # rsi := idx
    shlq    $5, %rsi                 # rsi := idx * 32  (entry byte offset)
    addq    %rbx, %rsi               # rsi := entry ptr
    movq    0x0(%rsi), %rax          # rax := entry.key (0 = empty)
    cmpq    %r13, %rax               # entry.key == wp ?  (cmpq does not clobber rax)
    je      .S5update                # our wp already has this row -> update in place
    testq   %rax, %rax               # entry.key == 0 ?  (slot still empty)
    je      .S5claim                 # empty slot -> try an atomic claim
    # occupied by a DIFFERENT wp -> next probe position
    incl    %ecx                     # i++
    cmpl    $15, %ecx                # cap at 16 probes (i = 0..15)
    jle     .S5loop
    # exhausted all 16 probes, no matching/empty slot -> count as full
    lock
    incl    0x1C(%r9)                # CENS.full++
    jmp     .S5ret
.S5claim:
    # 64-bit atomic claim (stage2/REVIEW.md option (b)). rax == 0 (the empty key we just read);
    #   r13 == wp (the key to store). cmpxchg compares the memory against RAX(0) and, on success,
    #   stores R13 (wp). No call between our read and the lock, so rax/r13 are stable.
    lock
    cmpxchg %r13, (%rsi)             # atomic: if *(%rsi)==0: *(%rsi)=wp ; ZF set -> claimed
    je      .S5update                # won the claim -> fill the rest below
    # lost it: rax = the key another thread left here. Branch:
    cmpq    %r13, %rax               # same wp as us?
    je      .S5update                # yes -> just update counters
    # different wp, and no room left in our 16-probe window -> probe on:
    incl    %ecx                     # i++
    cmpl    $15, %ecx
    jle     .S5loop
    lock
    incl    0x1C(%r9)                # CENS.full++
    jmp     .S5ret
.S5update:
    movzwl  0x78(%r13), %eax         # eax := u16 ch    (wp + 0x78)
    movw    %ax, 0x12(%rsi)          # entry.ch    (last writer wins)
    movzwl  0x34(%r13), %eax         # eax := u16 id   (wp + 0x34)
    movw    %ax, 0x10(%rsi)          # entry.id    (last writer wins)
    movzwl  0x08(%r13), %eax         # eax := u16 slot0 (wp + 0x08)
    movw    %ax, 0x14(%rsi)          # entry.slot0 (last writer wins)
    lock
    incl    0x8(%rsi)                # entry.calls++  (every call)
    testb   %bpl, %bpl               # active? (GENF returned non-zero)
    jz      .S5ret
    lock
    incl    0xC(%rsi)                # entry.active++
    # --- tap: for a new mono sound, copy one 256-float block per call into the ring ---
    # (first 16 calls per wp; CENS+0x00 ring ptr, CENS+0x14 wcount; see header comments)
    movzwl  0x78(%r13), %eax          # eax := u16 ch (wp+0x78)
    cmpl    $1, %eax                  # mono only (ch == 1)
    jne     .S5ret                    # not mono -> no tap
    movq    0x0(%r9), %r10            # r10 := ring = CENS+0x00
    testq   %r10, %r10
    jz      .S5ret                    # ring == 0 -> tap off
    movabs  $0x0EBBB860, %rax         # AUDG holder
    movq    (%rax), %r8               # r8 := g = u64 [AUDG]
    testq   %r8, %r8
    jz      .S5ret                    # AUDG == 0 -> no tick source
    movl    0x1548(%r8), %r11d        # r11d := tick = u32 [g+0x1548]
    movl    0x18(%rsi), %eax          # eax := entry.lasttick (old)
    movl    %r11d, 0x18(%rsi)         # entry.lasttick = tick
    movl    %r11d, %ecx               # ecx := tick (copy)
    subl    %eax, %ecx                # ecx := d = (u32)(tick - lasttick)
    cmpl    $20, %ecx                 # unsigned: gap of >= 21 ticks?
    jbe     .S5tap_blk                # d <= 20 -> keep counting blocks
    movw    $0, 0x16(%rsi)            # gap -> restart: entry.tapn = 0
.S5tap_blk:
    movzwl  0x16(%rsi), %r8d          # r8d := blk = entry.tapn
    cmpl    $16, %r8d                 # blk >= 16 ?
    jae     .S5ret                    # 16 blocks already tapped -> no more taps for this wp
    movabs  $0x0E142B98, %rcx         # OUTG holder
    movq    (%rcx), %rcx              # rcx := o = u64 [OUTG]
    testq   %rcx, %rcx
    jz      .S5ret                    # OUTG == 0
    movq    0x28(%rcx), %rdi          # rdi := ob = u64 [o+0x28]
    testq   %rdi, %rdi
    jz      .S5ret                    # ob == 0
    movzwl  0x08(%r13), %edx          # edx := slot = u16 [wp+0x08] (read ONCE; kept for rec+0x0C)
    cmpl    $4096, %edx
    jae     .S5ret                    # slot out of mixer range -> no tap
    movl    %edx, %ecx                # ecx := slot (copy; the slot itself stays in edx)
    shll    $10, %ecx                 # ecx := slot * 0x400 (byte offset; < 2^22)
    addq    %rdi, %rcx                # rcx := src = ob + slot*0x400 (rdi := ob)
    movl    $1, %eax
    lock
    xaddl   %eax, 0x14(%r9)           # eax := old CENS.wcount ; CENS.wcount++ (r9 free after)
    leal    1(%rax), %r9d             # r9d := seq = idx + 1 (kept for rec+0x10)
    andl    $0x7FF, %eax              # eax := idx & 0x7FF (ring record index)
    imull   $0x420, %eax, %eax        # eax := idx * 0x420 (record stride; fits 32-bit)
    addq    %r10, %rax                # rax := rec ; r10 (ring) now free
    movq    %rsi, %r10                # r10 := entry pointer (kept across rep movsl)
    leaq    0x20(%rax), %rdi          # rdi := rec+0x20 := dst (ob consumed above)
    movq    %rcx, %rsi                # rsi := src
    movl    $256, %ecx                # ecx := 256 dwords (1024 B = 256 floats)
    cld
    rep movsl                         # copy the block (clobbers rsi/rdi/rcx only; rdx=slot survives)
    movq    %r13, 0x0(%rax)           # rec+0x00 := wp
    movl    %r11d, 0x8(%rax)          # rec+0x08 := tick
    movw    %dx, 0xC(%rax)            # rec+0x0C := slot (same value that was copied)
    movw    %r8w, 0xE(%rax)           # rec+0x0E := blk
    sfence
    movl    %r9d, 0x10(%rax)          # rec+0x10 := seq (stored LAST)
    leal    1(%r8), %esi              # esi := blk + 1
    movw    %si, 0x16(%r10)           # entry.tapn = blk + 1  (+0x1C pad never written)
.S5ret:
    movq    %rbp, %rax               # restore GENF's FULL return to rax
    popq    %r13
    popq    %rbp
    popq    %rbx
    ret
    .size  stage5_gen, .-stage5_gen
