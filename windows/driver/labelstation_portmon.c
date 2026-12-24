#define _WIN32_WINNT 0x0601
#define NTDDI_VERSION 0x06010000
#define WIN32_LEAN_AND_MEAN

#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <wchar.h>
#include <windows.h>
#include <winerror.h>
#include <winhttp.h>
#include <winspool.h>
// clang-format off
#include <winsplp.h>
// clang-format on

#define MONITOR_NAME L"LabelStation Raw TCP"
#define MONITOR_REG_PATH \
    L"SYSTEM\\CurrentControlSet\\Control\\Print\\Monitors\\LabelStation Raw TCP"
#define PORTS_REG_PATH MONITOR_REG_PATH L"\\Ports"
#define RAW_ENDPOINT_WIDE L"/peetouch/raw"
#define PORT_DESCRIPTION L"LabelStation peetouch HTTP port"
#define DEFAULT_HTTP_PORT 80
#define PORT_NAME_CHARS 256
#define PORT_HOST_CHARS 260
#define MAX_PORTS 128
#define CONNECT_TIMEOUT_MS 5000
#define SEND_TIMEOUT_MS 10000
#define RECV_TIMEOUT_MS 10000
#define EMPTY_READ_WAIT_MS 250

#define HTTP_RESPONSE_MAX (1024 * 1024)
#define HTTP_READ_CHUNK_SIZE (64 * 1024)
#define RAW_HTTP_CHUNK_SIZE (60 * 1024)
typedef struct _LS_PORT {
    CRITICAL_SECTION lock;
    HANDLE data_event;
    WCHAR name[PORT_NAME_CHARS];
    WCHAR host[PORT_HOST_CHARS];
    USHORT port;
    WCHAR printer_name[PORT_NAME_CHARS];
    DWORD job_id;
    uint8_t *response;
    DWORD response_len;
    DWORD response_pos;
    uint8_t last_status[32];
    BOOL have_last_status;
    BOOL data_since_status;
} LS_PORT;

typedef struct _LS_MONITOR2 {
    MONITOR2 monitor;
    DWORD(WINAPI *pfnPowerEvent)(HANDLE hMonitor, DWORD event, void *pSettings);
} LS_MONITOR2;

static LS_MONITOR2 g_monitor2;

static void *ResizeBuffer(void *buffer, size_t size)
{
    if (!buffer) {
        return HeapAlloc(GetProcessHeap(), 0, size);
    }
    return HeapReAlloc(GetProcessHeap(), 0, buffer, size);
}

static BOOL ReadRegString(HKEY key, const WCHAR *name, WCHAR *out, DWORD out_chars)
{
    DWORD type = 0;
    DWORD bytes = out_chars * (DWORD)sizeof(WCHAR);
    LONG status;

    if (!out || out_chars == 0) {
        return FALSE;
    }
    out[0] = 0;
    status = RegQueryValueExW(key, name, NULL, &type, (LPBYTE)out, &bytes);
    if ((status != ERROR_SUCCESS && status != ERROR_MORE_DATA) ||
        (type != REG_SZ && type != REG_EXPAND_SZ) || bytes < sizeof(WCHAR) ||
        (bytes % sizeof(WCHAR)) != 0) {
        out[0] = 0;
        return FALSE;
    }
    out[(bytes / sizeof(WCHAR)) < out_chars ? (bytes / sizeof(WCHAR)) : (out_chars - 1)] = 0;
    return out[0] != 0;
}

static BOOL ReadRegDword(HKEY key, const WCHAR *name, DWORD *value)
{
    DWORD type = 0;
    DWORD bytes = sizeof(DWORD);
    DWORD data = 0;

    if (RegQueryValueExW(key, name, NULL, &type, (LPBYTE)&data, &bytes) != ERROR_SUCCESS ||
        type != REG_DWORD || bytes != sizeof(DWORD)) {
        return FALSE;
    }
    *value = data;
    return TRUE;
}

static BOOL BuildPortRegPath(const WCHAR *port_name, WCHAR *path, size_t path_chars)
{
    int written;

    if (!port_name || !path || path_chars == 0) {
        return FALSE;
    }
    written = _snwprintf(path, path_chars, L"%s\\Ports\\%s", MONITOR_REG_PATH, port_name);
    if (written < 0 || (size_t)written >= path_chars) {
        path[path_chars - 1] = 0;
        return FALSE;
    }
    return TRUE;
}

