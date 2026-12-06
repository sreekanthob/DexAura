#include "QuotaFirewall.h"
#include <rpc.h>
#include <sddl.h>

namespace {
// Minimal Windows Filtering Platform ABI declarations for the MinGW build.
// The fields and identifiers match fwptypes.h, fwpmtypes.h and fwpmu.h.
struct Blob { UINT32 size; BYTE *data; };
struct Display { wchar_t *name, *description; };
struct Value { UINT32 type; union { void *ptr; UINT8 byte; }; };
struct Session { GUID key; Display display; UINT32 flags, timeout; DWORD process; PSID sid; PWSTR user; BOOL kernel; };
struct Condition { GUID field; UINT32 match; Value value; };
struct Action { UINT32 type; GUID key; };
struct Filter {
    GUID key;
    Display display;
    UINT32 flags;
    GUID *provider;
    Blob provider_data;
    GUID layer, sublayer;
    Value weight;
    UINT32 count;
    Condition *conditions;
    Action action;
    union { UINT64 context; GUID context_key; };
    GUID *reserved;
    UINT64 id;
    Value effective_weight;
};
static_assert(sizeof(Session) == 72 && sizeof(Condition) == 40 && sizeof(Filter) == 200, "WFP x64 ABI");

constexpr GUID layers[]{
    {0xc38d57d1, 0x05a7, 0x4c33, {0x90, 0x4f, 0x7f, 0xbc, 0xee, 0xe6, 0x0e, 0x82}},
    {0x4a72393b, 0x319f, 0x44bc, {0x84, 0xc3, 0xba, 0x54, 0xdc, 0xb3, 0xb6, 0xb4}},
    {0xe1cd9fe7, 0xf4b5, 0x4273, {0x96, 0xc0, 0x59, 0x2e, 0x48, 0x7b, 0x86, 0x50}},
    {0xa3b42c97, 0x9f04, 0x4672, {0xb8, 0x7e, 0xce, 0xe9, 0xc4, 0x83, 0x25, 0x7f}},
};
constexpr GUID universal{0xeebecc03, 0xced4, 0x4380, {0x81, 0x9a, 0x27, 0x34, 0x39, 0x7b, 0x2b, 0x74}};
constexpr GUID user_id{0xaf043a0a, 0xb34d, 0x4f86, {0x97, 0x9c, 0xc9, 0x03, 0x71, 0xaf, 0x6e, 0x66}};
constexpr GUID app_id{0xd78e1e87, 0x8644, 0x4ea5, {0x94, 0x37, 0xd8, 0x09, 0xec, 0xef, 0xc9, 0x71}};
constexpr GUID package_id{0x71bc78fa, 0xf17c, 0x4997, {0xa6, 0x02, 0x6a, 0xbb, 0x26, 0x1f, 0x35, 0x1c}};
constexpr UINT32 dynamic_session = 1, action_block = 0x1001;
constexpr UINT32 blob_type = 12, sid_type = 13, descriptor_type = 14;
constexpr DWORD filter_not_found = 0x80320003;

struct Api {
    HMODULE module = LoadLibraryExW(L"fwpuclnt.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    HMODULE profiles = LoadLibraryExW(L"userenv.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    template<class T> T load(const char *name) { return reinterpret_cast<T>(GetProcAddress(module, name)); }
    decltype(&FreeSid) free_sid = &FreeSid;
    HRESULT (WINAPI *derive)(PCWSTR, PSID *) = reinterpret_cast<decltype(derive)>(
        GetProcAddress(profiles, "DeriveAppContainerSidFromAppContainerName"));
    DWORD (WINAPI *open)(PCWSTR, UINT32, void *, const Session *, HANDLE *) = load<decltype(open)>("FwpmEngineOpen0");
    DWORD (WINAPI *close)(HANDLE) = load<decltype(close)>("FwpmEngineClose0");
    DWORD (WINAPI *begin)(HANDLE, UINT32) = load<decltype(begin)>("FwpmTransactionBegin0");
    DWORD (WINAPI *commit)(HANDLE) = load<decltype(commit)>("FwpmTransactionCommit0");
    DWORD (WINAPI *abort)(HANDLE) = load<decltype(abort)>("FwpmTransactionAbort0");
    DWORD (WINAPI *app)(PCWSTR, Blob **) = load<decltype(app)>("FwpmGetAppIdFromFileName0");
    void (WINAPI *free)(void **) = load<decltype(free)>("FwpmFreeMemory0");
    DWORD (WINAPI *add)(HANDLE, const Filter *, PSECURITY_DESCRIPTOR, UINT64 *) = load<decltype(add)>("FwpmFilterAdd0");
    DWORD (WINAPI *remove)(HANDLE, UINT64) = load<decltype(remove)>("FwpmFilterDeleteById0");
    bool available() const { return open && close && begin && commit && abort && app && free && add && remove; }
};

Api &wfp()
{
    static Api api;
    return api;
}
}

QuotaFirewall::~QuotaFirewall() { reset(); }

void QuotaFirewall::reset()
{
    if (engine)
        wfp().close(engine);
    engine = nullptr;
}

DWORD QuotaFirewall::update(const wchar_t *user, const AppQuota &app, bool block, UINT64 (&ids)[4])
{
    auto &api = wfp();
    if (!api.available())
        return ERROR_PROC_NOT_FOUND;
    if (!engine) {
        Session session{};
        session.flags = dynamic_session;
        session.timeout = 1000;
        const auto error = api.open(nullptr, RPC_C_AUTHN_WINNT, nullptr, &session, &engine);
        if (error)
            return error;
    }
    DWORD error = api.begin(engine, 0);
    if (error)
        return error;

    UINT64 replacement[4]{};
    if (!block) {
        for (const auto id : ids) {
            if (id && (error = api.remove(engine, id)) && error != filter_not_found)
                break;
            error = 0;
        }
    } else {
        Blob *application = nullptr;
        PSID package = nullptr;
        PSECURITY_DESCRIPTOR user_descriptor = nullptr;
        ULONG length = 0;
        const auto sddl = std::wstring(L"D:(A;;0x1;;;") + user + L")";
        if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(sddl.c_str(), SDDL_REVISION_1,
                                                                   &user_descriptor, &length)) {
            error = GetLastError();
        } else if (app.package) {
            if (!api.derive || FAILED(api.derive(app.identity, &package)))
                error = ERROR_INVALID_NAME;
        } else {
            error = api.app(app.identity, &application);
        }
        if (!error) {
            Blob descriptor{length, static_cast<BYTE *>(user_descriptor)};
            Condition conditions[]{{user_id, 0, {descriptor_type, {&descriptor}}},
                                   {app.package ? package_id : app_id, 0,
                                    {app.package ? sid_type : blob_type, {app.package ? package : application}}}};
            Filter filter{};
            wchar_t name[] = L"DexAura daily app limit";
            filter.display.name = name;
            filter.sublayer = universal;
            filter.count = ARRAYSIZE(conditions);
            filter.conditions = conditions;
            filter.action.type = action_block;
            for (unsigned i = 0; i < ARRAYSIZE(layers); ++i) {
                filter.layer = layers[i];
                error = api.add(engine, &filter, nullptr, &replacement[i]);
                if (error)
                    break;
            }
        }
        if (user_descriptor) LocalFree(user_descriptor);
        if (package) api.free_sid(package);
        if (application) api.free(reinterpret_cast<void **>(&application));
    }
    if (!error)
        error = api.commit(engine);
    if (error)
        api.abort(engine);
    else
        memcpy(ids, replacement, sizeof(replacement));
    return error;
}
