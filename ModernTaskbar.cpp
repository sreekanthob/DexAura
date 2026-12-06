#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <bcrypt.h>
#include <objbase.h>
#include <wrl/client.h>
#include <array>
#include <condition_variable>
#include <cstring>
#include <mutex>
#include <new>
#include <string>
#include "ModernTaskbar.h"
#include "TaskbarSettings.h"

namespace {
using Microsoft::WRL::ComPtr;

// ABI of the signed ExplorerTAP 2026.4 taskbar service. See ExplorerTAP.SOURCE.md.
constexpr GUID appearance_id{0x5bcf9150, 0xc28a, 0x4ef2, {0x91, 0x3c, 0x4c, 0x3e, 0xa2, 0xf5, 0xea, 0xd0}};
enum class Brush : int { acrylic, solid };
struct AppearanceService : IUnknown {
    virtual HRESULT STDMETHODCALLTYPE SetAppearance(HWND, Brush, UINT) = 0;
    virtual HRESULT STDMETHODCALLTYPE SetBlur(HWND, UINT, float) = 0;
    virtual HRESULT STDMETHODCALLTYPE RestoreAppearance(HWND) = 0;
    virtual HRESULT STDMETHODCALLTYPE SetBorderVisibility(HWND, BOOL) = 0;
    virtual HRESULT STDMETHODCALLTYPE RestoreAll() = 0;
    virtual HRESULT STDMETHODCALLTYPE RestoreWhenProcessExits(DWORD) = 0;
};
using ConnectAppearance = HRESULT (*)(HWND, REFIID, void **);

const std::wstring &component_path()
{
    static const auto path = [] {
        wchar_t exe[4096]{};
        const auto size = GetModuleFileNameW(nullptr, exe, ARRAYSIZE(exe));
        if (!size || size == ARRAYSIZE(exe))
            return std::wstring{};
        const auto last = wcsrchr(exe, L'\\');
        return last ? std::wstring(exe, last + 1) + L"ExplorerTAP-2026.4.dll" : std::wstring{};
    }();
    return path;
}

bool trusted_component(HANDLE file)
{
    constexpr std::array<BYTE, 32> expected{
        0xee, 0x40, 0x51, 0xd9, 0xe1, 0x80, 0x5d, 0xc9, 0xb9, 0x40, 0xca, 0xa7, 0x78, 0x16, 0x42, 0x3f,
        0x9c, 0xba, 0x31, 0xa9, 0xf9, 0xb5, 0xea, 0x51, 0xdb, 0x84, 0x04, 0x05, 0xd3, 0x65, 0xd1, 0x9c
    };
    LARGE_INTEGER size{};
    if (!GetFileSizeEx(file, &size) || size.QuadPart != 575920)
        return false;
    BCRYPT_ALG_HANDLE algorithm{};
    if (BCryptOpenAlgorithmProvider(&algorithm, BCRYPT_SHA256_ALGORITHM, nullptr, 0) < 0)
        return false;
    BCRYPT_HASH_HANDLE hash{};
    bool ok = BCryptCreateHash(algorithm, &hash, nullptr, 0, nullptr, 0, 0) >= 0;
    std::array<BYTE, 8192> bytes{};
    LONGLONG read = 0;
    while (ok && read < size.QuadPart) {
        DWORD count{};
        ok = ReadFile(file, bytes.data(), static_cast<DWORD>(bytes.size()), &count, nullptr) &&
             count && BCryptHashData(hash, bytes.data(), count, 0) >= 0;
        read += count;
    }
    std::array<BYTE, 32> actual{};
    ok = ok && BCryptFinishHash(hash, actual.data(), static_cast<ULONG>(actual.size()), 0) >= 0 && actual == expected;
    if (hash)
        BCryptDestroyHash(hash);
    BCryptCloseAlgorithmProvider(algorithm, 0);
    return ok;
}

ConnectAppearance component_entry()
{
    // ExplorerTAP registers a COM proxy while this process is running.
    static const auto entry = [] {
        const auto &path = component_path();
        const auto file = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
                                      OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (file == INVALID_HANDLE_VALUE)
            return ConnectAppearance{};
        const HMODULE dll = trusted_component(file) ?
            LoadLibraryExW(path.c_str(), nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32) : nullptr;
        CloseHandle(file);
        const FARPROC raw = dll ? GetProcAddress(dll, "InjectExplorerTAP") : nullptr;
        ConnectAppearance fn{};
        static_assert(sizeof(raw) == sizeof(fn));
        std::memcpy(&fn, &raw, sizeof(fn));
        return fn;
    }();
    return entry;
}

DWORD explorer_process(HWND primary)
{
    if (!primary || primary != FindWindowW(L"Shell_TrayWnd", nullptr))
        return 0;
    DWORD pid{};
    GetWindowThreadProcessId(primary, &pid);
    DWORD owner_session{}, our_session{};
    if (!ProcessIdToSessionId(pid, &owner_session) ||
        !ProcessIdToSessionId(GetCurrentProcessId(), &our_session) || owner_session != our_session)
        return 0;
    HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!process)
        return 0;
    wchar_t path[MAX_PATH]{}, windows[MAX_PATH]{};
    DWORD length = ARRAYSIZE(path);
    const bool read = QueryFullProcessImageNameW(process, 0, path, &length);
    CloseHandle(process);
    const auto count = GetWindowsDirectoryW(windows, ARRAYSIZE(windows));
    if (!read || !count || count >= ARRAYSIZE(windows))
        return 0;
    return _wcsicmp(path, (std::wstring(windows, count) + L"\\explorer.exe").c_str()) == 0 ? pid : 0;
}

