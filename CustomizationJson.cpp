#include "CustomizationJson.h"
#include "Customization.h"
#include <algorithm>

namespace customize::json {
namespace {
struct Reader {
    const std::string &input;
    size_t at{};
    bool valid = true;

    char peek() const { return at < input.size() ? input[at] : '\0'; }
    bool take(char c) { if (peek() != c) return false; ++at; return true; }
    void blanks()
    {
        for (;;) {
            while (peek() == ' ' || peek() == '\t' || peek() == '\r' || peek() == '\n') ++at;
            if (input.compare(at, 2, "//") == 0) {
                at += 2;
                while (at < input.size() && peek() != '\n') ++at;
            } else if (input.compare(at, 2, "/*") == 0) {
                const auto end = input.find("*/", at + 2);
                if (end == std::string::npos) { valid = false; return; }
                at = end + 2;
            } else return;
        }
    }

    bool string(std::wstring &result)
    {
        if (!take('"')) return false;
        while (at < input.size()) {
            const size_t start = at;
            while (at < input.size() && peek() != '"' && peek() != '\\' && static_cast<unsigned char>(peek()) >= 32) ++at;
            if (at != start) {
                const auto decoded = wide(input.substr(start, at - start));
                if (decoded.empty()) return false;
                result += decoded;
            }
            if (take('"')) return true;
            if (!take('\\') || at == input.size()) return false;
            switch (input[at++]) {
            case '"': result += L'"'; break;
            case '\\': result += L'\\'; break;
            case '/': result += L'/'; break;
            case 'b': result += L'\b'; break;
            case 'f': result += L'\f'; break;
            case 'r': result += L'\r'; break;
            case 'n': result += L'\n'; break;
            case 't': result += L'\t'; break;
            case 'u': {
                wchar_t value{};
                for (int i = 0; i < 4; ++i) {
                    if (at == input.size()) return false;
                    const char ch = input[at++];
                    const int hex = ch >= '0' && ch <= '9' ? ch - '0' : ch >= 'a' && ch <= 'f' ? ch - 'a' + 10 :
                        ch >= 'A' && ch <= 'F' ? ch - 'A' + 10 : -1;
                    if (hex < 0) return false;
                    value = static_cast<wchar_t>((value << 4) | hex);
                }
                result += value;
                break;
            }
            default: return false;
            }
        }
        return false;
    }

    bool digits()
    {
        const auto start = at;
        while (peek() >= '0' && peek() <= '9') ++at;
        return at != start;
    }

    bool node(Node &out, int depth)
    {
        blanks();
        if (!valid || depth == 64 || at == input.size()) return false;
        out.begin = at;
        out.type = peek();
        if (out.type == '{' || out.type == '[') {
            const auto close = out.type == '{' ? '}' : ']';
            ++at;
            blanks();
            while (!take(close)) {
                Node item;
                if (out.type == '{') {
                    if (!string(item.key)) return false;
                    blanks();
                    if (!take(':')) return false;
                }
                if (!node(item, depth + 1)) return false;
                out.children.push_back(std::move(item));
                blanks();
                if (take(close)) break;
                if (!take(',')) return false;
                blanks();
            }
        } else if (out.type == '"') {
            if (!string(out.text)) return false;
        } else {
            if (input.compare(at, 4, "true") == 0 || input.compare(at, 4, "null") == 0) at += 4;
            else if (input.compare(at, 5, "false") == 0) at += 5;
            else {
                take('-');
                if (!take('0') && !digits()) return false;
                if (take('.') && !digits()) return false;
                if (take('e') || take('E')) {
                    if (!take('+')) take('-');
                    if (!digits()) return false;
                }
            }
            out.text = wide(input.substr(out.begin, at - out.begin));
        }
        out.end = at;
        return valid;
    }
};

bool insert(std::string &source, const Node &container, const std::string &value)
{
    if (container.end > source.size() || container.begin >= container.end) return false;
    // Insert before the first key or item. Existing comments, trailing commas and layout stay intact.
    source.insert(container.begin + 1, "\n    " + value + (container.children.empty() ? "\n" : ",\n"));
    return true;
}
}

const Node *Node::get(std::wstring_view name) const
{
    if (type != '{') return nullptr;
    const auto found = std::find_if(children.rbegin(), children.rend(), [&](const auto &child) {return child.key == name;});
    return found != children.rend() ? &*found : nullptr;
}

std::wstring Node::value(std::wstring_view fallback) const
{
    return type && type != '{' && type != '[' && type != 'n' ? text : std::wstring(fallback);
}

bool parse(const std::string &source, Node &root)
{
    Reader reader{source, source.compare(0, 3, "\xef\xbb\xbf") == 0 ? 3u : 0u};
    root = {};
    if (!reader.node(root, 0)) return false;
    reader.blanks();
    return reader.valid && reader.at == source.size();
}

std::string quoted(std::wstring_view text)
{
    static constexpr char hex[] = "0123456789abcdef";
    std::string result(1, '"');
    for (const auto c : text) {
        if (c == '"' || c == '\\') { result += '\\'; result += static_cast<char>(c); }
        else if (c < 32 || c > 126) {
            result += "\\u";
            for (int shift = 12; shift >= 0; shift -= 4) result += hex[(c >> shift) & 15];
        } else result += static_cast<char>(c);
    }
    return result + '"';
}

bool set(std::string &source, const Node &object, std::wstring_view key, const std::string &value)
{
    if (object.type != '{') return false;
    if (const auto property = object.get(key)) {
        source.replace(property->begin, property->end - property->begin, value);
        return true;
    }
    return insert(source, object, quoted(key) + ": " + value);
}

bool append(std::string &source, const Node &array, const std::string &value)
{
    return array.type == '[' && insert(source, array, value);
}
}
