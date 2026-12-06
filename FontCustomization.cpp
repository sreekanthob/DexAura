#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#define _WIN32_WINNT 0x0A00
#include "Customization.h"
#include "CustomizationJson.h"
#include <dwrite_3.h>
#include <shlobj.h>
#include <wrl/client.h>
#include <algorithm>
#include <array>
#include <cstring>

namespace customize {
namespace {
using Microsoft::WRL::ComPtr;
struct Target { const wchar_t *label, *id; LOGFONTW NONCLIENTMETRICSW::*field; };
constexpr Target targets[]{
    {L"Classic window titles", L"caption", &NONCLIENTMETRICSW::lfCaptionFont},
    {L"Classic small titles", L"smallCaption", &NONCLIENTMETRICSW::lfSmCaptionFont},
    {L"Classic menus", L"menu", &NONCLIENTMETRICSW::lfMenuFont},
    {L"Classic status text", L"status", &NONCLIENTMETRICSW::lfStatusFont},
    {L"Classic dialog text", L"message", &NONCLIENTMETRICSW::lfMessageFont}};
struct Fonts {
    ComPtr<IDWriteFactory> factory;
    std::vector<std::wstring> families;
    std::wstring face = L"Segoe UI", query, sample = L"The quick brown fox jumps over the lazy dog. 1234567890", message;
    int size = 20, weight = 400;
    size_t target{};
    bool loaded = false;
} fonts;

std::wstring localized(IDWriteLocalizedStrings *names)
{
    if (!names || !names->GetCount()) return {};
    UINT32 index{}, length{};
    BOOL exists{};
    wchar_t locale[LOCALE_NAME_MAX_LENGTH]{};
    GetUserDefaultLocaleName(locale, ARRAYSIZE(locale));
    if (FAILED(names->FindLocaleName(locale, &index, &exists)) || !exists)
        if (FAILED(names->FindLocaleName(L"en-us", &index, &exists)) || !exists) index = 0;
    if (FAILED(names->GetStringLength(index, &length)) || length > 256) return {};
    std::wstring name(length + 1, L'\0');
    if (FAILED(names->GetString(index, name.data(), length + 1))) return {};
    name.resize(length);
    return name;
}

void load(bool reload = false)
{
    if (fonts.loaded && !reload) return;
    fonts.loaded = true;
    if (!fonts.factory && FAILED(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory),
            reinterpret_cast<IUnknown **>(fonts.factory.ReleaseAndGetAddressOf())))) return;
    ComPtr<IDWriteFontCollection> collection;
    if (FAILED(fonts.factory->GetSystemFontCollection(&collection, TRUE))) return;
    fonts.families.clear();
    for (UINT32 i = 0; i < collection->GetFontFamilyCount(); ++i) {
        ComPtr<IDWriteFontFamily> family;
        ComPtr<IDWriteLocalizedStrings> names;
        if (FAILED(collection->GetFontFamily(i, &family)) || FAILED(family->GetFamilyNames(&names))) continue;
        auto name = localized(names.Get());
        if (!name.empty()) fonts.families.push_back(std::move(name));
    }
    std::sort(fonts.families.begin(), fonts.families.end(), [](const auto &a, const auto &b) {return CompareStringOrdinal(a.c_str(), -1, b.c_str(), -1, TRUE) == CSTR_LESS_THAN;});
}

bool installed(const std::wstring &name)
{
    return std::any_of(fonts.families.begin(), fonts.families.end(), [&](const auto &f) {
        return CompareStringOrdinal(f.c_str(), -1, name.c_str(), -1, TRUE) == CSTR_EQUAL;
    });
}

std::wstring local_fonts()
{
    PWSTR local{};
    if (FAILED(SHGetKnownFolderPath(FOLDERID_LocalAppData, 0, nullptr, &local))) return {};
    const auto path = std::wstring(local) + L"\\Microsoft\\Windows\\Fonts";
    CoTaskMemFree(local);
    return CreateDirectoryW(path.c_str(), nullptr) || GetLastError() == ERROR_ALREADY_EXISTS ? path : L"";
}

