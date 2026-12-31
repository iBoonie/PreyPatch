#include "common.h"

BYTE *prey;

BOOL in_prey(const void *at, size_t len)
{
    IMAGE_DOS_HEADER *dos = (IMAGE_DOS_HEADER *)prey;
    IMAGE_NT_HEADERS *nt = (IMAGE_NT_HEADERS *)(prey + dos->e_lfanew);
    const BYTE *p = at;
    return p >= prey && p + len <= prey + nt->OptionalHeader.SizeOfImage;
}

/* FALSE on a different PreyDll.dll */
BOOL expect(DWORD rva, const void *bytes, size_t len)
{
    return in_prey(prey + rva, len) && !memcmp(prey + rva, bytes, len);
}

BOOL write_code(void *at, const void *bytes, size_t len)
{
    DWORD old, tmp;
    if (!VirtualProtect(at, len, PAGE_EXECUTE_READWRITE, &old)) {
        return FALSE;
    }
    memcpy(at, bytes, len);
    VirtualProtect(at, len, old, &tmp);
    FlushInstructionCache(GetCurrentProcess(), at, len);
    return TRUE;
}

/* a page within rel32 range of PreyDll */
BYTE *alloc_near(void)
{
    SYSTEM_INFO si;
    GetSystemInfo(&si);
    ULONG_PTR step = si.dwAllocationGranularity;
    ULONG_PTR start = (ULONG_PTR)prey & ~(step - 1);
    for (ULONG_PTR d = step; d < 0x70000000 && d < start; d += step) {
        void *p = VirtualAlloc((void *)(start - d), 4096, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
        if (p) {
            return p;
        }
    }
    return NULL;
}

/* 14 byte absolute jmp */
void put_jump(BYTE *at, const void *target)
{
    memcpy(at, "\xFF\x25\0\0\0\0", 6);
    memcpy(at + 6, &target, 8);
}

/* turn the len byte call at rva into a call to hook, by way of a nearby stub */
BOOL hook_call(DWORD rva, size_t len, void *hook)
{
    BYTE *stub = alloc_near();
    if (!stub) {
        return FALSE;
    }
    put_jump(stub, hook);
    DWORD old;
    if (!VirtualProtect(stub, 4096, PAGE_EXECUTE_READ, &old)) {
        return FALSE;
    }
    BYTE code[8] = {0xE8, 0, 0, 0, 0, 0x90, 0x90, 0x90};
    INT32 disp = (INT32)(stub - (prey + rva + 5));
    memcpy(code + 1, &disp, 4);
    return write_code(prey + rva, code, len);
}

/* for vtables and imports */
BOOL swap_slot(void **slot, void *with, void **old_value)
{
    DWORD old, tmp;
    if (*slot == with) {
        return TRUE;
    }
    if (!VirtualProtect(slot, 8, PAGE_READWRITE, &old)) {
        return FALSE;
    }
    *old_value = *slot;
    *slot = with;
    VirtualProtect(slot, 8, old, &tmp);
    return TRUE;
}
