#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include "Customization.h"
#include "CustomizationJson.h"
#include <objbase.h>
#include <wincrypt.h>
#include <algorithm>
#include <array>
#include <cstdint>
#include <cstring>

namespace customize {
namespace {
constexpr wchar_t cursor_key[] = L"Control Panel\\Cursors";
constexpr size_t maximum_asset = 2 * 1024 * 1024;
struct Role { const wchar_t *title, *key, *asset; WORD fallback; };
constexpr Role roles[]{
    {L"Normal select",L"Arrow",L"aero_arrow.cur",32512}, {L"Help select",L"Help",L"aero_helpsel.cur",32651},
    {L"Working in background",L"AppStarting",L"aero_working.ani",32650}, {L"Busy",L"Wait",L"aero_busy.ani",32514},
    {L"Precision select",L"Crosshair",L"cross_r.cur",32515}, {L"Text select",L"IBeam",L"beam_r.cur",32513},
    {L"Handwriting",L"NWPen",L"aero_pen.cur",32631}, {L"Unavailable",L"No",L"aero_unavail.cur",32648},
    {L"Vertical resize",L"SizeNS",L"aero_ns.cur",32645}, {L"Horizontal resize",L"SizeWE",L"aero_ew.cur",32644},
    {L"Diagonal resize NW–SE",L"SizeNWSE",L"aero_nwse.cur",32642}, {L"Diagonal resize NE–SW",L"SizeNESW",L"aero_nesw.cur",32643},
    {L"Move or drag",L"SizeAll",L"aero_move.cur",32646}, {L"Alternate select",L"UpArrow",L"aero_up.cur",32516},
    {L"Link select",L"Hand",L"aero_link.cur",32649}, {L"Location select",L"Pin",L"aero_pin.cur",32671},
    {L"Person select",L"Person",L"aero_person.cur",32672}};
constexpr size_t count = ARRAYSIZE(roles);
struct Entry { std::wstring value; DWORD type{}; };
bool operator==(const Entry &a, const Entry &b) { return a.value == b.value && a.type == b.type; }
using Scheme = std::array<Entry, count>;
using Paths = std::array<std::wstring, count>;
struct Pointer { bool loaded = false; Paths paths; std::wstring message, preset; size_t role{}; } pointer;
struct PointerImage { std::wstring key; HCURSOR handle{}; } image;

unsigned little(const std::string &data, size_t offset, unsigned length)
{
    unsigned value = 0;
    for (unsigned i = 0; i < length; ++i) value |= static_cast<unsigned char>(data[offset + i]) << (i * 8);
    return value;
}

const wchar_t *asset_type(const std::string &data)
{
    if (data.size() < 6) return nullptr;
    if (little(data, 0, 2) == 0 && little(data, 2, 2) == 2) {
        const unsigned entries = little(data, 4, 2);
        if (!entries || entries > 64 || data.size() < 6 + entries * 16) return nullptr;
        for (unsigned i = 0; i < entries; ++i) {
            const auto row = 6 + i * 16;
            const auto length = little(data, row + 8, 4), offset = little(data, row + 12, 4);
            if (!length || offset < 6 + entries * 16 || offset > data.size() || length > data.size() - offset) return nullptr;
        }
        return L".cur";
    }
    if (data.size() >= 12 && data.compare(0, 4, "RIFF") == 0 && data.compare(8, 4, "ACON") == 0 &&
        little(data, 4, 4) == data.size() - 8) {
        for (size_t at = 12; at + 8 <= data.size();) {
            const auto length = little(data, at + 4, 4);
            if (length > data.size() - at - 8) return nullptr;
            if (data.compare(at, 4, "anih") == 0 && length >= 36) {
                const auto frames = little(data, at + 12, 4), steps = little(data, at + 16, 4);
                return frames && frames <= 120 && steps && steps <= 240 ? L".ani" : nullptr;
            }
            at += 8 + length + (length & 1);
        }
    }
    return nullptr;
}

std::wstring expand(std::wstring path)
{
    if (path.find(L'%') == path.npos) return path;
    const auto length = ExpandEnvironmentStringsW(path.c_str(), nullptr, 0);
    if (!length || length > 32768) return {};
    std::wstring value(length, L'\0');
    if (ExpandEnvironmentStringsW(path.c_str(), value.data(), length) != length) return {};
    value.pop_back();
    return value;
}

bool read_scheme(Scheme &scheme)
{
    HKEY key{};
    if (RegOpenKeyExW(HKEY_CURRENT_USER, cursor_key, 0, KEY_QUERY_VALUE, &key) != ERROR_SUCCESS) return false;
    bool ok = true;
    for (size_t i = 0; i < count; ++i) {
        DWORD size{}, type{};
        auto status = RegQueryValueExW(key, roles[i].key, nullptr, &type, nullptr, &size);
        if (status == ERROR_FILE_NOT_FOUND) continue;
        if (status != ERROR_SUCCESS || (type != REG_SZ && type != REG_EXPAND_SZ) || size > 65536 || size % sizeof(wchar_t)) {ok = false; break;}
        std::wstring value(size / sizeof(wchar_t), L'\0');
        status = RegQueryValueExW(key, roles[i].key, nullptr, &type, reinterpret_cast<BYTE *>(value.data()), &size);
        if (status != ERROR_SUCCESS) {ok = false; break;}
        if (const auto end = value.find(L'\0'); end != value.npos) value.resize(end);
        scheme[i] = {std::move(value), type};
    }
    RegCloseKey(key);
    return ok;
}

bool write_scheme(const Scheme &scheme)
{
    HKEY key{};
    if (RegOpenKeyExW(HKEY_CURRENT_USER, cursor_key, 0, KEY_SET_VALUE, &key) != ERROR_SUCCESS) return false;
    bool ok = true;
    for (size_t i = 0; i < count; ++i) {
        const auto &entry = scheme[i];
        const auto status = entry.type ? RegSetValueExW(key, roles[i].key, 0, entry.type,
            reinterpret_cast<const BYTE *>(entry.value.c_str()), static_cast<DWORD>((entry.value.size()+1)*sizeof(wchar_t))) :
            RegDeleteValueW(key, roles[i].key);
        if (status != ERROR_SUCCESS && !(status == ERROR_FILE_NOT_FOUND && !entry.type)) {ok = false; break;}
    }
    RegCloseKey(key);
    return ok && SystemParametersInfoW(SPI_SETCURSORS, 0, nullptr, SPIF_SENDCHANGE);
}

std::string encode(const Scheme &scheme)
{
    std::string data = "[";
    for (const auto &entry : scheme) {
        if (data.size() > 1) data += ',';
        data += "[" + std::to_string(entry.type) + ',' + json::quoted(entry.value) + ']';
    }
    return data + ']';
}

bool decode(const json::Node &root, Scheme &scheme)
{
    if (root.type != '[' || root.children.size() != count) return false;
    for (size_t i = 0; i < count; ++i) {
        const auto &item = root.children[i];
        int type;
        if (item.type != '[' || item.children.size() != 2 || !number(item.children[0].value(), 0, 2, type) ||
            item.children[1].type != '"') return false;
        scheme[i] = {item.children[1].text, static_cast<DWORD>(type)};
    }
    return true;
}

std::wstring journal_path()
{
    const auto root = storage();
    return root.empty() ? root : root + L"\\pointer-backup.json";
}

bool read_backup(const std::string &data, Scheme &before, Scheme &applied)
{
    json::Node root;
    if (!json::parse(data, root)) return false;
    const auto original = root.get(L"original"), last = root.get(L"applied");
    return original && last && decode(*original, before) && decode(*last, applied);
}

void load(bool reset = false)
{
    if (pointer.loaded && !reset) return;
    pointer.loaded = true;
    Scheme current;
    if (!read_scheme(current)) {pointer.message = L"Windows cursor settings could not be read."; return;}
    for (size_t i = 0; i < count; ++i) pointer.paths[i] = expand(current[i].value);
    pointer.preset = L"Current Windows scheme";
}

std::wstring managed_asset(const std::string &data)
{
    const auto root = storage();
    const auto ext = asset_type(data);
    if (!ext || root.empty()) return {};
    const auto folder = root + L"\\Cursors";
    if (!CreateDirectoryW(folder.c_str(), nullptr) && GetLastError() != ERROR_ALREADY_EXISTS) return {};
    GUID guid{};
    if (FAILED(CoCreateGuid(&guid))) return {};
    wchar_t id[40]{};
    StringFromGUID2(guid, id, ARRAYSIZE(id));
    const auto path = folder + L"\\" + id + ext;
    if (!write_file(path, data)) return {};
    const auto cursor = static_cast<HCURSOR>(LoadImageW(nullptr, path.c_str(), IMAGE_CURSOR, 0, 0, LR_LOADFROMFILE));
    if (!cursor) {DeleteFileW(path.c_str()); return {};}
    DestroyCursor(cursor);
    return path;
}

bool check(const std::wstring &path)
{
    if (path.empty()) return true;
    std::string bytes;
    if (!read_file(path, bytes, maximum_asset) || !asset_type(bytes)) return false;
    const auto cursor = static_cast<HCURSOR>(LoadImageW(nullptr, path.c_str(), IMAGE_CURSOR, 0, 0, LR_LOADFROMFILE));
    return cursor && DestroyCursor(cursor);
}

void stage(HWND owner, size_t index)
{
    const auto source = pick_file(owner, L"Cursor image", L"*.cur;*.ani");
    if (source.empty()) return;
    std::string data;
    const auto dot = source.find_last_of(L'.');
    if (dot == source.npos || !read_file(source, data, maximum_asset)) {
        pointer.message = L"The cursor file is missing or exceeds 2 MiB."; return;
    }
    const auto type = asset_type(data);
    if (!type || lower(source.substr(dot)) != type) {pointer.message = L"The file is not a valid CUR or ANI image."; return;}
    const auto saved = managed_asset(data);
    if (saved.empty()) {pointer.message = L"Windows could not load the selected cursor."; return;}
    pointer.paths[index] = saved;
    pointer.preset = L"Custom";
    pointer.role = index;
    pointer.message = L"Cursor staged. Apply to update Windows.";
}

std::wstring windows_cursors()
{
    wchar_t path[MAX_PATH]{};
    const auto length = GetWindowsDirectoryW(path, ARRAYSIZE(path));
    return length && length < ARRAYSIZE(path) ? std::wstring(path) + L"\\Cursors\\" : L"";
}

void choose_preset(const std::wstring &size)
{
    const auto dir = windows_cursors();
    for (size_t i = 0; i < count; ++i) {
        const std::wstring name(roles[i].asset);
        auto larger = name;
        if (!size.empty()) larger.insert(name.find_last_of(L'.'), size);
        const auto path = dir + larger, base = dir + name;
        pointer.paths[i] = GetFileAttributesW(path.c_str()) != INVALID_FILE_ATTRIBUTES ? path :
            GetFileAttributesW(base.c_str()) != INVALID_FILE_ATTRIBUTES ? base : L"";
    }
    pointer.preset = size == L"_xl" ? L"Windows Aero · Extra large" : size == L"_l" ? L"Windows Aero · Large" : L"Windows Aero";
    pointer.role = 0;
    pointer.message = L"Scheme staged. Apply to update Windows.";
}

void apply()
{
    Scheme current{}, original{}, last{}, next{};
    if (!read_scheme(current)) {pointer.message = L"Could not read the current cursors."; return;}
    for (size_t i = 0; i < count; ++i) {
        const auto &path = pointer.paths[i];
        if (path == expand(current[i].value)) {next[i] = current[i]; continue;}
        if (!check(path)) {pointer.message = std::wstring(roles[i].title) + L" has an invalid or missing file."; return;}
        next[i] = {path, REG_SZ};
    }
    if (next == current) {pointer.message = L"There are no pointer changes to apply."; return;}
    const auto journal = journal_path();
    std::string previous;
    if (journal.empty()) {pointer.message = L"Could not open the pointer backup location."; return;}
    if (read_file(journal, previous)) {
        if (!read_backup(previous, original, last) || current != last) {
            pointer.message = L"Windows cursors changed elsewhere. DexAura kept the original backup."; return;
        }
    } else original = current;
    if (!write_file(journal, "{\"original\":" + encode(original) + ",\"applied\":" + encode(next) + "}")) {
        pointer.message = L"Could not back up the original Windows cursors."; return;
    }
    if (!write_scheme(next)) {
        if (write_scheme(current)) {
            if (previous.empty()) DeleteFileW(journal.c_str()); else write_file(journal, previous);
        }
        pointer.message = L"Windows could not apply this cursor scheme.";
        return;
    }
    pointer.message = L"Applied to Windows. The original cursor scheme is backed up.";
}

void restore()
{
    const auto journal = journal_path();
    std::string data;
    Scheme original{}, last{}, current{};
    if (!read_file(journal, data) || !read_backup(data, original, last)) {
        pointer.message = L"There is no DexAura cursor change to restore."; return;
    }
    if (!read_scheme(current) || current != last) {
        pointer.message = L"Windows cursors changed elsewhere. DexAura retained the original backup."; return;
    }
    if (!write_scheme(original)) {write_scheme(current); pointer.message = L"Could not restore the original cursors."; return;}
    DeleteFileW(journal.c_str());
    load(true);
    pointer.message = L"Original Windows cursors restored.";
}

std::string base64(const std::string &data)
{
    DWORD size{};
    if (!CryptBinaryToStringA(reinterpret_cast<const BYTE *>(data.data()), static_cast<DWORD>(data.size()),
            CRYPT_STRING_BASE64 | CRYPT_STRING_NOCRLF, nullptr, &size) || !size) return {};
    std::string result(size, '\0');
    if (!CryptBinaryToStringA(reinterpret_cast<const BYTE *>(data.data()), static_cast<DWORD>(data.size()),
            CRYPT_STRING_BASE64 | CRYPT_STRING_NOCRLF, result.data(), &size)) return {};
    result.resize(size);
    return result;
}

void export_pack(HWND owner)
{
    std::string output = "{\"format\":\"DexAura cursor profile 1\",\"cursors\":{";
    for (size_t i = 0; i < count; ++i) {
        const auto &path = pointer.paths[i];
        std::string data;
        if (!path.empty() && (!read_file(path, data, maximum_asset) || !asset_type(data))) {
            pointer.message = std::wstring(roles[i].title) + L" has an invalid or missing file."; return;
        }
        const auto encoded = path.empty() ? "null" : '"' + base64(data) + '"';
        if (encoded == "\"\"") {pointer.message = L"Could not encode the cursor file."; return;}
        if (i) output += ',';
        output += json::quoted(roles[i].key) + ':' + encoded;
    }
    const auto path = pick_file(owner, L"DexAura cursor profile", L"*.json", L"json", true);
    if (!path.empty()) pointer.message = write_file(path, output + "}}") ? L"Portable cursor profile saved." : L"Could not save the cursor profile.";
}

void import_pack(HWND owner)
{
    const auto path = pick_file(owner, L"DexAura cursor profile", L"*.json");
    if (path.empty()) return;
    std::string data;
    json::Node root;
    if (!read_file(path, data, 48 * 1024 * 1024) || !json::parse(data, root)) {
        pointer.message = L"The cursor pack is invalid or too large."; return;
    }
    const auto format = root.get(L"format"), cursors = root.get(L"cursors");
    const auto name = format ? format->value() : std::wstring{};
    if ((name != L"DexAura cursor profile 1" && name != L"NetMeter cursor profile 1") ||
        !cursors || cursors->type != '{') {
        pointer.message = L"Choose a DexAura cursor profile with embedded CUR or ANI files."; return;
    }
    Paths next{};
    for (size_t i = 0; i < count; ++i) {
        const auto value = cursors->get(roles[i].key);
        if (value && value->type == 'n') continue;
        const auto encoded = value && value->type == '"' ? utf8(value->text) : std::string{};
        DWORD bytes{};
        if (!encoded.empty() && CryptStringToBinaryA(encoded.data(), static_cast<DWORD>(encoded.size()),
                CRYPT_STRING_BASE64 | CRYPT_STRING_STRICT, nullptr, &bytes, nullptr, nullptr) && bytes <= maximum_asset) {
            std::string asset(bytes, '\0');
            if (CryptStringToBinaryA(encoded.data(), static_cast<DWORD>(encoded.size()), CRYPT_STRING_BASE64 | CRYPT_STRING_STRICT,
                reinterpret_cast<BYTE *>(asset.data()), &bytes, nullptr, nullptr)) next[i] = managed_asset(asset);
        }
        if (next[i].empty()) {
            for (const auto &temporary : next) if (!temporary.empty()) DeleteFileW(temporary.c_str());
            pointer.message = std::wstring(L"The pack has an invalid cursor for ") + roles[i].title + L".";
            return;
        }
    }
    pointer.paths = std::move(next);
    pointer.preset = L"Imported cursor profile";
    pointer.role = 0;
    pointer.message = L"Profile loaded. Apply to update Windows.";
}
}

HCURSOR pointer_preview(const std::wstring &path)
{
    if (image.key != path) {
        close_pointer_preview();
        image.key = path;
        if (!path.empty()) image.handle = static_cast<HCURSOR>(LoadImageW(nullptr, path.c_str(), IMAGE_CURSOR, 0, 0, LR_LOADFROMFILE));
    }
    return image.handle ? image.handle : LoadCursorW(nullptr, MAKEINTRESOURCEW(roles[pointer.role].fallback));
}

void close_pointer_preview()
{
    if (image.handle) DestroyCursor(image.handle);
    image = {};
}

Page pointer_page()
{
    load();
    Page page;
    page.title = L"Mouse Pointer";
    page.description = L"Preview and apply cursor schemes for this Windows account.";
    page.message = pointer.message;
    page.preview.title = roles[pointer.role].title;
    page.preview.pointer_path = pointer.paths[pointer.role];
    if (const auto &path = page.preview.pointer_path; path.size() >= 4 && lower(path.substr(path.size() - 4)) == L".ani") {
        std::string data;
        if (read_file(path, data, maximum_asset) && asset_type(data)) {
            for (size_t at = 12; at + 8 <= data.size();) {
                const auto length = little(data, at + 4, 4);
                if (length > data.size() - at - 8) break;
                if (data.compare(at, 4, "anih") == 0 && length >= 36) {
                    page.preview.pointer_frames = little(data, at + 16, 4);
                    page.preview.pointer_interval = std::clamp(little(data, at + 36, 4), 3u, 60u) * 1000 / 60;
                    break;
                }
                at += 8 + length + (length & 1);
            }
        }
    }
    page.groups = {{L"SCHEME", {
        selection(L"Windows cursor scheme", pointer.preset, {{L"Windows Aero",L""},{L"Windows Aero · Large",L"_l"},
            {L"Windows Aero · Extra large",L"_xl"}}, choose_preset),
        action(L"Apply pointer scheme", L"Update Windows", [](HWND) {apply();}, true),
        action(L"Pointer size and color", L"Windows Accessibility", [](HWND w) {open_uri(w, L"ms-settings:easeofaccess-mousepointer");})}},
        {L"CURSOR STATES", {}},
        {L"PROFILES & RESTORE", {
            action(L"Open cursor profile", L"DexAura JSON pack", import_pack),
            action(L"Save cursor profile", L"Portable JSON pack", export_pack),
            action(L"Discard staged edits", L"Read the current Windows scheme", [](HWND) {load(true); pointer.message.clear();}),
            action(L"Restore original Windows cursors", L"DexAura backup", [](HWND) {restore();})}}};
    for (size_t i = 0; i < count; ++i) {
        const auto &path = pointer.paths[i];
        const auto start = path.find_last_of(L"\\/");
        page.groups[1].rows.push_back(action(roles[i].title, path.empty() ? L"Windows default" : path.substr(start + 1),
            [i](HWND owner) {pointer.role = i; stage(owner, i);}));
    }
    std::vector<Choice> states;
    for (size_t i = 0; i < count; ++i) states.push_back({roles[i].title, std::to_wstring(i)});
    page.groups[0].rows.insert(page.groups[0].rows.begin() + 1,
        selection(L"Preview cursor state", roles[pointer.role].title, std::move(states), [](std::wstring value) {
            int index;
            if (number(value, 0, count - 1, index)) pointer.role = static_cast<size_t>(index);
        }));
    return page;
}
}
