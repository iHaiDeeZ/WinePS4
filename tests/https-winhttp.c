/* https-test's WinHTTP half (its own file: winhttp.h and wininet.h don't go together). */
#include <windows.h>
#include <winhttp.h>
#include <stdio.h>
#include <string.h>

static DWORD secure_failure;  /* (WINHTTP_CALLBACK_STATUS_SECURE_FAILURE's flags) */

static void CALLBACK status_callback(HINTERNET handle, DWORD_PTR context, DWORD status, void *info, DWORD size)
{
    if (status == WINHTTP_CALLBACK_STATUS_SECURE_FAILURE && info && size >= sizeof(DWORD))
        secure_failure = *(DWORD *)info;
}

/* GET https://host/path: the status code (0: failed, *error says why), the body's size in *bytes */
DWORD winhttp_get(const WCHAR *host, const WCHAR *path, DWORD *bytes, DWORD *error, DWORD *flags)
{
    HINTERNET session = NULL, connection = NULL, request = NULL;
    DWORD status = 0, size = sizeof(status), got;
    char buffer[8192];

    *bytes = 0;
    *error = 0;
    *flags = 0;
    secure_failure = 0;
    if (!(session = WinHttpOpen(L"WinePS4 https-test", WINHTTP_ACCESS_TYPE_DEFAULT_PROXY, WINHTTP_NO_PROXY_NAME,
                                WINHTTP_NO_PROXY_BYPASS, 0)))
        goto fail;
    WinHttpSetTimeouts(session, 15000, 15000, 20000, 20000);
    if (!(connection = WinHttpConnect(session, host, INTERNET_DEFAULT_HTTPS_PORT, 0)))
        goto fail;
    if (!(request = WinHttpOpenRequest(connection, L"GET", path, NULL, WINHTTP_NO_REFERER,
                                       WINHTTP_DEFAULT_ACCEPT_TYPES, WINHTTP_FLAG_SECURE)))
        goto fail;
    WinHttpSetStatusCallback(request, status_callback, WINHTTP_CALLBACK_FLAG_SECURE_FAILURE, 0);
    if (!WinHttpSendRequest(request, WINHTTP_NO_ADDITIONAL_HEADERS, 0, WINHTTP_NO_REQUEST_DATA, 0, 0, 0) ||
        !WinHttpReceiveResponse(request, NULL))
        goto fail;
    if (!WinHttpQueryHeaders(request, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                             WINHTTP_HEADER_NAME_BY_INDEX, &status, &size, WINHTTP_NO_HEADER_INDEX))
        goto fail;
    while (WinHttpReadData(request, buffer, sizeof(buffer), &got) && got)
        *bytes += got;
    goto done;

fail:
    *error = GetLastError();
    *flags = secure_failure;
    status = 0;
done:
    if (request) WinHttpCloseHandle(request);
    if (connection) WinHttpCloseHandle(connection);
    if (session) WinHttpCloseHandle(session);
    return status;
}
