/*
 * Kernel-driver launch dispatch (v2.1.0, x64).
 *
 * The two build variants take different load paths:
 *
 *   KM_VARIANT_BYOVD       - drop the embedded gdrv.sys + our driver, then load
 *                            our driver through the vendored GDRVLoader bypass.
 *   KM_VARIANT_TESTSIGNING - drop only our signed driver and load it directly
 *                            via NtLoadDriver (see direct_loader.c).
 *
 * On a non-x64 build there is no kernel path at all.
 */

#include "km.h"

#ifdef _WIN64

#if defined(KM_VARIANT_TESTSIGNING)

extern int km_direct_load(const km_paths *paths);

int km_driver_launch(const km_paths *paths)
{
    return km_direct_load(paths);
}

#else  /* BYOVD variant */

#include "sys_bytes.h"

/* Bridge defined in gdrv_bridge.cpp (extern "C"). */
extern int  km_gdrv_drop_loader(const wchar_t *path);
extern long km_gdrv_load_driver(const wchar_t *loader,
                                const wchar_t *target,
                                int hidden);

static BOOL write_blob(const wchar_t *path,
                       const unsigned char *data,
                       unsigned int len)
{
    HANDLE h = CreateFileW(path, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS,
                           FILE_ATTRIBUTE_NORMAL, NULL);
    DWORD  written = 0;
    BOOL   ok;

    if (h == INVALID_HANDLE_VALUE)
        return FALSE;

    ok = WriteFile(h, data, len, &written, NULL) && written == len;
    CloseHandle(h);
    return ok;
}

static int km_byovd_launch(const km_paths *paths)
{
    wchar_t gdrv[MAX_PATH];
    wchar_t sys[MAX_PATH];
    long    status;

    if (kmbugcheck_sys_len == 0) {
        KM_WARN("no embedded driver payload; kernel launch unavailable");
        return KM_EXIT_ERROR;
    }

    StringCchPrintfW(gdrv, MAX_PATH, L"%ls\\gdrv.sys", paths->dir);
    StringCchPrintfW(sys,  MAX_PATH, L"%ls\\kmbugcheck.sys", paths->dir);

    if (!km_gdrv_drop_loader(gdrv)) {
        KM_ERROR("failed to drop embedded loader driver (gdrv.sys)");
        return KM_EXIT_ERROR;
    }

    if (!write_blob(sys, kmbugcheck_sys, kmbugcheck_sys_len)) {
        KM_ERROR("failed to write embedded bugcheck driver (kmbugcheck.sys)");
        DeleteFileW(gdrv);
        return KM_EXIT_ERROR;
    }

    KM_INFO("loading bugcheck driver through GDRVLoader bypass");
    status = km_gdrv_load_driver(gdrv, sys, TRUE);

    DeleteFileW(gdrv);
    DeleteFileW(sys);

    if (status >= 0) {
        KM_INFO("driver loaded; DriverEntry should have raised the bugcheck");
        return KM_EXIT_OK;
    }

    KM_ERROR("km_gdrv_load_driver failed: NTSTATUS 0x%08lx",
             (unsigned long)status);
    return KM_EXIT_CRASH_CALL_FAIL;
}

int km_driver_launch(const km_paths *paths)
{
    return km_byovd_launch(paths);
}

#endif /* KM_VARIANT_TESTSIGNING */

#else  /* !_WIN64 */

int km_driver_launch(const km_paths *paths)
{
    (void)paths;
    KM_WARN("kernel driver path is not available on this architecture");
    return KM_EXIT_ERROR;
}

#endif /* _WIN64 */
