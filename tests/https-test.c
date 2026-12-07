/* WinePS4's HTTPS test: GETs through Windows' own TLS (secur32's Schannel) with WinHTTP and with
 * WinINet (InternetOpenUrl), from a 64-bit program and then from its 32-bit twin (WoW64).
 *
 *   https-test.exe            the tests, then https-test32.exe's (beside it), then a message box
 *   https-test32.exe --child  (its own tests only, added to the file)
 *
 * Results: C:\https-test.txt (also printed), one line per GET. Built by tests/build.sh. */
#include <windows.h>
#include <wininet.h>
#include <stdio.h>
#include <string.h>

DWORD winhttp_get(const WCHAR *host, const WCHAR *path, DWORD *bytes, DWORD *error, DWORD *flags);

static const struct
{
    const char *url;
    const WCHAR *host, *path;
} tests[] =
{
    { "https://example.com/", L"example.com", L"/" },
    { "https://letsencrypt.org/", L"letsencrypt.org", L"/" },  /* (an ECDSA chain) */
    { "https://api.steampowered.com/ISteamWebAPIUtil/GetServerInfo/v1/", L"api.steampowered.com",
      L"/ISteamWebAPIUtil/GetServerInfo/v1/" },
};

#ifdef _WIN64
static const char bits[] = "64-bit";
#else
static const char bits[] = "32-bit";
#endif

static const char result_file[] = "C:\\https-test.txt";
static int passed, failed;

static void report(FILE *out, const char *api, const char *url, DWORD status, DWORD bytes, DWORD error,
                   DWORD flags, DWORD ms)
{
    char line[512];

    if (status == 200)
    {
        snprintf(line, sizeof(line), "OK   %s %-8s %s: 200, %lu bytes, %lu ms\n", bits, api, url, bytes, ms);
        passed++;
    }
    else if (status)
    {
        snprintf(line, sizeof(line), "FAIL %s %-8s %s: status %lu (%lu bytes, %lu ms)\n", bits, api, url, status,
                 bytes, ms);
        failed++;
    }
    else
    {
        snprintf(line, sizeof(line), "FAIL %s %-8s %s: error %lu, secure flags %#lx (%lu ms)\n", bits, api, url,
                 error, flags, ms);
        failed++;
    }
    fputs(line, stdout);
    if (out) fputs(line, out);
}

/* InternetOpenUrl's GET: the status code (0: failed, *error says why) */
static DWORD wininet_get(const char *url, DWORD *bytes, DWORD *error)
{
    HINTERNET internet, request = NULL;
    DWORD status = 0, size = sizeof(status), got, timeout = 20000;
    char buffer[8192];

    *bytes = 0;
    *error = 0;
    if (!(internet = InternetOpenA("WinePS4 https-test", INTERNET_OPEN_TYPE_PRECONFIG, NULL, NULL, 0)))
        goto fail;
    InternetSetOptionA(internet, INTERNET_OPTION_CONNECT_TIMEOUT, &timeout, sizeof(timeout));
    InternetSetOptionA(internet, INTERNET_OPTION_RECEIVE_TIMEOUT, &timeout, sizeof(timeout));
    if (!(request = InternetOpenUrlA(internet, url, NULL, 0,
                                     INTERNET_FLAG_RELOAD | INTERNET_FLAG_NO_CACHE_WRITE | INTERNET_FLAG_NO_UI, 0)))
        goto fail;
    if (!HttpQueryInfoA(request, HTTP_QUERY_STATUS_CODE | HTTP_QUERY_FLAG_NUMBER, &status, &size, NULL))
        goto fail;
    while (InternetReadFile(request, buffer, sizeof(buffer), &got) && got)
        *bytes += got;
    goto done;

fail:
    *error = GetLastError();
    status = 0;
done:
    if (request) InternetCloseHandle(request);
    if (internet) InternetCloseHandle(internet);
    return status;
}

static void run_tests(FILE *out)
{
    unsigned int i;

    for (i = 0; i < sizeof(tests) / sizeof(tests[0]); i++)
    {
        DWORD bytes, error, flags, status, start = GetTickCount();

        status = winhttp_get(tests[i].host, tests[i].path, &bytes, &error, &flags);
        report(out, "WinHTTP", tests[i].url, status, bytes, error, flags, GetTickCount() - start);

        start = GetTickCount();
        status = wininet_get(tests[i].url, &bytes, &error);
        report(out, "WinINet", tests[i].url, status, bytes, error, 0, GetTickCount() - start);
    }
}

/* https-test32.exe beside this program, waited for (two minutes at most) */
static void run_twin(FILE *out)
{
    char path[MAX_PATH], *slash, command[MAX_PATH + 32];
    STARTUPINFOA si = { sizeof(si) };
    PROCESS_INFORMATION pi;

    GetModuleFileNameA(NULL, path, sizeof(path));
    if ((slash = strrchr(path, '\\'))) slash[1] = 0;
    strcat(path, "https-test32.exe");
    snprintf(command, sizeof(command), "\"%s\" --child", path);
    if (!CreateProcessA(path, command, NULL, NULL, FALSE, 0, NULL, NULL, &si, &pi))
    {
        char line[400];
        snprintf(line, sizeof(line), "FAIL 32-bit: %s not started (error %lu)\n", path, GetLastError());
        fputs(line, stdout);
        if (out) fputs(line, out);
        failed++;
        return;
    }
    if (WaitForSingleObject(pi.hProcess, 120000) != WAIT_OBJECT_0)
    {
        if (out) fputs("FAIL 32-bit: no end after 2 minutes\n", out);
        failed++;
    }
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
}

int main(int argc, char **argv)
{
    BOOL child = argc > 1 && !strcmp(argv[1], "--child");
    char text[4096];
    size_t len;
    FILE *out;

    if (!child)
    {
        SYSTEMTIME now;
        GetLocalTime(&now);
        if ((out = fopen(result_file, "w")))
        {
            fprintf(out, "WinePS4 HTTPS test, %04u-%02u-%02u %02u:%02u\n", now.wYear, now.wMonth, now.wDay, now.wHour,
                    now.wMinute);
            fclose(out);
        }
    }
    out = fopen(result_file, "a");
    run_tests(out);
    if (out) fclose(out);
    if (child) return failed ? 1 : 0;

    out = fopen(result_file, "a");
    run_twin(out);
    if (out) fclose(out);

    /* the whole file in a message box */
    text[0] = 0;
    if ((out = fopen(result_file, "r")))
    {
        len = fread(text, 1, sizeof(text) - 1, out);
        text[len] = 0;
        fclose(out);
    }
    strncat(text, "\n(saved in C:\\https-test.txt)", sizeof(text) - strlen(text) - 1);
    MessageBoxA(NULL, text, strstr(text, "FAIL") ? "HTTPS test: something failed" : "HTTPS test: all passed",
                MB_OK | (strstr(text, "FAIL") ? MB_ICONWARNING : MB_ICONINFORMATION));
    return strstr(text, "FAIL") ? 1 : 0;
}