void install_font(HWND owner)
{
    const auto source = pick_file(owner, L"OpenType or TrueType font", L"*.ttf;*.otf");
    if (source.empty()) return;
    const auto dot = source.find_last_of(L'.');
    const auto extension = dot == source.npos ? L"" : lower(source.substr(dot));
    std::string bytes;
    if (!fonts.factory || (extension != L".ttf" && extension != L".otf") ||
        !read_file(source, bytes, 32 * 1024 * 1024) || bytes.size() < 12 ||
        (bytes.compare(0, 4, "OTTO") != 0 && bytes.compare(0, 4, std::string("\0\1\0\0",4)) != 0)) {
        fonts.message = L"Choose a valid single-face TTF or OTF file under 32 MiB."; return;
    }
    // A private copy gives DirectWrite and GDI the same bytes even if the imported path changes.
    const auto folder = local_fonts();
    GUID guid{};
    wchar_t id[40]{};
    if (folder.empty() || FAILED(CoCreateGuid(&guid)) || !StringFromGUID2(guid, id, ARRAYSIZE(id))) {
        fonts.message = L"The per-user Windows Fonts folder is unavailable."; return;
    }
    const auto path = folder + L"\\NetMeter-" + id + extension;
    if (!write_file(path, bytes)) {fonts.message = L"Could not copy the font into your Windows Fonts folder."; return;}
    std::wstring family, face, full;
    bool supported = false;
    {
        ComPtr<IDWriteFontFile> file;
        BOOL recognized{};
        DWRITE_FONT_FILE_TYPE file_type{};
        DWRITE_FONT_FACE_TYPE face_type{};
        UINT32 faces{};
        if (SUCCEEDED(fonts.factory->CreateFontFileReference(path.c_str(), nullptr, &file)) &&
            SUCCEEDED(file->Analyze(&recognized, &file_type, &face_type, &faces)) && recognized && faces == 1) {
            ComPtr<IDWriteFontFace> generic;
            ComPtr<IDWriteFontFace3> modern;
            auto raw = file.Get();
            if (SUCCEEDED(fonts.factory->CreateFontFace(face_type, 1, &raw, 0, DWRITE_FONT_SIMULATIONS_NONE, &generic)) &&
                SUCCEEDED(generic.As(&modern))) {
                ComPtr<IDWriteLocalizedStrings> names;
                if (SUCCEEDED(modern->GetFamilyNames(&names))) family = localized(names.Get());
                names.Reset();
                if (SUCCEEDED(modern->GetFaceNames(&names))) face = localized(names.Get());
                names.Reset();
                BOOL exists{};
                if (SUCCEEDED(modern->GetInformationalStrings(DWRITE_INFORMATIONAL_STRING_FULL_NAME, &names, &exists)) && exists)
                    full = localized(names.Get());
                supported = !family.empty() && modern->GetGlyphCount() > 0;
            }
        }
    }
    if (!supported) {DeleteFileW(path.c_str()); fonts.message = L"DirectWrite could not load this font."; return;}
    if (full.empty()) full = face.empty() || face == L"Regular" ? family : family + L" " + face;
    if (installed(family)) {
        DeleteFileW(path.c_str());
        fonts.message = L"This font family is already installed. Existing Windows fonts were preserved."; return;
    }
    const auto entry = full + (extension == L".ttf" ? L" (TrueType)" : L" (OpenType)");
    constexpr wchar_t key_name[] = L"Software\\Microsoft\\Windows NT\\CurrentVersion\\Fonts";
    HKEY key{};
    if (RegCreateKeyExW(HKEY_CURRENT_USER, key_name, 0, nullptr, 0, KEY_SET_VALUE | KEY_QUERY_VALUE, nullptr, &key, nullptr) != ERROR_SUCCESS) {
        DeleteFileW(path.c_str()); fonts.message = L"Could not open per-user Windows font registration."; return;
    }
    const bool absent = RegQueryValueExW(key, entry.c_str(), nullptr, nullptr, nullptr, nullptr) == ERROR_FILE_NOT_FOUND &&
        RegGetValueW(HKEY_LOCAL_MACHINE, key_name, entry.c_str(), RRF_RT_ANY, nullptr, nullptr, nullptr) == ERROR_FILE_NOT_FOUND;
    bool ok = false;
    if (absent && AddFontResourceExW(path.c_str(), 0, nullptr) > 0) {
        ok = RegSetValueExW(key, entry.c_str(), 0, REG_SZ, reinterpret_cast<const BYTE *>(path.c_str()),
                           static_cast<DWORD>((path.size() + 1) * sizeof(wchar_t))) == ERROR_SUCCESS;
        if (!ok) RemoveFontResourceExW(path.c_str(), 0, nullptr);
    }
    RegCloseKey(key);
    if (!ok) {DeleteFileW(path.c_str()); fonts.message = L"Windows could not register the font, or its name is already registered."; return;}
    SendNotifyMessageW(HWND_BROADCAST, WM_FONTCHANGE, 0, 0);
    load(true);
    fonts.face = family;
    fonts.message = L"Installed for your account. Reopen apps that cached the font list.";
}

