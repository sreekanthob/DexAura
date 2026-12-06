#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include "Customization.h"
#include "CustomizationJson.h"
#include <shlobj.h>
#include <shellapi.h>
#include <algorithm>
#include <map>

namespace customize {
namespace {
using json::Node;
struct Profile { std::wstring id, name; };
struct Scheme { std::wstring name; std::string data; };
struct Terminal {
    std::wstring path, message, profile, sample = L"Get-ChildItem";
    std::string original;
    Node root;
    std::vector<Profile> profiles;
    std::map<std::wstring, std::string> global, appearance, font;
    Scheme imported;
    bool loaded = false;
} terminal;
constexpr const wchar_t *scheme_colors[]{L"background", L"foreground", L"cursorColor", L"selectionBackground",
    L"black", L"blue", L"cyan", L"green", L"purple", L"red", L"white", L"yellow", L"brightBlack",
    L"brightBlue", L"brightCyan", L"brightGreen", L"brightPurple", L"brightRed", L"brightWhite", L"brightYellow"};

std::wstring terminal_path()
{
    PWSTR location{};
    if (FAILED(SHGetKnownFolderPath(FOLDERID_LocalAppData, 0, nullptr, &location))) return {};
    const std::wstring root(location);
    CoTaskMemFree(location);
    for (const auto suffix : {L"\\Packages\\Microsoft.WindowsTerminal_8wekyb3d8bbwe\\LocalState\\settings.json",
            L"\\Packages\\Microsoft.WindowsTerminalPreview_8wekyb3d8bbwe\\LocalState\\settings.json",
            L"\\Microsoft\\Windows Terminal\\settings.json"}) {
        const auto path = root + suffix;
        const auto attributes = GetFileAttributesW(path.c_str());
        if (attributes != INVALID_FILE_ATTRIBUTES && !(attributes & FILE_ATTRIBUTE_DIRECTORY)) return path;
    }
    return {};
}

const Node &get(const Node &object, std::wstring_view name)
{
    static const Node empty;
    const auto property = object.get(name);
    return property ? *property : empty;
}

const Node *find_profile(const Node &root, const std::wstring &profile)
{
    for (const auto &item : get(get(root, L"profiles"), L"list").children)
        if (get(item, L"guid").value() == profile) return &item;
    return nullptr;
}

void load(bool clear = false)
{
    if (terminal.loaded && !clear) return;
    terminal.loaded = true;
    terminal.global.clear(); terminal.appearance.clear(); terminal.font.clear();
    terminal.imported = {};
    terminal.path = terminal_path();
    terminal.profiles.clear();
    terminal.profile.clear();
    terminal.original.clear();
    terminal.root = {};
    if (terminal.path.empty() || !read_file(terminal.path, terminal.original) ||
        !json::parse(terminal.original, terminal.root) || terminal.root.type != '{') return;
    const auto &profiles = get(get(terminal.root, L"profiles"), L"list");
    for (const auto &item : profiles.children) {
        const auto id = get(item, L"guid").value();
        auto name = get(item, L"name").value();
        if (id.empty() || name.empty() || get(item, L"hidden").value() == L"true") continue;
        if (std::any_of(terminal.profiles.begin(), terminal.profiles.end(), [&](auto &p) { return p.name == name; }))
            name += L" · " + id.substr(1, 6);
        terminal.profiles.push_back({id, name});
    }
    const auto selected = get(terminal.root, L"defaultProfile").value();
    for (const auto &p : terminal.profiles)
        if (lower(p.id) == lower(selected) || p.name == selected) { terminal.profile = p.id; break; }
    if (terminal.profile.empty() && !terminal.profiles.empty()) terminal.profile = terminal.profiles.front().id;
}

std::wstring read_value(const std::map<std::wstring, std::string> &edits, const Node *specific,
                        const Node &defaults, const std::wstring &name, const std::wstring &fallback)
{
    Node next;
    if (const auto edited = edits.find(name); edited != edits.end() && json::parse(edited->second, next))
        return next.value(fallback);
    const auto existing = specific ? specific->get(name) : nullptr;
    auto value = existing ? existing->value() : std::wstring{};
    if (!value.empty()) return value;
    const auto &inherited = get(defaults, name);
    return inherited.value(fallback);
}

std::wstring profile_value(const std::wstring &name, const std::wstring &fallback, bool font = false)
{
    const auto active = find_profile(terminal.root, terminal.profile);
    const auto &defaults = get(get(terminal.root, L"profiles"), L"defaults");
    return font ? read_value(terminal.font, active ? &get(*active, L"font") : nullptr, get(defaults, L"font"), name, fallback) :
        read_value(terminal.appearance, active, defaults, name, fallback);
}

std::wstring global_value(const std::wstring &name, const std::wstring &fallback)
{
    return read_value(terminal.global, &terminal.root, {}, name, fallback);
}

std::wstring scheme_name()
{
    const auto flat = profile_value(L"colorScheme", L"");
    if (!flat.empty()) return flat;
    const auto active = find_profile(terminal.root, terminal.profile);
    const auto &defaults = get(get(terminal.root, L"profiles"), L"defaults");
    const auto &scheme = active && active->get(L"colorScheme") ? get(*active, L"colorScheme") : get(defaults, L"colorScheme");
    DWORD windows_light = 1, length = sizeof(windows_light);
    RegGetValueW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize",
        L"AppsUseLightTheme", RRF_RT_REG_DWORD, nullptr, &windows_light, &length);
    const bool light = global_value(L"theme", L"system") == L"light" ||
        (global_value(L"theme", L"system") == L"system" && windows_light);
    return get(scheme, light ? L"light" : L"dark").value(L"Campbell");
}

std::vector<Choice> schemes()
{
    std::vector<Choice> options;
    for (const auto name : {L"Campbell", L"Campbell Powershell", L"One Half Light", L"One Half Dark", L"Vintage", L"Solarized Light",
            L"Solarized Dark", L"Tango Light", L"Tango Dark"}) options.push_back({name, name});
    for (const auto &item : get(terminal.root, L"schemes").children) {
        const auto name = get(item, L"name").value();
        if (!name.empty() && std::none_of(options.begin(), options.end(), [&](const auto &c) {return c.value == name;}))
            options.push_back({name, name});
    }
    if (!terminal.imported.name.empty()) options.push_back({terminal.imported.name, terminal.imported.name});
    return options;
}

std::wstring journal(const wchar_t *suffix)
{
    const auto root = storage();
    if (root.empty() || terminal.path.empty()) return {};
    const auto kind = terminal.path.find(L"WindowsTerminalPreview_") != std::wstring::npos ? L"preview" :
        terminal.path.find(L"WindowsTerminal_") != std::wstring::npos ? L"stable" : L"unpackaged";
    return root + L"\\terminal-" + kind + suffix;
}

bool patch_settings(std::string &data)
{
    Node root;
    for (const auto &[name, value] : terminal.global) {
        if (!json::parse(data, root) || !json::set(data, root, name, value)) return false;
    }
    if (!terminal.imported.data.empty()) {
        if (!json::parse(data, root)) return false;
        const auto &items = get(root, L"schemes");
        if (!items.type) {
            if (!json::set(data, root, L"schemes", "[" + terminal.imported.data + "]")) return false;
        } else if (!json::append(data, items, terminal.imported.data)) return false;
    }
    for (const auto &[name, value] : terminal.appearance) {
        if (!json::parse(data, root)) return false;
        const auto profile = find_profile(root, terminal.profile);
        if (!profile || !json::set(data, *profile, name, value)) return false;
    }
    for (const auto &[name, value] : terminal.font) {
        if (!json::parse(data, root)) return false;
        const auto profile = find_profile(root, terminal.profile);
        if (!profile) return false;
        const auto existing = profile->get(L"font");
        if (existing && existing->type == '{') {
            if (!json::set(data, *existing, name, value)) return false;
        } else if (!json::set(data, *profile, L"font", "{" + json::quoted(name) + ":" + value + "}")) return false;
    }
    return json::parse(data, root);
}

void apply()
{
    auto next = terminal.original;
    std::string current;
    if (!read_file(terminal.path, current) || current != terminal.original) {
        terminal.message = L"Terminal settings changed elsewhere. Reload before applying.";
        return;
    }
    if (!patch_settings(next)) { terminal.message = L"This profile could not be updated."; return; }
    if (next == current) { terminal.message = L"There are no changes to apply."; return; }
    const auto backup = journal(L".original.jsonc"), applied = journal(L".applied.jsonc");
    if (backup.empty() || applied.empty()) { terminal.message = L"Could not open the backup location."; return; }
    if (GetFileAttributesW(backup.c_str()) == INVALID_FILE_ATTRIBUTES && !write_file(backup, current)) {
        terminal.message = L"Could not back up Terminal settings."; return;
    }
    std::string last;
    const bool had_last = read_file(applied, last);
    if (!write_file(applied, next) || !write_file(terminal.path, next)) {
        if (had_last) write_file(applied, last); else DeleteFileW(applied.c_str());
        terminal.message = L"Could not write Terminal settings."; return;
    }
    load(true);
    terminal.message = L"Applied to Windows Terminal. Open a new window to check launch settings.";
}

void restore()
{
    std::string before, applied, current;
    const auto backup = journal(L".original.jsonc"), last = journal(L".applied.jsonc");
    if (!read_file(backup, before) || !read_file(last, applied)) {
        terminal.message = L"There is no DexAura Terminal change to restore."; return;
    }
    if (!read_file(terminal.path, current) || current != applied) {
        terminal.message = L"Terminal changed elsewhere. The original backup was retained."; return;
    }
    if (!write_file(terminal.path, before)) { terminal.message = L"Could not restore Terminal settings."; return; }
    DeleteFileW(last.c_str());
    DeleteFileW(backup.c_str());
    load(true);
    terminal.message = L"Original Windows Terminal settings restored.";
}

std::wstring unique_scheme(std::wstring name)
{
    const auto all = schemes();
    const auto base = name;
    for (int i = 2; std::any_of(all.begin(), all.end(), [&](const auto &item) {return lower(item.value) == lower(name);}); ++i)
        name = base + L" (" + std::to_wstring(i) + L")";
    return name;
}

void import_scheme(HWND owner)
{
    const auto path = pick_file(owner, L"Terminal color scheme", L"*.json;*.jsonc");
    if (path.empty()) return;
    std::string file;
    Node root;
    if (!read_file(path, file, 64 * 1024) || !json::parse(file, root) || root.type != '{') {
        terminal.message = L"This file is not a Windows Terminal color scheme."; return;
    }
    const auto name = get(root, L"name").value();
    if (name.empty() || name.size() > 80) { terminal.message = L"Enter a scheme name of up to 80 characters in the file."; return; }
    const auto distinct = unique_scheme(name);
    std::string scheme = "{\"name\":" + json::quoted(distinct);
    for (const auto key : scheme_colors) {
        const auto color = get(root, key).value();
        if (rgb(color, 0x1000000u) > 0xffffffu) {
            terminal.message = L"The scheme needs a six-digit hex color for every Terminal palette entry."; return;
        }
        scheme += ',' + json::quoted(key) + ':' + json::quoted(color);
    }
    terminal.imported = {distinct, scheme + '}'};
    terminal.appearance[L"colorScheme"] = json::quoted(distinct);
    terminal.message = L"Scheme staged. Apply to add it to Windows Terminal.";
}

void export_scheme(HWND owner)
{
    const auto name = scheme_name();
    std::string output = terminal.imported.name == name ? terminal.imported.data : "";
    for (const auto &item : get(terminal.root, L"schemes").children)
        if (get(item, L"name").value() == name) { output = terminal.original.substr(item.begin, item.end - item.begin); break; }
    if (output.empty()) { terminal.message = L"Choose a custom scheme to export. Windows Terminal bundles its built-in palettes."; return; }
    const auto path = pick_file(owner, L"Terminal color scheme", L"*.json", L"json", true);
    if (!path.empty()) terminal.message = write_file(path, output) ? L"Color scheme exported." : L"Could not save the color scheme.";
}

void preset(const std::wstring &name)
{
    const bool light = name == L"Light", glass = name == L"Acrylic" || name == L"Transparent";
    terminal.global[L"theme"] = json::quoted(light ? L"light" : L"dark");
    terminal.appearance[L"colorScheme"] = json::quoted(light ? L"One Half Light" : L"One Half Dark");
    terminal.appearance[L"background"] = "null";
    terminal.appearance[L"foreground"] = "null";
    terminal.appearance[L"cursorColor"] = "null";
    terminal.appearance[L"opacity"] = glass ? "78" : "100";
    terminal.appearance[L"useAcrylic"] = name == L"Acrylic" ? "true" : "false";
}
}

