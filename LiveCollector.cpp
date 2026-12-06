#define WIN32_LEAN_AND_MEAN
#define _WIN32_WINNT 0x0A00
#include <windows.h>
#include <evntrace.h>
#include <evntcons.h>
#include <sddl.h>
#include <shlobj.h>
#include <taskschd.h>
#include <wrl/client.h>
#include <cwchar>
#include "LiveProtocol.h"
#include "QuotaTracker.h"

namespace {
using Microsoft::WRL::ComPtr;
const GUID tcp_provider = {0x9a280ac0, 0xc8e0, 0x11d1, {0x84, 0xe2, 0x00, 0xc0, 0x4f, 0xb9, 0x98, 0xa2}};
const GUID udp_provider = {0xbf3a50c5, 0xa9c9, 0x4988, {0xa0, 0x05, 0x2d, 0xf0, 0xb7, 0xc8, 0x0f, 0x80}};
const CLSID scheduler_id = {0x0f87369f, 0xa4e5, 0x4cfc, {0xbd, 0x3e, 0x73, 0xe6, 0x15, 0x45, 0x72, 0xdd}};

struct TraceProperties {
    EVENT_TRACE_PROPERTIES properties;
    wchar_t name[64];
};

SRWLOCK counters_lock = SRWLOCK_INIT;
LiveProcess counters[live_slots];

struct AutomationString {
    explicit AutomationString(const wchar_t *text) : value(SysAllocString(text)) {}
    ~AutomationString() { SysFreeString(value); }
    operator BSTR() const { return value; }
    BSTR value;
};

bool address_is_loopback(const BYTE *address, bool ipv6)
{
    static const BYTE v6_loopback[16] = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1};
    static const BYTE v4_mapped_prefix[12] = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 255, 255};
    if (!ipv6)
        return address[0] == 127;
    return memcmp(address, v6_loopback, sizeof(v6_loopback)) == 0 ||
           (memcmp(address, v4_mapped_prefix, sizeof(v4_mapped_prefix)) == 0 && address[12] == 127);
}

void WINAPI packet_event(EVENT_RECORD *event)
{
    if (!IsEqualGUID(event->EventHeader.ProviderId, tcp_provider) &&
        !IsEqualGUID(event->EventHeader.ProviderId, udp_provider))
        return;
    const UCHAR opcode = event->EventHeader.EventDescriptor.Opcode;
    const bool sending = opcode == 10 || opcode == 26;
    if (!sending && opcode != 11 && opcode != 27)
        return;
    const bool ipv6 = opcode >= 26;
    const auto address_size = ipv6 ? 16 : 4;
    if (!event->UserData || event->EventHeader.EventDescriptor.Version < 2 ||
        event->UserDataLength < 8 + 2 * address_size)
        return;
    const auto *data = static_cast<const BYTE *>(event->UserData);
    DWORD pid, bytes;
    memcpy(&pid, data, sizeof(pid));
    memcpy(&bytes, data + 4, sizeof(bytes));
    if (!pid || !bytes || address_is_loopback(data + 8, ipv6) ||
        address_is_loopback(data + 8 + address_size, ipv6))
        return;

    AcquireSRWLockExclusive(&counters_lock);
    const DWORD start = (pid ^ (pid >> 8)) % live_slots;
    for (DWORD offset = 0; offset < live_slots; ++offset) {
        auto &entry = counters[(start + offset) % live_slots];
        if (entry.pid && entry.pid != pid)
            continue;
        entry.pid = pid;
        (sending ? entry.sent : entry.received) += bytes;
        break;
    }
    ReleaseSRWLockExclusive(&counters_lock);
}

DWORD WINAPI receive_trace(void *parameter)
{
    TRACEHANDLE reader;
    memcpy(&reader, parameter, sizeof(reader));
    return ProcessTrace(&reader, 1, nullptr, nullptr);
}

void publish(LiveFrame *frame, LiveState state, DWORD error = 0, DWORD sample_ms = 0,
             DWORD session_id = 0)
{
    InterlockedIncrement(&frame->sequence);
    frame->version = live_protocol;
    frame->state = state;
    frame->error = error;
    frame->sample_ms = sample_ms;
    frame->count = 0;
    frame->published = GetTickCount64();
    if (state == LiveState::running) {
        AcquireSRWLockExclusive(&counters_lock);
        for (const auto &entry : counters) {
            DWORD owner_session;
            if (entry.pid && ProcessIdToSessionId(entry.pid, &owner_session) &&
                owner_session == session_id)
                frame->processes[frame->count++] = entry;
        }
        ZeroMemory(counters, sizeof(counters));
        ReleaseSRWLockExclusive(&counters_lock);
    }
    InterlockedIncrement(&frame->sequence);
}

