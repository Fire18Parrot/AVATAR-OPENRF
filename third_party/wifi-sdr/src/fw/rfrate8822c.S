# SPDX-License-Identifier: GPL-2.0-only
# Register store rate on the 8822C embedded CPU (MIPS16): how fast can the CPU write RF 0x58 (the TX LO-leak
# IDAC trims) through the Jaguar3 direct RF window, against the legacy 3-wire write port and a plain BB
# register? For each entry, n iterations of 8 stores alternating A and B to one register, timed by REG 0x568.
# Linked at 0x8003003c (marker8822c.S). DMEM block at 0x80208000 (host-seeded):
#   +0  magic 0x52465231 ("RFR1")   +4  n (iterations of 8 stores)   +8  entries   +12 done (1)
#   +16 entries, 16 bytes each: register offset, A, B, elapsed us (written here)
        .set    noreorder
        .set    mips16

        .macro  LI32 reg, val
        lui     \reg, (((\val) + 0x8000) >> 16) & 0xffff
        addiu   \reg, ((\val) & 0xffff) - (((\val) & 0x8000) << 1)
        .endm

        .text
        .globl  _start
_start:
        LI32    $16, 0x80208000         # s0 = block
        lui     $17, 0xb864             # s1 = registers (uncached)
        addiu   $5, $16, 16             # a1 = entry
ent:    lw      $3, 0($5)
        addu    $3, $17, $3             # v1 = register
        lw      $6, 4($5)               # a2 = A
        lw      $7, 8($5)               # a3 = B
        lw      $2, 4($16)              # v0 = n
        lw      $4, 0x568($17)
        sw      $4, 12($5)              # t0
1:      sw      $6, 0($3)
        sw      $7, 0($3)
        sw      $6, 0($3)
        sw      $7, 0($3)
        sw      $6, 0($3)
        sw      $7, 0($3)
        sw      $6, 0($3)
        sw      $7, 0($3)
        addiu   $2, -1
        bnez    $2, 1b
        nop
        lw      $4, 0x568($17)
        lw      $2, 12($5)
        subu    $4, $4, $2
        sw      $4, 12($5)              # elapsed us
        addiu   $5, 16
        lw      $2, 8($16)
        addiu   $2, -1
        sw      $2, 8($16)
        bnez    $2, ent
        nop
        li      $2, 1
        sw      $2, 12($16)
2:      b       2b
        nop