static BOOL ReadPortConfig(LS_PORT *ctx)
{
    WCHAR path[1024];
    HKEY key = NULL;
    DWORD port_number = DEFAULT_HTTP_PORT;
    BOOL have_host = FALSE;

    if (!BuildPortRegPath(ctx->name, path, sizeof(path) / sizeof(path[0]))) {
        SetLastError(ERROR_INVALID_PARAMETER);
        return FALSE;
    }
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, path, 0, KEY_READ, &key) != ERROR_SUCCESS) {
        SetLastError(ERROR_FILE_NOT_FOUND);
        return FALSE;
    }

    if (ReadRegString(key, L"IPAddress", ctx->host, PORT_HOST_CHARS) ||
        ReadRegString(key, L"HostName", ctx->host, PORT_HOST_CHARS)) {
        have_host = TRUE;
    }
    if (ReadRegDword(key, L"PortNumber", &port_number) && port_number > 0 && port_number <= 65535) {
        ctx->port = (USHORT)port_number;
    } else {
        ctx->port = DEFAULT_HTTP_PORT;
    }
    RegCloseKey(key);

    if (!have_host) {
        SetLastError(ERROR_FILE_NOT_FOUND);
        return FALSE;
    }
    return TRUE;
}

static void ClearResponseLocked(LS_PORT *ctx)
{
    if (ctx->response) {
        HeapFree(GetProcessHeap(), 0, ctx->response);
        ctx->response = NULL;
    }
    ctx->response_len = 0;
    ctx->response_pos = 0;
    if (ctx->data_event) {
        ResetEvent(ctx->data_event);
    }
}

static void RememberStatusLocked(LS_PORT *ctx, const uint8_t *data, DWORD length)
{
    DWORD i;

    if (!data || length < 32) {
        return;
    }
    for (i = 0; i + 32 <= length; i++) {
        if (data[i] == 0x80 && data[i + 1] == 0x20 && data[i + 2] == 0x42 && data[i + 18] == 0) {
            memcpy(ctx->last_status, data + i, 32);
            ctx->have_last_status = TRUE;
            return;
        }
    }
}

static BOOL IsStatusControlCommand(const uint8_t *data, DWORD length)
{
    if (!data) {
        return FALSE;
    }
    if (length == 2 && data[0] == 0x1b && data[1] == 0x40) {
        return TRUE;
    }
    if (length == 3 && data[0] == 0x1b && data[1] == 0x69 && data[2] == 0x53) {
        return TRUE;
    }
    return FALSE;
}

static BOOL AppendResponseLocked(LS_PORT *ctx, const uint8_t *data, DWORD length)
{
    uint8_t *buffer;
    DWORD remaining;

    if (length == 0) {
        return TRUE;
    }
    RememberStatusLocked(ctx, data, length);
    if (ctx->response_pos > 0) {
        remaining = ctx->response_len - ctx->response_pos;
        if (remaining > 0) {
            memmove(ctx->response, ctx->response + ctx->response_pos, remaining);
        }
        ctx->response_len = remaining;
        ctx->response_pos = 0;
        if (remaining == 0 && ctx->response) {
            HeapFree(GetProcessHeap(), 0, ctx->response);
            ctx->response = NULL;
        }
    }
    if (ctx->response_len > HTTP_RESPONSE_MAX - length) {
        SetLastError(ERROR_BUFFER_OVERFLOW);
        return FALSE;
    }
    buffer = (uint8_t *)ResizeBuffer(ctx->response, (size_t)ctx->response_len + length);
    if (!buffer) {
        SetLastError(ERROR_NOT_ENOUGH_MEMORY);
        return FALSE;
    }
    memcpy(buffer + ctx->response_len, data, length);
    ctx->response = buffer;
    ctx->response_len += length;
    if (ctx->data_event) {
        SetEvent(ctx->data_event);
    }
    return TRUE;
}

static void CloseHttpHandles(HINTERNET request, HINTERNET connect, HINTERNET session)
{
    if (request) {
        WinHttpCloseHandle(request);
    }
    if (connect) {
        WinHttpCloseHandle(connect);
    }
    if (session) {
        WinHttpCloseHandle(session);
    }
}

static BOOL HttpStatusIsOk(HINTERNET request)
{
    DWORD status = 0;
    DWORD status_size = sizeof(status);

    return WinHttpQueryHeaders(request,
                               WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                               WINHTTP_HEADER_NAME_BY_INDEX,
                               &status,
                               &status_size,
                               WINHTTP_NO_HEADER_INDEX) &&
        status == HTTP_STATUS_OK;
}