Page terminal_page()
{
    load();
    Page page;
    page.title = L"Terminal";
    page.description = L"Customize the real Windows Terminal. Appearance applies to the selected default profile.";
    page.message = terminal.message;
    if (terminal.profile.empty()) {
        page.groups = {{L"Windows Terminal", {
            action(L"Open Windows Terminal", L"Detect profiles after its first launch", [](HWND w) {open_uri(w, L"wt.exe");}),
            action(L"Reload settings", L"", [](HWND) {load(true);})}}};
        if (page.message.empty()) page.message = L"No editable Terminal profile was found.";
        return page;
    }
    const auto color_scheme = scheme_name();
    const bool light = color_scheme.find(L"Light") != std::wstring::npos;
    unsigned background = light ? 0xfafafa : 0x282c34, ink = light ? 0x383a42 : 0xabb2bf;
    Node imported;
    const auto match = [&](const Node &n) {
        if (get(n, L"name").value() == color_scheme) {
            background = rgb(get(n, L"background").value(), background);
            ink = rgb(get(n, L"foreground").value(), ink);
        }
    };
    for (const auto &n : get(terminal.root, L"schemes").children) match(n);
    if (!terminal.imported.data.empty() && json::parse(terminal.imported.data, imported)) match(imported);
    auto &preview = page.preview;
    preview.title = L"Profile preview";
    preview.text = terminal.sample;
    preview.face = profile_value(L"face", L"Cascadia Mono", true);
    preview.size = 12;
    preview.line_height = 120;
    number(profile_value(L"size", L"12", true), 6, 72, preview.size);
    const auto spacing = profile_value(L"cellHeight", L"120%", true);
    if (spacing.back() == L'%') number(spacing.substr(0, spacing.size() - 1), 75, 250, preview.line_height);
    const auto weight = profile_value(L"weight", L"400", true);
    if (!number(weight, 100, 900, preview.weight)) {
        const std::map<std::wstring, int> weights{{L"thin",100},{L"extra-light",200},{L"light",300},{L"medium",500},
            {L"semi-bold",600},{L"bold",700},{L"extra-bold",800},{L"black",900}};
        if (const auto found = weights.find(weight); found != weights.end()) preview.weight = found->second;
    }
    preview.background = rgb(profile_value(L"background", L""), background);
    preview.ink = rgb(profile_value(L"foreground", L""), ink);
    preview.accent = light ? 0x23663e : 0x8ce0b2;
    preview.cursor_color = rgb(profile_value(L"cursorColor", L""), preview.ink);
    preview.cursor_shape = profile_value(L"cursorShape", L"bar");
    preview.blink = profile_value(L"cursorBlinking", L"true") == L"true";
    number(profile_value(L"cursorHeight", L"25"), 1, 100, preview.cursor_height);
    number(profile_value(L"opacity", L"100"), 0, 100, preview.opacity);
    const bool acrylic = profile_value(L"useAcrylic", L"false") == L"true";
    std::vector<Choice> profiles;
    std::wstring profile_name;
    for (const auto &p : terminal.profiles) {
        profiles.push_back({p.name, p.id});
        if (p.id == terminal.profile) profile_name = p.name;
    }
    auto &appearance = terminal.appearance;
    auto &font = terminal.font;
    auto &global = terminal.global;
    const auto pick = [](const wchar_t *label, const std::wstring &value, std::vector<Choice> choices,
                         auto &edits, const wchar_t *key, bool raw = false) {
        for (const auto &c : choices) if (c.value == value)
            return selection(label, c.label, std::move(choices), [&edits, key, raw](std::wstring v) {edits[key] = raw ? utf8(v) : json::quoted(v);});
        return selection(label, value, std::move(choices), [&edits, key, raw](std::wstring v) {edits[key] = raw ? utf8(v) : json::quoted(v);});
    };
    const auto numeric = [](const wchar_t *label, std::wstring current, auto &edits, const wchar_t *key, int low, int high,
                            bool percent = false) {
        return input(label, std::move(current), [&edits, key, low, high, percent](std::wstring value) {
            if (percent && !value.empty() && value.back() == L'%') value.pop_back();
            int n;
            if (!number(value, low, high, n)) { terminal.message = L"Enter a value from " + std::to_wstring(low) + L" to " + std::to_wstring(high) + L"."; return; }
            edits[key] = percent ? json::quoted(std::to_wstring(n) + L"%") : std::to_string(n);
            terminal.message.clear();
        });
    };
    const auto color = [&](const wchar_t *label, const wchar_t *key) {
        return input(label, profile_value(key, L""), [key](const std::wstring &value) {
            if (!value.empty() && rgb(value, 0x1000000) > 0xffffff) {
                terminal.message = L"Enter a color such as #1F2633, or clear the field to use the scheme color."; return;
            }
            terminal.appearance[key] = value.empty() ? "null" : json::quoted(value);
            terminal.message.clear();
        });
    };
    const std::vector<Choice> yes_no{{L"Off",L"false"},{L"On",L"true"}};
    page.groups = {
        {L"PROFILE", {
            selection(L"Default profile", profile_name, std::move(profiles), [](std::wstring id) {
                if (terminal.profile == id) return;
                if (!terminal.appearance.empty() || !terminal.font.empty()) {
                    terminal.message = L"Apply or discard the current profile edits before switching profiles."; return;
                }
                terminal.profile = id; terminal.global[L"defaultProfile"] = json::quoted(id); terminal.message.clear();
            }),
            action(L"Apply to Windows Terminal", L"Save staged changes", [](HWND) {apply();}, true),
            action(L"Open real Terminal", L"New window", [](HWND w) {
                const auto result = ShellExecuteW(w, L"open", L"wt.exe", L"-w new", nullptr, SW_SHOWNORMAL);
                if (reinterpret_cast<INT_PTR>(result) <= 32) terminal.message = L"Windows Terminal could not be opened.";
            })}},
        {L"APPEARANCE", {
            selection(L"Appearance preset", L"Choose…", {{L"Light",L"Light"},{L"Dark",L"Dark"},
                {L"Transparent",L"Transparent"},{L"Acrylic blur",L"Acrylic"}}, preset),
            pick(L"Color scheme", color_scheme, schemes(), appearance, L"colorScheme"),
            pick(L"Window theme", global_value(L"theme",L"system"), {{L"Follow Windows",L"system"},{L"Light",L"light"},
                {L"Dark",L"dark"}}, global, L"theme"),
            color(L"Background color · hex", L"background"), color(L"Text color · hex", L"foreground"),
            numeric(L"Opacity · percent", std::to_wstring(preview.opacity), appearance, L"opacity", 0, 100),
            pick(L"Blur · native acrylic", acrylic ? L"true" : L"false", yes_no, appearance, L"useAcrylic", true)}},
        {L"TYPOGRAPHY", {
            input(L"Font family", preview.face, [](std::wstring name) {if (!name.empty() && name.size() <= 100) terminal.font[L"face"] = json::quoted(name);}),
            numeric(L"Font size · points", std::to_wstring(preview.size), font, L"size", 6, 72),
            numeric(L"Font weight · 100–900", std::to_wstring(preview.weight), font, L"weight", 100, 900),
            numeric(L"Line height · percent", spacing, font, L"cellHeight", 75, 250, true),
            input(L"Preview command", terminal.sample, [](std::wstring sample) {terminal.sample = std::move(sample);})}},
        {L"CURSOR", {
            pick(L"Shape", preview.cursor_shape, {{L"Bar",L"bar"},{L"Vintage",L"vintage"},{L"Underline",L"underscore"},
                {L"Double underline",L"doubleUnderscore"},{L"Filled box",L"filledBox"},{L"Outline box",L"emptyBox"}}, appearance, L"cursorShape"),
            numeric(L"Vintage cursor height · percent", std::to_wstring(preview.cursor_height), appearance, L"cursorHeight", 1, 100),
            color(L"Cursor color · hex", L"cursorColor"),
            {L"Blinking", L"Controlled by Terminal and the running shell", {}, {}}}},
        {L"LAUNCH", {
            pick(L"Launch mode", global_value(L"launchMode",L"default"), {{L"Window",L"default"},{L"Maximized",L"maximized"},
                {L"Full screen",L"fullscreen"},{L"Focus",L"focus"},{L"Maximized focus",L"maximizedFocus"}}, global, L"launchMode"),
            pick(L"New session", global_value(L"firstWindowPreference",L"defaultProfile"), {{L"Default profile",L"defaultProfile"},
                {L"Restore previous layout",L"persistedWindowLayout"}}, global, L"firstWindowPreference"),
            pick(L"New invocation", global_value(L"windowingBehavior",L"useNew"), {{L"New window",L"useNew"},{L"Reuse window",L"useExisting"},
                {L"Reuse across desktops",L"useAnyExisting"}}, global, L"windowingBehavior"),
            numeric(L"Initial columns", global_value(L"initialCols",L"120"), global, L"initialCols", 10, 500),
            numeric(L"Initial rows", global_value(L"initialRows",L"30"), global, L"initialRows", 5, 300),
            input(L"Initial position · x,y", global_value(L"initialPosition",L","), [](std::wstring value) {
                const auto comma = value.find(L',');
                int n;
                if (comma == value.npos || (comma && !number(value.substr(0, comma), -32768, 32767, n)) ||
                    (comma + 1 < value.size() && !number(value.substr(comma + 1), -32768, 32767, n))) {
                    terminal.message = L"Use x,y coordinates, or a comma to let Windows choose."; return;
                }
                terminal.global[L"initialPosition"] = json::quoted(value);
            }),
            pick(L"Center on launch", global_value(L"centerOnLaunch",L"false"), yes_no, global, L"centerOnLaunch", true),
            pick(L"Start at sign-in", global_value(L"startOnUserLogin",L"false"), yes_no, global, L"startOnUserLogin", true)}},
        {L"COLOR SCHEMES & RESTORE", {
            action(L"Import color scheme", L"JSON", import_scheme), action(L"Export custom scheme", L"JSON", export_scheme),
            action(L"Discard staged edits and reload", L"", [](HWND) {load(true); terminal.message = L"Reloaded Windows Terminal settings.";}),
            action(L"Restore original Terminal settings", L"DexAura backup", [](HWND) {restore();})}}
    };
    return page;
}
}
