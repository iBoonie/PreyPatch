#include "../core/common.h"

/* the bank applies the slider curve 2x on sfx and 3x on enemies (-12/-18 dB at half slider).
   flatten the extras as Init.bnk is read */

typedef struct {
    UINT64 position;
    UINT32 bufferSize, requestedSize;
} TransferInfo;
typedef int (*BankRead)(void *, void *, const void *, void *, TransferInfo *);
static BankRead real_bank_read;

/* param, type, accum, prop, curve id, scaling, npoints, (0,-1) */
static const struct {
    BYTE sig[22];
} extra_curves[] = {
    /* sfx bus, voice volume */
    {{0x77, 0xFC, 0xFA, 0xDA, 0x00, 0x01, 0x00, 0x52, 0xBC, 0x2B, 0x1D,
                               0x02, 0x02, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x80, 0xBF}},
    /* enemies bus, bus volume */
    {{0x77, 0xFC, 0xFA, 0xDA, 0x00, 0x01, 0x05, 0x9C, 0x78, 0x08, 0x08,
                                 0x02, 0x02, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x80, 0xBF}},
};

static void flatten_curves(BYTE *data, UINT32 size)
{
    if (size < sizeof extra_curves[0].sig) {
        return;
    }
    for (UINT32 i = 0; i <= size - sizeof extra_curves[0].sig; i++) {
        if (data[i] != extra_curves[0].sig[0]) {
            continue;
        }
        for (int c = 0; c < 2; c++) {
            if (memcmp(data + i, extra_curves[c].sig, sizeof extra_curves[c].sig)) {
                continue;
            }
            memset(data + i + 18, 0, 4); /* -1 -> 0 */
        }
    }
}

static int bank_read_hook(void *self_, void *file, const void *hint, void *buffer, TransferInfo *info)
{
    int result = real_bank_read(self_, file, hint, buffer, info);
    if (result == 1) {
        flatten_curves(buffer, info->requestedSize);
        quiet_psi(buffer, info->requestedSize);
    }
    return result;
}

const char *sfx_slider_fix(void)
{
    void **slot = (void **)(prey + game->bankread_slot);
    if (!in_prey(slot, 8) || *slot != (void *)(prey + game->bankread)) {
        return "sfx slider fix skipped: different PreyDll.dll version";
    }
    if (!swap_slot(slot, (void *)bank_read_hook, (void **)&real_bank_read)) {
        return "sfx slider fix failed: could not unprotect data";
    }
    return "sfx slider fix installed";
}
