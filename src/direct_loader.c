/*
 * testsigning variant: direct NtLoadDriver of our own signed driver.
 *
 * No BYOVD, no vulnerable third-party driver.  The embedded signed
 * kmbugcheck.sys is dropped to the data directory, registered as a kernel
 * driver service and loaded through the documented NtLoadDriver API.
 *
 * The target machine must trust our HFunction2013 signing cert: either the
 * shipped .cer is installed to Trusted Root + Trusted Publishers (normal
 * signed mode), or testsigning is enabled.  If the load fails, this reports
 * the NTSTATUS and returns an error; the caller does not fall back to the
 * user-mode NtRaiseHardError path.
 *
 * This TU is compiled only in the TESTSIGNING variant.
 */

#include "km.h"

#ifdef _WIN64
#ifdef KM_VARIANT_TESTSIGNING

#include "sys_bytes.h"

/* UNICODE_STRING is a WDK/ntdef type, not exported by the user-mode SDK.
 * This layout matches the NTAPI ABI (SHORT, SHORT, PWSTR) exactly; the
 * NtLoadDriver/NtUnloadDriver prototypes below take this local struct. */
typedef struct KM_UCS {
    USHORT Length;
    USHORT MaximumLength;
    PWSTR  Buffer;
} KM_UCS;

typedef LONG (NTAPI *PFN_NtLoadDriver)(KM_UCS *);
typedef LONG (NTAPI *PFN_NtUnloadDriver)(KM_UCS *);

#define KM_SVC_REG_PATH L"SYSTEM\\CurrentControlSet\\Services\\keepMovingKm"
#define KM_SVC_NT_PATH  L"\\Registry\\Machine\\System\\CurrentControlSet\\Services\\keepMovingKm"

#define KM_NT_SUCCESS(s) ((LONG)(s) >= 0)

static BOOL write_sys_blob(const wchar_t *path,
                           const unsigned char *data, unsigned int len)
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

int km_direct_load(const km_paths *paths)
{
    wchar_t sysPath[MAX_PATH];
    wchar_t fullPath[MAX_PATH];
    DWORD   fullLen;
    HKEY    hKey = NULL;
    HMODULE ntdll;
    PFN_NtLoadDriver   pLoad;
    PFN_NtUnloadDriver pUnload;
    KM_UCS    svcUcs;
    LONG    status = 0;
    BOOL    privOk;
    char    err[256];
    DWORD   type = 1;          /* SERVICE_KERNEL_DRIVER */
    DWORD   errorControl = 1;   /* SERVICE_ERROR_NORMAL  */
    DWORD   start = 3;          /* SERVICE_DEMAND_START  */

    if (kmbugcheck_sys_len == 0) {
        KM_WARN("no embedded driver payload; direct load unavailable");
        return KM_EXIT_ERROR;
    }

    StringCchPrintfW(sysPath, MAX_PATH, L"%ls\\kmbugcheck.sys", paths->dir);

    if (!write_sys_blob(sysPath, kmbugcheck_sys, kmbugcheck_sys_len)) {
        KM_ERROR("failed to write embedded driver (kmbugcheck.sys)");
        return KM_EXIT_ERROR;
    }

    fullLen = GetFullPathNameW(sysPath, MAX_PATH, fullPath, NULL);
    if (fullLen == 0 || fullLen >= MAX_PATH) {
        KM_ERROR("cannot resolve full path for %ls", sysPath);
        DeleteFileW(sysPath);
        return KM_EXIT_ERROR;
    }

    err[0] = 0;
    privOk = km_enable_privilege(L"SeLoadDriverPrivilege", NULL,
                                 err, sizeof(err));
    KM_INFO("SeLoadDriverPrivilege: %s%s%s",
            privOk ? "enabled" : "NOT enabled",
            privOk ? "" : " - ", privOk ? "" : err);

    status = RegCreateKeyExW(HKEY_LOCAL_MACHINE, KM_SVC_REG_PATH, 0, NULL, 0,
                             KEY_SET_VALUE, NULL, &hKey, NULL);
    if (status != ERROR_SUCCESS) {
        KM_ERROR("cannot create driver service registry key (status %ld)",
                 (long)status);
        DeleteFileW(sysPath);
        return KM_EXIT_CRASH_CALL_FAIL;
    }

    RegSetValueExW(hKey, L"ImagePath", 0, REG_EXPAND_SZ,
                   (const BYTE *)fullPath,
                   (DWORD)((wcslen(fullPath) + 1) * sizeof(WCHAR)));
    RegSetValueExW(hKey, L"Type", 0, REG_DWORD,
                   (const BYTE *)&type, sizeof(type));
    RegSetValueExW(hKey, L"ErrorControl", 0, REG_DWORD,
                   (const BYTE *)&errorControl, sizeof(errorControl));
    RegSetValueExW(hKey, L"Start", 0, REG_DWORD,
                   (const BYTE *)&start, sizeof(start));
    RegCloseKey(hKey);
    hKey = NULL;

    ntdll = GetModuleHandleW(L"ntdll.dll");
    if (ntdll == NULL) {
        KM_ERROR("ntdll.dll is not loaded");
        status = (LONG)0xC0000001L;
        goto cleanup;
    }
    pLoad = (PFN_NtLoadDriver)(void *)GetProcAddress(ntdll, "NtLoadDriver");
    pUnload = (PFN_NtUnloadDriver)(void *)GetProcAddress(ntdll, "NtUnloadDriver");
    if (pLoad == NULL) {
        KM_ERROR("NtLoadDriver not exported by ntdll.dll");
        status = (LONG)0xC0000001L;
        goto cleanup;
    }

    svcUcs.Buffer = (PWCHAR)KM_SVC_NT_PATH;
    svcUcs.Length = (USHORT)(wcslen(KM_SVC_NT_PATH) * sizeof(WCHAR));
    svcUcs.MaximumLength = svcUcs.Length + sizeof(WCHAR);

    KM_INFO("loading signed driver via NtLoadDriver");
    status = pLoad(&svcUcs);

    if (KM_NT_SUCCESS(status)) {
        KM_INFO("driver loaded; DriverEntry should have raised the bugcheck");
        /* Reaching here means the driver returned instead of bugchecking. */
        if (pUnload != NULL)
            pUnload(&svcUcs);
    } else {
        KM_ERROR("NtLoadDriver failed: NTSTATUS 0x%08lX",
                 (unsigned long)(ULONG)status);
    }

cleanup:
    RegDeleteKeyExW(HKEY_LOCAL_MACHINE, KM_SVC_REG_PATH, 0, 0);
    DeleteFileW(sysPath);

    return KM_NT_SUCCESS(status) ? KM_EXIT_OK : KM_EXIT_CRASH_CALL_FAIL;
}

#endif /* KM_VARIANT_TESTSIGNING */
#endif /* _WIN64 */