void trace_properties(TraceProperties &trace, DWORD session_id)
{
    trace = {};
    trace.properties.Wnode.BufferSize = sizeof(trace);
    trace.properties.Wnode.Flags = WNODE_FLAG_TRACED_GUID;
    trace.properties.Wnode.ClientContext = 1;
    trace.properties.Wnode.Guid = {0xdf2c6545 ^ session_id, 0x424e, 0x4aed,
                                   {0x91, 0x79, 0x32, 0x91, 0xda, 0x65, 0xd1, 0x4b}};
    trace.properties.LoggerNameOffset = offsetof(TraceProperties, name);
    trace.properties.LogFileMode = EVENT_TRACE_REAL_TIME_MODE | EVENT_TRACE_SYSTEM_LOGGER_MODE;
    trace.properties.EnableFlags = EVENT_TRACE_FLAG_NETWORK_TCPIP | EVENT_TRACE_FLAG_NO_SYSCONFIG;
    trace.properties.BufferSize = 32;
    trace.properties.MinimumBuffers = 4;
    trace.properties.MaximumBuffers = 24;
    trace.properties.FlushTimer = 1;
}

DWORD sample_network(HANDLE demand, LiveFrame *frame, DWORD session_id, QuotaTracker &limits)
{
    wchar_t logger[64];
    swprintf(logger, ARRAYSIZE(logger), L"NetMeter-Live-v2-%lu", session_id);
    TraceProperties trace;
    trace_properties(trace, session_id);
    TRACEHANDLE controller;
    ULONG error = StartTraceW(&controller, logger, &trace.properties);
    if (error == ERROR_ALREADY_EXISTS) {
        // Reclaim this collector's own per-session logger after an interrupted exit.
        trace_properties(trace, session_id);
        ControlTraceW(0, logger, &trace.properties, EVENT_TRACE_CONTROL_STOP);
        trace_properties(trace, session_id);
        error = StartTraceW(&controller, logger, &trace.properties);
    }
    if (error != ERROR_SUCCESS)
        return error;

    ZeroMemory(counters, sizeof(counters));
    EVENT_TRACE_LOGFILEW log{};
    log.LoggerName = logger;
    log.ProcessTraceMode = PROCESS_TRACE_MODE_REAL_TIME | PROCESS_TRACE_MODE_EVENT_RECORD;
    log.EventRecordCallback = packet_event;
    TRACEHANDLE reader = OpenTraceW(&log);
    HANDLE thread = nullptr;
    if (reader == INVALID_PROCESSTRACE_HANDLE) {
        error = GetLastError();
    } else {
        thread = CreateThread(nullptr, 0, receive_trace, &reader, 0, nullptr);
        if (!thread)
            error = GetLastError();
    }
    if (thread) {
        HANDLE signals[] = {thread, demand};
        auto last_sample = GetTickCount64(), last_request = last_sample;
        publish(frame, LiveState::starting);
        while (limits.running() || GetTickCount64() - last_request < 3400) {
            const auto now = GetTickCount64();
            const auto elapsed = now - last_sample;
            if (elapsed >= 1000) {
                publish(frame, LiveState::running, 0, static_cast<DWORD>(elapsed), session_id);
                limits.sync();
                limits.sample(*frame);
                last_sample = now;
            }
            const auto remaining = last_sample + 1000 - GetTickCount64();
            const auto delay = remaining <= 1000 ? static_cast<DWORD>(remaining) : 0;
            DWORD signalled = WaitForMultipleObjects(ARRAYSIZE(signals), signals, FALSE, delay);
            if (signalled == WAIT_OBJECT_0 + 1) {
                last_request = GetTickCount64();
            } else if (signalled != WAIT_TIMEOUT) {
                error = ERROR_CANCELLED;
                break;
            }
        }
    }
    trace_properties(trace, session_id);
    ControlTraceW(controller, nullptr, &trace.properties, EVENT_TRACE_CONTROL_STOP);
    if (reader != INVALID_PROCESSTRACE_HANDLE)
        CloseTrace(reader);
    if (thread) {
        WaitForSingleObject(thread, INFINITE);
        CloseHandle(thread);
    }
    return error;
}