static BOOL ReadHttpBody(HINTERNET request, uint8_t **response, DWORD *response_length)
{
    uint8_t *buffer = NULL;
    DWORD total = 0;

    for (;;) {
        DWORD available = 0;
        DWORD request_size;
        DWORD received = 0;
        uint8_t *grown;

        if (!WinHttpQueryDataAvailable(request, &available)) {
            DWORD error = GetLastError();
            SetLastError(error ? error : ERROR_READ_FAULT);
            break;
        }
        if (available == 0) {
            *response = buffer;
            *response_length = total;
            return TRUE;
        }
        request_size = available < HTTP_READ_CHUNK_SIZE ? available : HTTP_READ_CHUNK_SIZE;
        if (total > HTTP_RESPONSE_MAX - request_size) {
            SetLastError(ERROR_BUFFER_OVERFLOW);
            break;
        }
        grown = (uint8_t *)ResizeBuffer(buffer, (size_t)total + request_size);
        if (!grown) {
            SetLastError(ERROR_NOT_ENOUGH_MEMORY);
            break;
        }
        buffer = grown;
        if (!WinHttpReadData(request, buffer + total, request_size, &received) || received == 0) {
            DWORD error = GetLastError();
            SetLastError(error ? error : ERROR_READ_FAULT);
            break;
        }
        total += received;
    }

    if (buffer) {
        HeapFree(GetProcessHeap(), 0, buffer);
    }
    return FALSE;
}

static BOOL HttpPostRaw(
    LS_PORT *ctx, const uint8_t *data, DWORD length, uint8_t **response, DWORD *response_length)
{
    HINTERNET session = NULL;
    HINTERNET connect = NULL;
    HINTERNET request = NULL;
    BOOL success = FALSE;

    *response = NULL;
    *response_length = 0;

    session = WinHttpOpen(L"LabelStationPortMonitor/1.0",
                          WINHTTP_ACCESS_TYPE_NO_PROXY,
                          WINHTTP_NO_PROXY_NAME,
                          WINHTTP_NO_PROXY_BYPASS,
                          0);
    if (!session) {
        SetLastError(ERROR_CONNECTION_UNAVAIL);
        return FALSE;
    }
    WinHttpSetTimeouts(
        session, CONNECT_TIMEOUT_MS, CONNECT_TIMEOUT_MS, SEND_TIMEOUT_MS, RECV_TIMEOUT_MS);

    connect = WinHttpConnect(session, ctx->host, ctx->port, 0);
    if (!connect) {
        SetLastError(ERROR_CONNECTION_UNAVAIL);
        goto done;
    }
    request =
        WinHttpOpenRequest(connect, L"POST", RAW_ENDPOINT_WIDE, NULL, WINHTTP_NO_REFERER, NULL, 0);
    if (!request) {
        goto done;
    }
    if (!WinHttpSendRequest(request,
                            L"Content-Type: application/octet-stream\r\n",
                            (DWORD)-1L,
                            (LPVOID)data,
                            length,
                            length,
                            0) ||
        !WinHttpReceiveResponse(request, NULL)) {
        goto done;
    }
    if (!HttpStatusIsOk(request) || !ReadHttpBody(request, response, response_length)) {
        SetLastError(ERROR_WRITE_FAULT);
        goto done;
    }
    success = TRUE;

done:
    CloseHttpHandles(request, connect, session);
    return success;
}

static BOOL OpenPortCommon(LPWSTR port_name, PHANDLE out_handle)
{
    LS_PORT *ctx;

    if (!port_name || !port_name[0] || wcslen(port_name) >= PORT_NAME_CHARS ||
        wcschr(port_name, L'\\') || wcschr(port_name, L'/') || !out_handle) {
        SetLastError(ERROR_INVALID_PARAMETER);
        return FALSE;
    }
    ctx = (LS_PORT *)HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*ctx));
    if (!ctx) {
        SetLastError(ERROR_NOT_ENOUGH_MEMORY);
        return FALSE;
    }
    InitializeCriticalSection(&ctx->lock);
    ctx->data_event = CreateEventW(NULL, FALSE, FALSE, NULL);
    if (!ctx->data_event) {
        DWORD error = GetLastError();
        DeleteCriticalSection(&ctx->lock);
        HeapFree(GetProcessHeap(), 0, ctx);
        SetLastError(error);
        return FALSE;
    }
    wcsncpy(ctx->name, port_name, PORT_NAME_CHARS - 1);
    ctx->name[PORT_NAME_CHARS - 1] = 0;

    if (!ReadPortConfig(ctx)) {
        CloseHandle(ctx->data_event);
        DeleteCriticalSection(&ctx->lock);
        HeapFree(GetProcessHeap(), 0, ctx);
        return FALSE;
    }
    *out_handle = (HANDLE)ctx;
    return TRUE;
}

