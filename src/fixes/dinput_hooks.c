#include "../core/common.h"

/* mouse movement and wheel come from dinput. the keyboard is here for the hotkey fix */

/* first part of the GUIDs for the system mouse and keyboard */
#define SYS_MOUSE 0x6F1D2B60
#define SYS_KEYBOARD 0x6F1D2B61

typedef HRESULT(WINAPI *CreateDevice)(void *self, const GUID *guid, void **device, void *outer);
typedef HRESULT(WINAPI *GetState)(void *device, DWORD size, void *data);
static CreateDevice real_create_device;
static GetState real_get_state;

static HRESULT WINAPI get_state_hook(void *device, DWORD size, void *data)
{
    HRESULT hr = real_get_state(device, size, data);
    if (SUCCEEDED(hr) && data && (size == 16 || size == 20)) {
        LONG *move = (LONG *)data;
        note_move(move[0], move[1]);
        note_wheel(move[2]);
    }
    return hr;
}

typedef HRESULT(WINAPI *SetCoop)(void *device, HWND window, DWORD flags);
static SetCoop real_set_coop;
static void *keyboard;

static HRESULT WINAPI set_coop_hook(void *device, HWND window, DWORD flags)
{
    /* the game grabs the keyboard in a way that blocks other programs' hotkeys.
       drop NOWINKEY (0x10) and exclusive (1), ask for shared (2) */
    if (device == keyboard && (flags & 0x11)) {
        flags = (flags & ~0x11u) | 2;
    }
    return real_set_coop(device, window, flags);
}

static HRESULT WINAPI create_device_hook(void *self, const GUID *guid, void **device, void *outer)
{
    HRESULT hr = real_create_device(self, guid, device, outer);
    if (FAILED(hr) || !guid) {
        return hr;
    }
    void **vtable = *(void ***)*device;
    if (guid->Data1 == SYS_KEYBOARD) {
        keyboard = *device;
        if (!swap_slot(vtable + 13, (void *)set_coop_hook, (void **)&real_set_coop)) {
            problem("hotkey fix failed: could not hook the keyboard");
        }
    } else if (guid->Data1 == SYS_MOUSE) {
        swap_slot(vtable + 9, (void *)get_state_hook, (void **)&real_get_state);
    }
    return hr;
}

/* called with each IDirectInput8 the game creates */
void dinput_hooks(void *dinput)
{
    swap_slot((*(void ***)dinput) + 3, (void *)create_device_hook, (void **)&real_create_device);
}