std::wstring backup_path()
{
    const auto root = storage();
    return root.empty() ? root : root + L"\\font-" + targets[fonts.target].id + L".backup";
}

struct Backup { LOGFONTW original{}, applied{}; DWORD version = 1; };

bool get_metrics(NONCLIENTMETRICSW &metrics)
{
    metrics.cbSize = sizeof(metrics);
    return SystemParametersInfoW(SPI_GETNONCLIENTMETRICS, sizeof(metrics), &metrics, 0);
}

bool set_metrics(NONCLIENTMETRICSW &metrics)
{
    return SystemParametersInfoW(SPI_SETNONCLIENTMETRICS, sizeof(metrics), &metrics, SPIF_UPDATEINIFILE | SPIF_SENDCHANGE);
}

bool same(const LOGFONTW &a, const LOGFONTW &b)
{
    return a.lfHeight == b.lfHeight && a.lfWidth == b.lfWidth && a.lfEscapement == b.lfEscapement &&
        a.lfOrientation == b.lfOrientation && a.lfWeight == b.lfWeight && a.lfItalic == b.lfItalic &&
        a.lfUnderline == b.lfUnderline && a.lfStrikeOut == b.lfStrikeOut && a.lfCharSet == b.lfCharSet &&
        a.lfOutPrecision == b.lfOutPrecision && a.lfClipPrecision == b.lfClipPrecision && a.lfQuality == b.lfQuality &&
        a.lfPitchAndFamily == b.lfPitchAndFamily && wcsncmp(a.lfFaceName, b.lfFaceName, LF_FACESIZE) == 0;
}

bool parse_backup(const std::string &data, Backup &backup)
{
    if (data.size() != sizeof(backup)) return false;
    std::memcpy(&backup, data.data(), sizeof(backup));
    return backup.version == 1 && wmemchr(backup.original.lfFaceName, 0, LF_FACESIZE) &&
        wmemchr(backup.applied.lfFaceName, 0, LF_FACESIZE);
}

bool write_backup(const std::wstring &path, const Backup &backup)
{
    return write_file(path, std::string(reinterpret_cast<const char *>(&backup), sizeof(backup)));
}