static BOOL ReadPortNames(WCHAR **names_out, DWORD *count_out)
{
    HKEY ports_key = NULL;
    WCHAR *names = NULL;
    size_t capacity = 0;
    DWORD count = 0;
    DWORD index = 0;

    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, PORTS_REG_PATH, 0, KEY_READ, &ports_key) ==
        ERROR_SUCCESS) {
        for (;;) {
            WCHAR subkey[PORT_NAME_CHARS];
            DWORD subkey_chars = PORT_NAME_CHARS - 1;
            LONG status =
                RegEnumKeyExW(ports_key, index++, subkey, &subkey_chars, NULL, NULL, NULL, NULL);

            if (status == ERROR_NO_MORE_ITEMS) {
                break;
            }
            if (status != ERROR_SUCCESS) {
                RegCloseKey(ports_key);
                if (names) {
                    HeapFree(GetProcessHeap(), 0, names);
                }
                SetLastError((DWORD)status);
                return FALSE;
            }
            if (count == capacity) {
                size_t new_capacity = capacity ? capacity * 2 : 16;
                WCHAR *grown;

                if (new_capacity > SIZE_MAX / (PORT_NAME_CHARS * sizeof(WCHAR))) {
                    RegCloseKey(ports_key);
                    if (names) {
                        HeapFree(GetProcessHeap(), 0, names);
                    }
                    SetLastError(ERROR_NOT_ENOUGH_MEMORY);
                    return FALSE;
                }
                grown =
                    (WCHAR *)ResizeBuffer(names, new_capacity * PORT_NAME_CHARS * sizeof(WCHAR));
                if (!grown) {
                    RegCloseKey(ports_key);
                    if (names) {
                        HeapFree(GetProcessHeap(), 0, names);
                    }
                    SetLastError(ERROR_NOT_ENOUGH_MEMORY);
                    return FALSE;
                }
                names = grown;
                capacity = new_capacity;
            }
            {
                WCHAR *dst = names + (size_t)count * PORT_NAME_CHARS;
                subkey[subkey_chars] = 0;
                wcsncpy(dst, subkey, PORT_NAME_CHARS - 1);
                dst[PORT_NAME_CHARS - 1] = 0;
                count++;
            }
        }
        RegCloseKey(ports_key);
    }

    *names_out = names;
    *count_out = count;
    return TRUE;
}

static size_t ComputePortsBufferSize(DWORD level, const WCHAR *names, DWORD count)
{
    size_t struct_size = (level == 1) ? sizeof(PORT_INFO_1W) : sizeof(PORT_INFO_2W);
    size_t size = (size_t)count * struct_size;

    for (DWORD i = 0; i < count; i++) {
        const WCHAR *name = names + (size_t)i * PORT_NAME_CHARS;
        size += (wcslen(name) + 1) * sizeof(WCHAR);
        if (level == 2) {
            size += (wcslen(MONITOR_NAME) + 1) * sizeof(WCHAR);
            size += (wcslen(PORT_DESCRIPTION) + 1) * sizeof(WCHAR);
        }
    }
    return size;
}

static WCHAR *PushString(LPBYTE buffer, LPBYTE *bottom, const WCHAR *text)
{
    size_t bytes = (wcslen(text) + 1) * sizeof(WCHAR);
    WCHAR *dst;

    if ((size_t)(*bottom - buffer) < bytes) {
        return NULL;
    }
    *bottom -= bytes;
    dst = (WCHAR *)(*bottom);
    memcpy(dst, text, bytes);
    return dst;
}

static BOOL FillPortInfo1(LPBYTE buffer, DWORD cbBuf, const WCHAR *names, DWORD count)
{
    PORT_INFO_1W *info = (PORT_INFO_1W *)buffer;
    LPBYTE bottom = buffer + cbBuf;

    for (DWORD i = 0; i < count; i++) {
        const WCHAR *name = names + (size_t)i * PORT_NAME_CHARS;
        info[i].pName = PushString(buffer, &bottom, name);
        if (!info[i].pName) {
            return FALSE;
        }
    }
    return TRUE;
}

static BOOL FillPortInfo2(LPBYTE buffer, DWORD cbBuf, const WCHAR *names, DWORD count)
{
    PORT_INFO_2W *info = (PORT_INFO_2W *)buffer;
    LPBYTE bottom = buffer + cbBuf;

    for (DWORD i = 0; i < count; i++) {
        const WCHAR *name = names + (size_t)i * PORT_NAME_CHARS;
        info[i].pPortName = PushString(buffer, &bottom, name);
        info[i].pMonitorName = PushString(buffer, &bottom, MONITOR_NAME);
        info[i].pDescription = PushString(buffer, &bottom, PORT_DESCRIPTION);
        if (!info[i].pPortName || !info[i].pMonitorName || !info[i].pDescription) {
            return FALSE;
        }
        info[i].fPortType = PORT_TYPE_WRITE | PORT_TYPE_READ | PORT_TYPE_NET_ATTACHED;
        info[i].Reserved = 0;
    }
    return TRUE;
}

