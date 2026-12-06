#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include "Customization.h"
#include "Theme.h"
#include <shlobj.h>
#include <shellapi.h>
#include <shobjidl.h>
#include <wrl/client.h>
#include <algorithm>
#include <atomic>
#include <cwctype>

namespace customize {
namespace {
struct EditState { const Row &row; std::wstring result; HBRUSH paper{}, field{}; };

INT_PTR CALLBACK edit_proc(HWND window, UINT message, WPARAM wparam, LPARAM lparam)
{
    auto state = reinterpret_cast<EditState *>(GetWindowLongPtrW(window, DWLP_USER));
    if (message == WM_INITDIALOG) {
        state = reinterpret_cast<EditState *>(lparam);
        SetWindowLongPtrW(window, DWLP_USER, lparam);
        SetWindowTextW(window, state->row.label.c_str());
        SetDlgItemTextW(window, 100, state->row.value.c_str());
        SendDlgItemMessageW(window, 100, EM_SETLIMITTEXT, 512, 0);
        SendDlgItemMessageW(window, 100, EM_SETSEL, 0, -1);
        return TRUE;
    }
    if (message == WM_COMMAND) {
        if (LOWORD(wparam) == IDOK) {
            wchar_t value[513]{};
            GetDlgItemTextW(window, 100, value, ARRAYSIZE(value));
            state->result = value;
            EndDialog(window, IDOK);
            return TRUE;
        }
        if (LOWORD(wparam) == IDCANCEL) {
            EndDialog(window, IDCANCEL);
            return TRUE;
        }
    }
    if (state && (message == WM_CTLCOLORDLG || message == WM_CTLCOLOREDIT)) {
        auto dc = reinterpret_cast<HDC>(wparam);
        const auto &theme = current_theme();
        const auto colorref = [](unsigned c) { return RGB(c >> 16, c >> 8, c); };
        SetTextColor(dc, colorref(theme.ink));
        SetBkColor(dc, colorref(message == WM_CTLCOLOREDIT ? theme.control : theme.surface_top));
        return reinterpret_cast<INT_PTR>(message == WM_CTLCOLOREDIT ? state->field : state->paper);
    }
    return FALSE;
}

bool edit(HWND owner, const Row &row, std::wstring &value)
{
    std::vector<WORD> data{0, 0};
    const auto word = [&](WORD v) { data.push_back(v); };
    const auto dword = [&](DWORD v) { word(LOWORD(v)); word(HIWORD(v)); };
    const auto string = [&](const wchar_t *v) { while (*v) word(*v++); word(0); };
    data.clear();
    dword(WS_POPUP | WS_CAPTION | WS_SYSMENU | DS_MODALFRAME | DS_SETFONT | DS_CENTER);
    dword(0); word(3); word(0); word(0); word(238); word(63);
    word(0); word(0); string(L""); word(9); string(L"Segoe UI");
    const auto item = [&](DWORD style, short x, short y, short w, short h, WORD id, WORD type, const wchar_t *title) {
        if (data.size() % 2) word(0);
        dword(style | WS_CHILD | WS_VISIBLE | WS_TABSTOP); dword(0);
        word(x); word(y); word(w); word(h); word(id); word(0xffff); word(type); string(title); word(0);
    };
    item(WS_BORDER | ES_AUTOHSCROLL, 12, 12, 214, 15, 100, 0x81, L"");
    item(BS_DEFPUSHBUTTON, 122, 38, 50, 15, IDOK, 0x80, L"Done");
    item(BS_PUSHBUTTON, 176, 38, 50, 15, IDCANCEL, 0x80, L"Cancel");
    const auto &theme = current_theme();
    EditState state{row, {}, CreateSolidBrush(RGB(theme.surface_top >> 16, theme.surface_top >> 8, theme.surface_top)),
                    CreateSolidBrush(RGB(theme.control >> 16, theme.control >> 8, theme.control))};
    const auto result = DialogBoxIndirectParamW(GetModuleHandleW(nullptr),
        reinterpret_cast<const DLGTEMPLATE *>(data.data()), owner, edit_proc, reinterpret_cast<LPARAM>(&state));
    DeleteObject(state.paper);
    DeleteObject(state.field);
    value = std::move(state.result);
    return result == IDOK;
}
}

Row action(std::wstring label, std::wstring value, std::function<void(HWND)> run, bool prominent)
{
    return {std::move(label), std::move(value), {}, [run = std::move(run)](HWND window, const std::wstring &) {
        run(window);
    }, false, prominent};
}

Row input(std::wstring label, std::wstring value, std::function<void(std::wstring)> set)
{
    return {std::move(label), std::move(value), {}, [set = std::move(set)](HWND, const std::wstring &next) {set(next);}, true};
}

Row selection(std::wstring label, std::wstring value, std::vector<Choice> choices,
              std::function<void(std::wstring)> set)
{
    return {std::move(label), std::move(value), std::move(choices),
        [set = std::move(set)](HWND, const std::wstring &next) {set(next);}};
}

void activate(HWND owner, const Row &row, POINT screen)
{
    if (!row.run) return;
    if (row.input) {
        std::wstring value;
        if (edit(owner, row, value)) row.run(owner, value);
    } else if (!row.choices.empty()) {
        const HMENU menu = CreatePopupMenu();
        if (!menu) return;
        for (size_t i = 0; i < row.choices.size(); ++i) {
            auto name = row.choices[i].label;
            for (size_t pos = 0; (pos = name.find(L'&', pos)) != name.npos; pos += 2) name.insert(pos, 1, L'&');
            AppendMenuW(menu, MF_STRING | (row.choices[i].label == row.value ? MF_CHECKED : 0), i + 1, name.c_str());
        }
        const auto selected = TrackPopupMenu(menu, TPM_RETURNCMD | TPM_NONOTIFY | TPM_RIGHTBUTTON,
            screen.x, screen.y, 0, owner, nullptr);
        DestroyMenu(menu);
        if (selected > 0 && static_cast<size_t>(selected) <= row.choices.size())
            row.run(owner, row.choices[selected - 1].value);
    } else {
        row.run(owner, {});
    }
}

std::wstring pick_file(HWND owner, const wchar_t *title, const wchar_t *patterns, const wchar_t *ext, bool save)
{
    Microsoft::WRL::ComPtr<IFileDialog> dialog;
    if (FAILED(CoCreateInstance(save ? CLSID_FileSaveDialog : CLSID_FileOpenDialog, nullptr,
                               CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&dialog)))) return {};
    dialog->SetTitle(title);
    FILEOPENDIALOGOPTIONS options{};
    dialog->GetOptions(&options);
    dialog->SetOptions(options | FOS_FORCEFILESYSTEM | FOS_NOCHANGEDIR |
        (save ? FOS_OVERWRITEPROMPT : FOS_FILEMUSTEXIST));
    if (patterns) {
        const COMDLG_FILTERSPEC filters[]{{title, patterns}};
        dialog->SetFileTypes(1, filters);
    }
    if (ext) dialog->SetDefaultExtension(ext);
    if (FAILED(dialog->Show(owner))) return {};
    Microsoft::WRL::ComPtr<IShellItem> result;
    PWSTR path = nullptr;
    if (FAILED(dialog->GetResult(&result)) || FAILED(result->GetDisplayName(SIGDN_FILESYSPATH, &path))) return {};
    const std::wstring value(path);
    CoTaskMemFree(path);
    return value;
}

