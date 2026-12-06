#pragma once
#include <windows.h>
#include <functional>
#include <string>
#include <vector>

namespace customize {
enum class Section { terminal, pointer, fonts };
struct Choice { std::wstring label, value; };
struct Row {
    std::wstring label, value;
    std::vector<Choice> choices;
    std::function<void(HWND, const std::wstring &)> run;
    bool input = false, prominent = false;
};
struct Group { std::wstring title; std::vector<Row> rows; };
struct Preview {
    std::wstring title, text, face;
    unsigned background = 0, ink = 0, accent = 0;
    int weight = 400, size = 16, line_height = 0, opacity = 100;
    std::wstring cursor_shape, pointer_path;
    unsigned cursor_color = 0;
    int cursor_height = 25;
    unsigned pointer_frames = 1, pointer_interval = 100;
    bool blink = false;
};
struct Page {
    std::wstring title, description, message;
    Preview preview;
    std::vector<Group> groups;
};

Page terminal_page();
Page pointer_page();
Page font_page();
void close_pointer_preview();
HCURSOR pointer_preview(const std::wstring &path);

Row action(std::wstring label, std::wstring value, std::function<void(HWND)> run, bool prominent = false);
Row input(std::wstring label, std::wstring value, std::function<void(std::wstring)> set);
Row selection(std::wstring label, std::wstring value, std::vector<Choice> choices,
              std::function<void(std::wstring)> set);
void activate(HWND owner, const Row &row, POINT screen);
std::wstring pick_file(HWND owner, const wchar_t *title, const wchar_t *patterns, const wchar_t *ext = nullptr,
                       bool save = false);
std::wstring pick_folder(HWND owner, const wchar_t *title);
std::wstring storage();
bool read_file(const std::wstring &path, std::string &data, size_t maximum = 8 * 1024 * 1024);
bool write_file(const std::wstring &path, const std::string &data);
std::wstring wide(const std::string &data);
std::string utf8(const std::wstring &text);
unsigned rgb(const std::wstring &value, unsigned fallback);
bool number(const std::wstring &value, int minimum, int maximum, int &result);
std::wstring lower(std::wstring value);
bool open_uri(HWND owner, const wchar_t *uri);
}