static BOOL WINAPI PMEnumPorts(HANDLE hMonitor,
                               LPWSTR pName,
                               DWORD Level,
                               LPBYTE pPorts,
                               DWORD cbBuf,
                               LPDWORD pcbNeeded,
                               LPDWORD pcReturned)
{
    WCHAR *names = NULL;
    DWORD count = 0;
    size_t needed;

    (void)hMonitor;
    (void)pName;
    if (!pcbNeeded || !pcReturned) {
        SetLastError(ERROR_INVALID_PARAMETER);
        return FALSE;
    }
    *pcbNeeded = 0;
    *pcReturned = 0;
    if (Level != 1 && Level != 2) {
        SetLastError(ERROR_INVALID_LEVEL);
        return FALSE;
    }
    if (!ReadPortNames(&names, &count)) {
        return FALSE;
    }

    needed = ComputePortsBufferSize(Level, names, count);
    if (needed > (size_t)MAXDWORD) {
        HeapFree(GetProcessHeap(), 0, names);
        SetLastError(ERROR_BUFFER_OVERFLOW);
        return FALSE;
    }
    *pcbNeeded = (DWORD)needed;
    if ((size_t)cbBuf < needed || (needed > 0 && !pPorts)) {
        HeapFree(GetProcessHeap(), 0, names);
        SetLastError(ERROR_INSUFFICIENT_BUFFER);
        return FALSE;
    }
    if (needed > 0) {
        BOOL filled;
        if (Level == 1) {
            filled = FillPortInfo1(pPorts, cbBuf, names, count);
        } else {
            filled = FillPortInfo2(pPorts, cbBuf, names, count);
        }
        if (!filled) {
            HeapFree(GetProcessHeap(), 0, names);
            SetLastError(ERROR_INSUFFICIENT_BUFFER);
            return FALSE;
        }
    }
    HeapFree(GetProcessHeap(), 0, names);
    *pcReturned = count;
    return TRUE;
}

static BOOL WINAPI PMOpenPort(HANDLE hMonitor, LPWSTR pName, PHANDLE pHandle)
{
    (void)hMonitor;
    return OpenPortCommon(pName, pHandle);
}

static BOOL WINAPI PMOpenPortEx(HANDLE hMonitor,
                                HANDLE hMonitorPort,
                                LPWSTR pPortName,
                                LPWSTR pPrinterName,
                                PHANDLE pHandle,
                                PMONITOR2 pMonitor2)
{
    (void)hMonitor;
    (void)hMonitorPort;
    (void)pPrinterName;
    (void)pMonitor2;
    return OpenPortCommon(pPortName, pHandle);
}

static BOOL EndPrintJobOnPrinter(LPWSTR printer_name, DWORD job_id)
{
    PRINTER_DEFAULTSW defaults;
    HANDLE token = NULL;
    HANDLE printer = NULL;
    BOOL ok = FALSE;
    DWORD step_error = ERROR_SUCCESS;

    if (!printer_name || !printer_name[0] || job_id == 0) {
        SetLastError(ERROR_INVALID_PARAMETER);
        return FALSE;
    }
    defaults.pDatatype = NULL;
    defaults.pDevMode = NULL;
    defaults.DesiredAccess = PRINTER_ALL_ACCESS;

    token = RevertToPrinterSelf();
    if (!token || token == INVALID_HANDLE_VALUE) {
        SetLastError(ERROR_ACCESS_DENIED);
        return FALSE;
    }
    if (!OpenPrinterW(printer_name, &printer, &defaults)) {
        step_error = GetLastError();
    } else {
        if (!SetJobW(printer, job_id, 0, NULL, JOB_CONTROL_SENT_TO_PRINTER)) {
            step_error = GetLastError();
            ok = FALSE;
        } else {
            ok = TRUE;
        }
        ClosePrinter(printer);
    }
    if (!ImpersonatePrinterClient(token)) {
        DWORD imp_error = GetLastError();
        if (step_error == ERROR_SUCCESS) {
            step_error = imp_error;
        }
        ok = FALSE;
    }
    if (step_error != ERROR_SUCCESS) {
        SetLastError(step_error);
    }
    return ok;
}

static BOOL WINAPI
PMStartDocPort(HANDLE hPort, LPWSTR pPrinterName, DWORD JobId, DWORD Level, LPBYTE pDocInfo)
{
    LS_PORT *ctx = (LS_PORT *)hPort;

    (void)Level;
    (void)pDocInfo;
    if (!ctx) {
        SetLastError(ERROR_INVALID_HANDLE);
        return FALSE;
    }
    EnterCriticalSection(&ctx->lock);
    ctx->job_id = JobId;
    ctx->printer_name[0] = 0;
    if (pPrinterName) {
        wcsncpy(ctx->printer_name, pPrinterName, PORT_NAME_CHARS - 1);
        ctx->printer_name[PORT_NAME_CHARS - 1] = 0;
    }
    ClearResponseLocked(ctx);
    ctx->have_last_status = FALSE;
    ctx->data_since_status = FALSE;
    memset(ctx->last_status, 0, sizeof(ctx->last_status));
    LeaveCriticalSection(&ctx->lock);
    return TRUE;
}

