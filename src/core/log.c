#include "common.h"

BOOL sibling(wchar_t *path, const wchar_t *name)
{
    DWORD n = GetModuleFileNameW(self, path, MAX_PATH);
    if (!n || n >= MAX_PATH) {
        return FALSE;
    }
    wchar_t *slash = wcsrchr(path, L'\\');
    if (!slash || (slash - path) + wcslen(name) + 2 >= MAX_PATH) {
        return FALSE;
    }
    wcscpy(slash + 1, name);
    return TRUE;
}

/* the log only gets errors, so usually there's no file at all */
void problem(const char *fmt, ...)
{
    static BOOL started;
    wchar_t path[MAX_PATH];
    if (!sibling(path, L"prey_fixes.log")) {
        return;
    }
    FILE *f = _wfopen(path, started ? L"a" : L"w");
    if (!f) {
        return;
    }
    started = TRUE;
    va_list ap;
    va_start(ap, fmt);
    vfprintf(f, fmt, ap);
    va_end(ap);
    fputc('\n', f);
    fclose(f);
}

/* installer status lines, only the bad ones are written */
void report(const char *status)
{
    if (strstr(status, " skipped") || strstr(status, " failed")) {
        problem("%s", status);
    }
}