PWSTR current_user_sid()
{
    HANDLE token;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token))
        return nullptr;
    alignas(TOKEN_USER) BYTE user[sizeof(TOKEN_USER) + SECURITY_MAX_SID_SIZE];
    DWORD size;
    PWSTR sid = nullptr;
    if (GetTokenInformation(token, TokenUser, user, sizeof(user), &size))
        ConvertSidToStringSidW(reinterpret_cast<TOKEN_USER *>(user)->User.Sid, &sid);
    CloseHandle(token);
    return sid;
}

HANDLE create_object(bool event, const wchar_t *sid)
{
    wchar_t sddl[300];
    swprintf(sddl, ARRAYSIZE(sddl), event
        ? L"D:P(A;;GA;;;SY)(A;;GA;;;BA)(A;;0x0002;;;%ls)S:(ML;;NW;;;ME)"
        : L"D:P(A;;GA;;;SY)(A;;GA;;;BA)(A;;0x0004;;;%ls)S:(ML;;NW;;;HI)", sid);
    PSECURITY_DESCRIPTOR descriptor;
    if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(sddl, SDDL_REVISION_1, &descriptor, nullptr))
        return nullptr;
    SECURITY_ATTRIBUTES attributes{sizeof(attributes), descriptor, FALSE};
    HANDLE object = event ? CreateEventW(&attributes, FALSE, FALSE, demand_name) :
        CreateFileMappingW(INVALID_HANDLE_VALUE, &attributes, PAGE_READWRITE, 0, sizeof(LiveFrame), mapping_name);
    const DWORD error = GetLastError();
    LocalFree(descriptor);
    if (object && error == ERROR_ALREADY_EXISTS) {
        CloseHandle(object);
        return nullptr;
    }
    return object;
}

int collect(const wchar_t *sid)
{
    DWORD session_id;
    if (!ProcessIdToSessionId(GetCurrentProcessId(), &session_id))
        return 1;
    HANDLE mapping = create_object(false, sid);
    if (!mapping)
        return 1;
    auto *frame = static_cast<LiveFrame *>(MapViewOfFile(mapping, FILE_MAP_WRITE, 0, 0, sizeof(LiveFrame)));
    HANDLE demand = frame ? create_object(true, sid) : nullptr;
    if (demand) {
        QuotaTracker limits(sid);
        publish(frame, LiveState::idle);
        for (;;) {
            limits.sync();
            auto signal = limits.running() ? WAIT_OBJECT_0 : WaitForSingleObject(demand, 1500);
            if (signal == WAIT_TIMEOUT) {
                publish(frame, LiveState::idle);
                continue;
            }
            if (signal != WAIT_OBJECT_0)
                break;
            const auto error = sample_network(demand, frame, session_id, limits);
            publish(frame, error ? LiveState::failed : LiveState::idle, error);
            if (error)
                Sleep(5000);
        }
        CloseHandle(demand);
    }
    if (frame)
        UnmapViewOfFile(frame);
    CloseHandle(mapping);
    return 1;
}