static BOOL WINAPI PMWritePort(HANDLE hPort, LPBYTE pBuffer, DWORD cbBuf, LPDWORD pcbWritten)
{
    LS_PORT *ctx = (LS_PORT *)hPort;
    DWORD offset = 0;

    if (pcbWritten) {
        *pcbWritten = 0;
    }
    if (!ctx || !pcbWritten || (cbBuf > 0 && !pBuffer)) {
        SetLastError(ERROR_INVALID_PARAMETER);
        return FALSE;
    }

    EnterCriticalSection(&ctx->lock);
    while (offset < cbBuf) {
        DWORD chunk = cbBuf - offset;
        uint8_t *response = NULL;
        DWORD response_length = 0;

        if (chunk > RAW_HTTP_CHUNK_SIZE) {
            chunk = RAW_HTTP_CHUNK_SIZE;
        }
        if (!HttpPostRaw(ctx, pBuffer + offset, chunk, &response, &response_length)) {
            *pcbWritten = offset;
            ClearResponseLocked(ctx);
            LeaveCriticalSection(&ctx->lock);
            return FALSE;
        }
        if (!IsStatusControlCommand(pBuffer + offset, chunk)) {
            ctx->data_since_status = TRUE;
        }
        offset += chunk;
        if (!AppendResponseLocked(ctx, response, response_length)) {
            if (response) {
                HeapFree(GetProcessHeap(), 0, response);
            }
            *pcbWritten = offset;
            ClearResponseLocked(ctx);
            LeaveCriticalSection(&ctx->lock);
            return FALSE;
        }
        if (response) {
            HeapFree(GetProcessHeap(), 0, response);
        }
    }
    *pcbWritten = offset;
    LeaveCriticalSection(&ctx->lock);
    return TRUE;
}

static BOOL WINAPI PMReadPort(HANDLE hPort, LPBYTE pBuffer, DWORD cbBuffer, LPDWORD pcbRead)
{
    LS_PORT *ctx = (LS_PORT *)hPort;
    DWORD wait_result;

    if (pcbRead) {
        *pcbRead = 0;
    }
    if (!ctx || !pcbRead || (cbBuffer > 0 && !pBuffer)) {
        SetLastError(ERROR_INVALID_PARAMETER);
        return FALSE;
    }

    EnterCriticalSection(&ctx->lock);
    if (ctx->response && ctx->response_pos < ctx->response_len) {
        DWORD available = ctx->response_len - ctx->response_pos;
        DWORD count = available < cbBuffer ? available : cbBuffer;

        memcpy(pBuffer, ctx->response + ctx->response_pos, count);
        ctx->response_pos += count;
        *pcbRead = count;
        if (ctx->response_pos >= ctx->response_len) {
            ResetEvent(ctx->data_event);
        }
        LeaveCriticalSection(&ctx->lock);
        return TRUE;
    }

    if (ctx->job_id != 0) {
        static const uint8_t status_cmd[] = {0x1b, 0x69, 0x53};
        uint8_t *probe_response = NULL;
        DWORD probe_length = 0;

        if (HttpPostRaw(ctx, status_cmd, sizeof(status_cmd), &probe_response, &probe_length)) {
            if (probe_length > 0 && probe_response) {
                BOOL have_non_normal = FALSE;
                BOOL have_phase_done = FALSE;
                BOOL have_error = FALSE;
                DWORD i;

                for (i = 0; i + 32 <= probe_length; i++) {
                    if (probe_response[i] == 0x80 && probe_response[i + 1] == 0x20 &&
                        probe_response[i + 2] == 0x42) {
                        uint8_t status_type = probe_response[i + 18];
                        uint8_t phase_type = probe_response[i + 19];
                        uint16_t error = (uint16_t)probe_response[i + 8] |
                            ((uint16_t)probe_response[i + 9] << 8);

                        if (status_type != 0) {
                            have_non_normal = TRUE;
                        }
                        if (status_type == 6 && phase_type == 0) {
                            have_phase_done = TRUE;
                        }
                        if (error != 0) {
                            have_error = TRUE;
                        }
                        i += 31;
                    }
                }

                if (AppendResponseLocked(ctx, probe_response, probe_length)) {
                    if (ctx->data_since_status) {
                        if (!have_non_normal && !have_error && ctx->have_last_status) {
                            uint8_t synthetic[32];

                            memcpy(synthetic, ctx->last_status, sizeof(synthetic));
                            synthetic[8] = 0;
                            synthetic[9] = 0;
                            synthetic[18] = 6;
                            synthetic[19] = 0;
                            synthetic[20] = 0;
                            synthetic[21] = 0;
                            AppendResponseLocked(ctx, synthetic, sizeof(synthetic));
                            ctx->data_since_status = FALSE;
                        } else if (have_phase_done || have_error) {
                            ctx->data_since_status = FALSE;
                        }
                    }
                    if (ctx->response_pos < ctx->response_len) {
                        DWORD available = ctx->response_len - ctx->response_pos;
                        DWORD count = available < cbBuffer ? available : cbBuffer;

                        memcpy(pBuffer, ctx->response + ctx->response_pos, count);
                        ctx->response_pos += count;
                        *pcbRead = count;
                        if (ctx->response_pos >= ctx->response_len) {
                            ResetEvent(ctx->data_event);
                        }
                        if (probe_response) {
                            HeapFree(GetProcessHeap(), 0, probe_response);
                        }
                        LeaveCriticalSection(&ctx->lock);
                        return TRUE;
                    }
                }
            }
        }
        if (probe_response) {
            HeapFree(GetProcessHeap(), 0, probe_response);
        }
    }
    LeaveCriticalSection(&ctx->lock);

    wait_result = WaitForSingleObject(ctx->data_event, EMPTY_READ_WAIT_MS);
    if (wait_result == WAIT_FAILED) {
        return FALSE;
    }
    if (wait_result == WAIT_TIMEOUT) {
        return TRUE;
    }

    EnterCriticalSection(&ctx->lock);
    if (ctx->response && ctx->response_pos < ctx->response_len) {
        DWORD available = ctx->response_len - ctx->response_pos;
        DWORD count = available < cbBuffer ? available : cbBuffer;

        memcpy(pBuffer, ctx->response + ctx->response_pos, count);
        ctx->response_pos += count;
        *pcbRead = count;
        if (ctx->response_pos >= ctx->response_len) {
            ResetEvent(ctx->data_event);
        }
        LeaveCriticalSection(&ctx->lock);
        return TRUE;
    }
    LeaveCriticalSection(&ctx->lock);
    return TRUE;
}

