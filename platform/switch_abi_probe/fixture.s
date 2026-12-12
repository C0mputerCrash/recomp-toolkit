.text
.globl switch_abi_fixture
.type switch_abi_fixture, @function
switch_abi_fixture:
    push edi
    mov edi, [esp + 8]
    mov eax, 5
    call add_seven
    mov edx, offset add_seven_va
    call edx
    mov [edi + 1], eax
    movups xmm0, [edi + 16]
    addps xmm0, [edi + 32]
    movups [edi + 48], xmm0
    fld dword ptr [edi + 16]
    fadd dword ptr [edi + 32]
    fstp dword ptr [edi + 64]
    cmp eax, 19
    pop edi
    ret 4
.size switch_abi_fixture, .-switch_abi_fixture

.type add_seven, @function
add_seven:
    add eax, 7
    ret
.size add_seven, .-add_seven
.set add_seven_va, TEXT_BASE + (add_seven - case_start)