std::wstring pick_folder(HWND owner, const wchar_t *title)
{
    Microsoft::WRL::ComPtr<IFileDialog> dialog;
    if (FAILED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&dialog)))) return {};
    dialog->SetTitle(title);
    dialog->SetOptions(FOS_PICKFOLDERS | FOS_FORCEFILESYSTEM | FOS_NOCHANGEDIR);
    if (FAILED(dialog->Show(owner))) return {};
    Microsoft::WRL::ComPtr<IShellItem> result;
    PWSTR path = nullptr;
    if (FAILED(dialog->GetResult(&result)) || FAILED(result->GetDisplayName(SIGDN_FILESYSPATH, &path))) return {};
    const std::wstring value(path);
    CoTaskMemFree(path);
    return value;
}

std::wstring storage()
{
    PWSTR location = nullptr;
    if (FAILED(SHGetKnownFolderPath(FOLDERID_LocalAppData, 0, nullptr, &location))) return {};
    auto root = std::wstring(location) + L"\\NetMeter";
    CoTaskMemFree(location);
    if (!CreateDirectoryW(root.c_str(), nullptr) && GetLastError() != ERROR_ALREADY_EXISTS) return {};
    root += L"\\Customization";
    return CreateDirectoryW(root.c_str(), nullptr) || GetLastError() == ERROR_ALREADY_EXISTS ? root : L"";
}

