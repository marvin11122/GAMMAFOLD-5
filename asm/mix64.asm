; GammaFold 5 — hand-written x86-64 assembly primitives (System V AMD64 ABI)
; NASM syntax, position independent, no libc dependency.
;
; Exports:
;   uint64_t gf5_fnv1a64(const uint8_t *data, size_t len)
;   uint64_t gf5_mix64(uint64_t x)
;
; The two functions together define the deterministic routing hash:
;   hash64 = gf5_mix64(gf5_fnv1a64(prompt_bytes, strlen(prompt)))
;   route  = hash64 % 4

bits 64
default rel

section .text

; ---------------------------------------------------------------------------
; uint64_t gf5_fnv1a64(const uint8_t *data, size_t len)
;   rdi = data, rsi = len -> rax = FNV-1a 64-bit digest
; ---------------------------------------------------------------------------
global gf5_fnv1a64:function
gf5_fnv1a64:
    mov rax, 0xcbf29ce484222325        ; offset basis
    test rdi, rdi
    jz .done
    test rsi, rsi
    jz .done
    mov r8, 0x100000001b3              ; FNV prime
.loop:
    movzx rcx, byte [rdi]              ; zero-extend next byte
    xor rax, rcx                       ; hash ^= byte
    imul rax, r8                       ; hash *= prime (mod 2^64)
    inc rdi
    dec rsi
    jnz .loop
.done:
    ret

; ---------------------------------------------------------------------------
; uint64_t gf5_mix64(uint64_t x)
;   SplitMix64 finalizer: avalanche x into a well-distributed 64-bit value.
;   rdi = x -> rax = mixed
; ---------------------------------------------------------------------------
global gf5_mix64:function
gf5_mix64:
    mov rax, rdi
    mov rdx, rax
    shr rdx, 30
    xor rax, rdx
    mov rdx, 0xbf58476d1ce4e5b9
    imul rax, rdx
    mov rdx, rax
    shr rdx, 27
    xor rax, rdx
    mov rdx, 0x94d049bb133111eb
    imul rax, rdx
    mov rdx, rax
    shr rdx, 31
    xor rax, rdx
    ret

; Mark stack non-executable (required by modern toolchains / linkers).
section .note.GNU-stack noalloc noexec nowrite progbits