void apply()
{
    if (fonts.face.size() >= LF_FACESIZE || !installed(fonts.face)) {
        fonts.message = L"Select an installed classic-compatible face shorter than 32 characters."; return;
    }
    if (fonts.size < 8 || fonts.size > 24) {fonts.message = L"Classic Windows font sizes must be from 8 to 24 points."; return;}
    const auto path = backup_path();
    NONCLIENTMETRICSW metrics{};
    if (path.empty() || !get_metrics(metrics)) {fonts.message = L"Could not read or back up classic Windows fonts."; return;}
    auto &current = metrics.*targets[fonts.target].field;
    const auto before = current;
    std::string previous;
    Backup backup{before, before};
    const bool have_backup = read_file(path, previous);
    if (have_backup && (!parse_backup(previous, backup) || !same(backup.applied, before))) {
        fonts.message = L"This Windows font changed elsewhere. DexAura kept the original backup."; return;
    }
    auto next = before;
    next.lfHeight = -MulDiv(fonts.size, GetDpiForSystem(), 72);
    next.lfWeight = fonts.weight;
    wcsncpy(next.lfFaceName, fonts.face.c_str(), LF_FACESIZE - 1);
    next.lfFaceName[LF_FACESIZE - 1] = L'\0';
    if (same(next, before)) {fonts.message = L"This classic Windows font is already applied."; return;}
    backup.applied = next;
    if (!write_backup(path, backup)) {fonts.message = L"Could not save the original classic Windows font."; return;}
    current = next;
    if (!set_metrics(metrics)) {
        if (have_backup) write_file(path, previous); else DeleteFileW(path.c_str());
        fonts.message = L"Windows declined the classic font setting."; return;
    }
    NONCLIENTMETRICSW actual{};
    if (get_metrics(actual)) {backup.applied = actual.*targets[fonts.target].field; write_backup(path, backup);}
    fonts.message = L"Applied to classic Windows interfaces. Some apps need to reopen.";
}

void restore()
{
    const auto path = backup_path();
    std::string data;
    Backup backup;
    NONCLIENTMETRICSW metrics{};
    if (!read_file(path, data) || !parse_backup(data, backup) || !get_metrics(metrics)) {
        fonts.message = L"There is no DexAura backup for this interface font."; return;
    }
    auto &current = metrics.*targets[fonts.target].field;
    if (!same(backup.applied, current)) {fonts.message = L"Windows changed this font elsewhere. The backup was retained."; return;}
    current = backup.original;
    if (!set_metrics(metrics)) {fonts.message = L"Windows could not restore the original font."; return;}
    DeleteFileW(path.c_str());
    fonts.message = L"Original classic Windows font restored.";
}

void export_profile(HWND owner)
{
    const auto path = pick_file(owner, L"DexAura font profile", L"*.json", L"json", true);
    if (path.empty()) return;
    const auto data = "{\"format\":\"DexAura font profile 1\",\"family\":" + json::quoted(fonts.face) +
        ",\"sample\":" + json::quoted(fonts.sample) + ",\"size\":" + std::to_string(fonts.size) +
        ",\"weight\":" + std::to_string(fonts.weight) + ",\"target\":" + json::quoted(targets[fonts.target].id) + "}";
    fonts.message = write_file(path, data) ? L"Font profile saved." : L"Could not save the font profile.";
}

void import_profile(HWND owner)
{
    const auto path = pick_file(owner, L"DexAura font profile", L"*.json");
    if (path.empty()) return;
    std::string data;
    json::Node root;
    if (!read_file(path, data, 16384) || !json::parse(data, root)) {fonts.message = L"Invalid font profile."; return;}
    const auto get = [&](const wchar_t *key) {const auto item = root.get(key); return item ? item->value() : std::wstring{};};
    const auto format = get(L"format"), name = get(L"family"), sample = get(L"sample"), target = get(L"target");
    int size{}, weight{};
    size_t index = 0;
    while (index < ARRAYSIZE(targets) && targets[index].id != target) ++index;
    if ((format != L"DexAura font profile 1" && format != L"NetMeter font profile 1") ||
        name.empty() || name.size() > 256 || sample.size() > 512 ||
        index == ARRAYSIZE(targets) || !number(get(L"size"), 8, 72, size) || !number(get(L"weight"), 100, 900, weight)) {
        fonts.message = L"Invalid font profile."; return;
    }
    if (!installed(name)) {fonts.message = L"The profile font is missing. Install it before loading the profile."; return;}
    fonts.face = name; fonts.sample = sample; fonts.target = index; fonts.size = size; fonts.weight = weight;
    fonts.message = L"Profile loaded into the preview.";
}
}