bool set_material(AppearanceService &service, const TaskbarMaterial &material, DWORD explorer)
{
    DWORD pid{};
    GetWindowThreadProcessId(material.bar, &pid);
    wchar_t kind[32]{};
    GetClassNameW(material.bar, kind, ARRAYSIZE(kind));
    if (pid != explorer || (wcscmp(kind, L"Shell_TrayWnd") && wcscmp(kind, L"Shell_SecondaryTrayWnd")))
        return false;
    const auto rgb = material.rgb;
    const auto bgr = ((rgb & 0xff) << 16) | (rgb & 0xff00) | ((rgb >> 16) & 0xff);
    const auto color = bgr | ((material.alpha & 0xff) << 24);
    HRESULT result;
    switch (material.mode) {
    case TB_MODE_NORMAL: result = service.RestoreAppearance(material.bar); break;
    case TB_MODE_CLEAR: result = service.SetAppearance(material.bar, Brush::solid, color); break;
    case TB_MODE_OPAQUE: result = service.SetAppearance(material.bar, Brush::solid, bgr | 0xff000000u); break;
    case TB_MODE_ACRYLIC: result = service.SetAppearance(material.bar, Brush::acrylic, color); break;
    case TB_MODE_LIQUID_GLASS: result = service.SetBlur(material.bar, color, 5.5f); break;
    case TB_MODE_BLUR: result = service.SetBlur(material.bar, color, 4.f); break;
    default: return false;
    }
    return SUCCEEDED(result);
}

enum class Command { show, restore, release };

struct Job {
    Command command = Command::release;
    HWND primary = nullptr;
    std::vector<TaskbarMaterial> materials;
    bool quit = false;
};

struct MaterialWorker {
    std::mutex lock;
    std::condition_variable change;
    HANDLE thread = nullptr;
    Job job;
    unsigned serial = 0;
    ModernTaskbarState state = ModernTaskbarState::idle;
    ULONGLONG failed_at = 0;
};

MaterialWorker *worker;