bool read_file(const std::wstring &path, std::string &data, size_t maximum)
{
    const auto file = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                  nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) return false;
    LARGE_INTEGER size{};
    bool ok = GetFileSizeEx(file, &size) && size.QuadPart >= 0 && static_cast<unsigned long long>(size.QuadPart) <= maximum;
    if (ok) {
        data.resize(static_cast<size_t>(size.QuadPart));
        DWORD read{};
        ok = ReadFile(file, data.data(), static_cast<DWORD>(data.size()), &read, nullptr) && read == data.size();
    }
    CloseHandle(file);
    if (!ok) data.clear();
    return ok;
}

bool write_file(const std::wstring &path, const std::string &data)
{
    static std::atomic<unsigned> sequence;
    if (path.empty() || data.size() > MAXDWORD) return false;
    const auto draft = path + L".netmeter-" + std::to_wstring(GetCurrentProcessId()) + L"-" + std::to_wstring(++sequence);
    const auto file = CreateFileW(draft.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) return false;
    DWORD written{};
    const bool flushed = WriteFile(file, data.data(), static_cast<DWORD>(data.size()), &written, nullptr) &&
        written == data.size() && FlushFileBuffers(file);
    CloseHandle(file);
    const bool ok = flushed && MoveFileExW(draft.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH);
    if (!ok) DeleteFileW(draft.c_str());
    return ok;
}

std::wstring wide(const std::string &data)
{
    if (data.empty() || data.size() > INT_MAX) return {};
    const int length = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, data.data(), static_cast<int>(data.size()), nullptr, 0);
    if (!length) return {};
    std::wstring value(length, L'\0');
    MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, data.data(), static_cast<int>(data.size()), value.data(), length);
    return value;
}

std::string utf8(const std::wstring &value)
{
    if (value.empty() || value.size() > INT_MAX) return {};
    const int length = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, value.data(), static_cast<int>(value.size()), nullptr, 0, nullptr, nullptr);
    if (!length) return {};
    std::string data(length, '\0');
    WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, value.data(), static_cast<int>(value.size()), data.data(), length, nullptr, nullptr);
    return data;
}

unsigned rgb(const std::wstring &value, unsigned fallback)
{
    if (value.size() != 7 || value[0] != L'#' || !std::all_of(value.begin() + 1, value.end(), [](wchar_t c) {
        return (c >= L'0' && c <= L'9') || (c >= L'a' && c <= L'f') || (c >= L'A' && c <= L'F');
    })) return fallback;
    return wcstoul(value.c_str() + 1, nullptr, 16);
}

bool number(const std::wstring &value, int minimum, int maximum, int &result)
{
    if (value.empty()) return false;
    wchar_t *end{};
    const auto n = wcstol(value.c_str(), &end, 10);
    if (!end || *end || n < minimum || n > maximum) return false;
    result = static_cast<int>(n);
    return true;
}

std::wstring lower(std::wstring value)
{
    std::transform(value.begin(), value.end(), value.begin(), [](wchar_t c) { return static_cast<wchar_t>(towlower(c)); });
    return value;
}

bool open_uri(HWND owner, const wchar_t *uri)
{
    return reinterpret_cast<INT_PTR>(ShellExecuteW(owner, L"open", uri, nullptr, nullptr, SW_SHOWNORMAL)) > 32;
}
}