static BOOL WINAPI PMEndDocPort(HANDLE hPort)
{
    LS_PORT *ctx = (LS_PORT *)hPort;
    WCHAR printer_name[PORT_NAME_CHARS];
    DWORD job_id;

    if (!ctx) {
        SetLastError(ERROR_INVALID_HANDLE);
        return FALSE;
    }
    EnterCriticalSection(&ctx->lock);
    wcsncpy(printer_name, ctx->printer_name, PORT_NAME_CHARS - 1);
    printer_name[PORT_NAME_CHARS - 1] = 0;
    job_id = ctx->job_id;
    ctx->printer_name[0] = 0;
    ctx->job_id = 0;
    ctx->data_since_status = FALSE;
    LeaveCriticalSection(&ctx->lock);
    return EndPrintJobOnPrinter(printer_name, job_id);
}

static BOOL WINAPI PMClosePort(HANDLE hPort)
{
    LS_PORT *ctx = (LS_PORT *)hPort;

    if (!ctx) {
        return TRUE;
    }
    EnterCriticalSection(&ctx->lock);
    ClearResponseLocked(ctx);
    LeaveCriticalSection(&ctx->lock);
    CloseHandle(ctx->data_event);
    DeleteCriticalSection(&ctx->lock);
    HeapFree(GetProcessHeap(), 0, ctx);
    return TRUE;
}

static BOOL WINAPI PMAddPort(HANDLE hMonitor, LPWSTR pName, HWND hWnd, LPWSTR pMonitorName)
{
    (void)hMonitor;
    (void)pName;
    (void)hWnd;
    (void)pMonitorName;
    SetLastError(ERROR_NOT_SUPPORTED);
    return FALSE;
}

static BOOL WINAPI PMConfigurePort(HANDLE hMonitor, LPWSTR pName, HWND hWnd, LPWSTR pPortName)
{
    (void)hMonitor;
    (void)pName;
    (void)hWnd;
    (void)pPortName;
    return TRUE;
}

WINADVAPI LONG WINAPI RegDeleteTreeW(HKEY hKey, LPCWSTR lpszSubKey);

static BOOL WINAPI PMDeletePort(HANDLE hMonitor, LPWSTR pName, HWND hWnd, LPWSTR pPortName)
{
    WCHAR path[1024];
    LONG status;

    (void)hMonitor;
    (void)pName;
    (void)hWnd;
    if (!pPortName || !BuildPortRegPath(pPortName, path, sizeof(path) / sizeof(path[0]))) {
        SetLastError(ERROR_INVALID_PARAMETER);
        return FALSE;
    }
    status = RegDeleteTreeW(HKEY_LOCAL_MACHINE, path);
    if (status != ERROR_SUCCESS) {
        SetLastError((DWORD)status);
        return FALSE;
    }
    return TRUE;
}