HRESULT register_task(const wchar_t *destination, const wchar_t *directory, const wchar_t *sid)
{
    ComPtr<ITaskService> service;
    HRESULT result = CoCreateInstance(scheduler_id, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&service));
    VARIANT empty{};
    if (FAILED(result) || FAILED(result = service->Connect(empty, empty, empty, empty)))
        return result;
    ComPtr<ITaskFolder> folder;
    ComPtr<ITaskDefinition> task;
    if (FAILED(result = service->GetFolder(AutomationString(L"\\"), &folder)) ||
        FAILED(result = service->NewTask(0, &task)))
        return result;
    AutomationString user_name(sid);
    ComPtr<IPrincipal> principal;
    ComPtr<ITaskSettings> settings;
    ComPtr<ITriggerCollection> triggers;
    ComPtr<ITrigger> trigger;
    ComPtr<ILogonTrigger> logon;
    ComPtr<IActionCollection> actions;
    ComPtr<IAction> action;
    ComPtr<IExecAction> exec;
    if (FAILED(result = task->get_Principal(&principal)) ||
        FAILED(result = principal->put_UserId(user_name)) ||
        FAILED(result = principal->put_LogonType(TASK_LOGON_INTERACTIVE_TOKEN)) ||
        FAILED(result = principal->put_RunLevel(TASK_RUNLEVEL_HIGHEST)) ||
        FAILED(result = task->get_Settings(&settings)) ||
        FAILED(result = settings->put_DisallowStartIfOnBatteries(VARIANT_FALSE)) ||
        FAILED(result = settings->put_StopIfGoingOnBatteries(VARIANT_FALSE)) ||
        FAILED(result = settings->put_ExecutionTimeLimit(AutomationString(L"PT0S"))) ||
        FAILED(result = settings->put_MultipleInstances(TASK_INSTANCES_IGNORE_NEW)) ||
        FAILED(result = task->get_Triggers(&triggers)) ||
        FAILED(result = triggers->Create(TASK_TRIGGER_LOGON, &trigger)) ||
        FAILED(result = trigger.As(&logon)) ||
        FAILED(result = logon->put_UserId(user_name)) ||
        FAILED(result = task->get_Actions(&actions)) ||
        FAILED(result = actions->Create(TASK_ACTION_EXEC, &action)) ||
        FAILED(result = action.As(&exec)) ||
        FAILED(result = exec->put_Path(AutomationString(destination))) ||
        FAILED(result = exec->put_Arguments(AutomationString(L"--collect"))) ||
        FAILED(result = exec->put_WorkingDirectory(AutomationString(directory))))
        return result;
    wchar_t name[180];
    swprintf(name, ARRAYSIZE(name), L"NetMeter Live Network Collector (%ls)", sid);
    VARIANT user{};
    user.vt = VT_BSTR;
    user.bstrVal = user_name.value;
    ComPtr<IRegisteredTask> registered;
    result = folder->RegisterTaskDefinition(AutomationString(name), task.Get(), TASK_CREATE_OR_UPDATE,
                    user, empty, TASK_LOGON_INTERACTIVE_TOKEN, empty, &registered);
    if (FAILED(result))
        return result;
    registered->Stop(0);
    for (int attempt = 0; attempt < 20; ++attempt) {
        TASK_STATE state{};
        if (FAILED(registered->get_State(&state)) || (state != TASK_STATE_RUNNING && state != TASK_STATE_QUEUED))
            break;
        Sleep(100);
    }
    ComPtr<IRunningTask> running;
    return registered->Run(empty, &running);
}

HRESULT install(const wchar_t *sid)
{
    PWSTR program_files;
    HRESULT result = SHGetKnownFolderPath(FOLDERID_ProgramFilesX64, 0, nullptr, &program_files);
    if (FAILED(result))
        return result;
    wchar_t directory[MAX_PATH], target[MAX_PATH], source[MAX_PATH];
    const int directory_length = swprintf(directory, ARRAYSIZE(directory), L"%ls\\NetMeter", program_files);
    CoTaskMemFree(program_files);
    if (directory_length <= 0 ||
        swprintf(target, ARRAYSIZE(target), L"%ls\\%ls", directory, collector_installed) <= 0)
        return HRESULT_FROM_WIN32(ERROR_BAD_PATHNAME);
    const DWORD source_length = GetModuleFileNameW(nullptr, source, ARRAYSIZE(source));
    if (!source_length || source_length >= ARRAYSIZE(source))
        return HRESULT_FROM_WIN32(ERROR_BAD_PATHNAME);
    if (!CreateDirectoryW(directory, nullptr) && GetLastError() != ERROR_ALREADY_EXISTS)
        return HRESULT_FROM_WIN32(GetLastError());
    const auto attributes = GetFileAttributesW(directory);
    if (attributes == INVALID_FILE_ATTRIBUTES || !(attributes & FILE_ATTRIBUTE_DIRECTORY) ||
        (attributes & FILE_ATTRIBUTE_REPARSE_POINT))
        return HRESULT_FROM_WIN32(ERROR_BAD_PATHNAME);
    if (_wcsicmp(target, source) != 0 && !CopyFileW(source, target, FALSE)) {
        const auto error = GetLastError();
        if ((error != ERROR_SHARING_VIOLATION && error != ERROR_ACCESS_DENIED) ||
            GetFileAttributesW(target) == INVALID_FILE_ATTRIBUTES)
            return HRESULT_FROM_WIN32(error);
    }
    return register_task(target, directory, sid);
}
} // namespace

int WINAPI wWinMain(HINSTANCE, HINSTANCE, PWSTR arguments, int)
{
    auto *sid = current_user_sid();
    if (!sid)
        return 1;
    int exit_code = 1;
    if (lstrcmpW(arguments, L"--collect") == 0) {
        exit_code = collect(sid);
    } else if (lstrcmpW(arguments, L"--install") == 0) {
        HRESULT result = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        if (SUCCEEDED(result)) {
            result = install(sid);
            CoUninitialize();
        }
        exit_code = static_cast<int>(result);
    }
    LocalFree(sid);
    return exit_code;
}