DWORD WINAPI run_material_worker(void *context)
{
    auto &work = *static_cast<MaterialWorker *>(context);
    const auto initialized = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    ComPtr<AppearanceService> service;
    DWORD attached = 0;
    unsigned serial = 0;
    for (;;) {
        Job job;
        {
            std::unique_lock lock(work.lock);
            work.change.wait(lock, [&] { return serial != work.serial; });
            serial = work.serial;
            job = work.job;
        }
        const auto current = [&] {
            std::lock_guard lock(work.lock);
            return serial == work.serial;
        };

        bool success = SUCCEEDED(initialized);
        if (job.command != Command::show) {
            if (job.command == Command::restore && service && current())
                success = SUCCEEDED(service->RestoreAll());
            service.Reset();
            attached = 0;
        } else if (success) {
            const DWORD explorer = explorer_process(job.primary);
            if (!explorer || attached != explorer) {
                service.Reset();
                attached = 0;
            }
            if (!service && explorer && current()) {
                const auto connect = component_entry();
                if (connect && SUCCEEDED(connect(job.primary, appearance_id,
                                                 reinterpret_cast<void **>(service.GetAddressOf())))) {
                    if (service && current() && explorer_process(job.primary) == explorer &&
                        SUCCEEDED(service->RestoreWhenProcessExits(GetCurrentProcessId())))
                        attached = explorer;
                    else
                        service.Reset();
                }
            }
            success = !!service;
            if (success) {
                for (const auto &material : job.materials) {
                    if (!current())
                        break;
                    success &= set_material(*service.Get(), material, attached);
                }
            }
            if (!success) {
                service.Reset();
                attached = 0;
            }
        }
        {
            std::lock_guard lock(work.lock);
            if (serial == work.serial) {
                work.state = !success ? ModernTaskbarState::failed :
                    job.command == Command::show ? ModernTaskbarState::applied : ModernTaskbarState::idle;
                work.failed_at = success ? 0 : GetTickCount64();
            }
        }
        if (job.quit)
            break;
    }
    service.Reset();
    if (SUCCEEDED(initialized))
        CoUninitialize();
    return 0;
}

bool start_worker()
{
    if (worker)
        return true;
    auto *started = new (std::nothrow) MaterialWorker;
    if (!started)
        return false;
    started->thread = CreateThread(nullptr, 0, run_material_worker, started, 0, nullptr);
    if (!started->thread) {
        delete started;
        return false;
    }
    worker = started;
    return true;
}

void end_request(bool restore, bool quit)
{
    if (!worker)
        return;
    {
        std::lock_guard lock(worker->lock);
        if (!quit && worker->job.command != Command::show && worker->state != ModernTaskbarState::failed &&
            (worker->state == ModernTaskbarState::idle || !restore || worker->job.command == Command::restore))
            return;
        worker->job = {restore ? Command::restore : Command::release, nullptr, {}, quit};
        ++worker->serial;
        worker->state = ModernTaskbarState::pending;
    }
    worker->change.notify_one();
}
} // namespace

bool modern_taskbar_available()
{
    return GetFileAttributesW(component_path().c_str()) != INVALID_FILE_ATTRIBUTES;
}

ModernTaskbarState modern_taskbar_state()
{
    if (!worker)
        return ModernTaskbarState::idle;
    std::lock_guard lock(worker->lock);
    return worker->state;
}

bool modern_taskbar_show(HWND primary, std::vector<TaskbarMaterial> materials, bool force)
{
    if (!start_worker())
        return false;
    {
        std::lock_guard lock(worker->lock);
        if (worker->job.command == Command::show && worker->job.primary == primary &&
            worker->job.materials == materials) {
            if (worker->state == ModernTaskbarState::pending ||
                (!force && (worker->state == ModernTaskbarState::applied ||
                           GetTickCount64() - worker->failed_at < 10000)))
                return true;
        }
        worker->job = {Command::show, primary, std::move(materials)};
        ++worker->serial;
        worker->state = ModernTaskbarState::pending;
    }
    worker->change.notify_one();
    return true;
}

void modern_taskbar_reset(bool restore)
{
    end_request(restore, false);
}

void modern_taskbar_shutdown(bool restore)
{
    if (!worker)
        return;
    end_request(restore, true);
    const bool stopped = WaitForSingleObject(worker->thread, 500) == WAIT_OBJECT_0;
    CloseHandle(worker->thread);
    if (stopped)
        delete worker;
    // Process-exit restoration covers a call still returning from Explorer.
    worker = nullptr;
}
