#pragma once
#include <string>
#include <string_view>
#include <vector>

namespace customize::json {
struct Node {
    size_t begin{}, end{};
    char type{};
    std::wstring key, text;
    std::vector<Node> children;
    const Node *get(std::wstring_view name) const;
    std::wstring value(std::wstring_view fallback = {}) const;
};
bool parse(const std::string &source, Node &root);
std::string quoted(std::wstring_view text);
bool set(std::string &source, const Node &object, std::wstring_view key, const std::string &value);
bool append(std::string &source, const Node &array, const std::string &value);
}