Page font_page()
{
    load();
    Page page;
    page.title = L"Fonts";
    page.description = L"Browse installed families, preview type, and manage fonts for your Windows account.";
    page.message = fonts.message;
    page.preview.title = fonts.face;
    page.preview.text = fonts.sample;
    page.preview.face = installed(fonts.face) ? fonts.face : L"Segoe UI";
    page.preview.size = fonts.size;
    page.preview.weight = fonts.weight;
    std::vector<Choice> matches, windows;
    const auto needle = lower(fonts.query);
    size_t count = 0;
    for (const auto &name : fonts.families) if (needle.empty() || lower(name).find(needle) != std::wstring::npos) {
        if (matches.size() < 45) matches.push_back({name, name});
        ++count;
    }
    for (size_t i = 0; i < ARRAYSIZE(targets); ++i) windows.push_back({targets[i].label, std::to_wstring(i)});
    const auto edit_number = [](const wchar_t *label, int &setting, int minimum, int maximum) {
        return input(label, std::to_wstring(setting), [&setting, minimum, maximum](std::wstring value) {
            if (!number(value, minimum, maximum, setting)) fonts.message = L"Enter a value from " +
                std::to_wstring(minimum) + L" to " + std::to_wstring(maximum) + L".";
            else fonts.message.clear();
        });
    };
    const auto match_summary = count == 0 ? L"No matching fonts" : std::to_wstring(count) + (count > 45 ? L" matches · refine search" : L" matching fonts");
    Group library{L"INSTALLED FONTS", {input(L"Search families", fonts.query, [](std::wstring query) {fonts.query = std::move(query);})}};
    if (!matches.empty()) library.rows.push_back(selection(L"Browse matching families", match_summary, std::move(matches), [](std::wstring name) {
        fonts.face = std::move(name); fonts.message.clear();
    }));
    else library.rows.push_back({L"Browse matching families", match_summary, {}, {}});
    library.rows.push_back(action(L"Install custom font", L"TTF or OTF · current user", install_font, true));
    library.rows.push_back(action(L"Reload installed fonts", std::to_wstring(fonts.families.size()), [](HWND) {load(true); fonts.message = L"Font list refreshed.";}));
    page.groups = {std::move(library), {L"PREVIEW", {
        input(L"Sample text", fonts.sample, [](std::wstring sample) {fonts.sample = std::move(sample);}),
        edit_number(L"Size · points", fonts.size, 8, 72), edit_number(L"Weight · 100–900", fonts.weight, 100, 900)}},
        {L"CLASSIC WINDOWS INTERFACES", {
            selection(L"Interface to customize", targets[fonts.target].label, std::move(windows), [](std::wstring value) {
                int index;
                if (number(value, 0, ARRAYSIZE(targets) - 1, index)) fonts.target = static_cast<size_t>(index);
            }),
            action(L"Apply classic interface font", L"8–24 points · current user", [](HWND) {apply();}, true),
            action(L"Restore original interface font", L"Selected interface", [](HWND) {restore();}),
            action(L"Modern Windows text size", L"Windows Accessibility", [](HWND w) {open_uri(w, L"ms-settings:easeofaccess-display");})}},
        {L"FONT PROFILES", {action(L"Open font profile", L"JSON", import_profile), action(L"Save font profile", L"JSON", export_profile)}}};
    return page;
}
}