static BOOL WINAPI PMGetPrinterDataFromPort(HANDLE hPort,
                                            DWORD ControlID,
                                            LPWSTR pValueName,
                                            LPWSTR lpInBuffer,
                                            DWORD cbInBuffer,
                                            LPWSTR lpOutBuffer,
                                            DWORD cbOutBuffer,
                                            LPDWORD lpcbReturned)
{
    (void)hPort;
    (void)ControlID;
    (void)pValueName;
    (void)lpInBuffer;
    (void)cbInBuffer;
    (void)lpOutBuffer;
    (void)cbOutBuffer;
    (void)lpcbReturned;
    SetLastError(ERROR_NOT_SUPPORTED);
    return FALSE;
}

static BOOL WINAPI PMSetPortTimeOuts(HANDLE hPort, LPCOMMTIMEOUTS lpCTO, DWORD reserved)
{
    (void)hPort;
    (void)lpCTO;
    (void)reserved;
    return TRUE;
}

static BOOL WINAPI PMXcvOpenPort(HANDLE hMonitor,
                                 LPCWSTR pszObject,
                                 ACCESS_MASK GrantedAccess,
                                 PHANDLE phXcv)
{
    (void)hMonitor;
    (void)pszObject;
    (void)GrantedAccess;
    (void)phXcv;
    SetLastError(ERROR_NOT_SUPPORTED);
    return FALSE;
}

static DWORD WINAPI PMXcvDataPort(HANDLE hXcv,
                                  LPCWSTR pszDataName,
                                  PBYTE pInputData,
                                  DWORD cbInputData,
                                  PBYTE pOutputData,
                                  DWORD cbOutputData,
                                  PDWORD pcbOutputNeeded)
{
    (void)hXcv;
    (void)pszDataName;
    (void)pInputData;
    (void)cbInputData;
    (void)pOutputData;
    (void)cbOutputData;
    (void)pcbOutputNeeded;
    return ERROR_NOT_SUPPORTED;
}

static BOOL WINAPI PMXcvClosePort(HANDLE hXcv)
{
    (void)hXcv;
    return TRUE;
}

static VOID WINAPI PMShutdown(HANDLE hMonitor)
{
    (void)hMonitor;
}

LPMONITOR2 WINAPI InitializePrintMonitor2(PMONITORINIT pMonitorInit, PHANDLE phMonitor)
{
    (void)pMonitorInit;
    ZeroMemory(&g_monitor2, sizeof(g_monitor2));
    g_monitor2.monitor.cbSize = sizeof(g_monitor2);
    g_monitor2.monitor.pfnEnumPorts = PMEnumPorts;
    g_monitor2.monitor.pfnOpenPort = PMOpenPort;
    g_monitor2.monitor.pfnOpenPortEx = PMOpenPortEx;
    g_monitor2.monitor.pfnStartDocPort = PMStartDocPort;
    g_monitor2.monitor.pfnWritePort = PMWritePort;
    g_monitor2.monitor.pfnReadPort = PMReadPort;
    g_monitor2.monitor.pfnEndDocPort = PMEndDocPort;
    g_monitor2.monitor.pfnClosePort = PMClosePort;
    g_monitor2.monitor.pfnAddPort = PMAddPort;
    g_monitor2.monitor.pfnAddPortEx = NULL;
    g_monitor2.monitor.pfnConfigurePort = PMConfigurePort;
    g_monitor2.monitor.pfnDeletePort = PMDeletePort;
    g_monitor2.monitor.pfnGetPrinterDataFromPort = PMGetPrinterDataFromPort;
    g_monitor2.monitor.pfnSetPortTimeOuts = PMSetPortTimeOuts;
    g_monitor2.monitor.pfnXcvOpenPort = PMXcvOpenPort;
    g_monitor2.monitor.pfnXcvDataPort = PMXcvDataPort;
    g_monitor2.monitor.pfnXcvClosePort = PMXcvClosePort;
    g_monitor2.monitor.pfnShutdown = PMShutdown;

    if (phMonitor) {
        *phMonitor = (HANDLE)&g_monitor2.monitor;
    }
    return &g_monitor2.monitor;
}

PMONITORUI WINAPI InitializePrintMonitorUI(VOID)
{
    return NULL;
}

BOOL WINAPI DllMain(HINSTANCE instance, DWORD reason, LPVOID reserved)
{
    (void)reserved;
    if (reason == DLL_PROCESS_ATTACH) {
        DisableThreadLibraryCalls(instance);
    }
    return TRUE;
}
