#pragma once
#include <plugin.hpp>
#include <native_name.hpp>
#include <string>
#include <vector>
#include <memory>
#include <sys/stat.h>
#include <unistd.h>
#include <fcntl.h>
#include <cerrno>
#include <climits>

namespace farcmds
{
inline wchar_t* copy(const std::wstring& s)
{
    auto p = new wchar_t[s.size() + 1];
    std::wcscpy(p, s.c_str());
    return p;
}
// Expand the original %NAME% syntax, without involving a command processor.
inline std::wstring expand(std::wstring s)
{
    for (size_t i = 0; (i = s.find(L'%', i)) != s.npos;)
    {
        auto end = s.find(L'%', i + 1);
        if (end == s.npos) break;
        auto name = posix::to_native(s.substr(i + 1, end - i - 1));
        if (auto v = getenv(name.c_str()))
        {
            auto value = posix::from_native(v);
            s.replace(i, end - i + 1, value);
            i += value.size();
        }
        else i = end + 1;
    }
    return s;
}
inline std::wstring unquote(std::wstring s)
{
    auto first = s.find_first_not_of(L" \t");
    if (first == s.npos) return {};
    s = s.substr(first, s.find_last_not_of(L" \t") - first + 1);
    if (s.size() >= 2 && s.front() == L'"' && s.back() == L'"')
        s = s.substr(1, s.size() - 2);
    return s;
}
inline bool guid(std::wstring s, GUID& g)
{
    if (s.size() == 38 && s.front() == L'{' && s.back() == L'}') s = s.substr(1, 36);
    if (s.size() != 36) return false;
    unsigned values[16]{}; size_t n = 0;
    for (size_t i = 0; i < s.size();)
    {
        if (i == 8 || i == 13 || i == 18 || i == 23)
        { if (s[i++] != L'-') return false; continue; }
        unsigned v = 0;
        for (int j = 0; j < 2; ++j)
        {
            auto c = s[i++];
            if (c >= L'0' && c <= L'9') v = v * 16 + c - L'0';
            else if (c >= L'a' && c <= L'f') v = v * 16 + c - L'a' + 10;
            else if (c >= L'A' && c <= L'F') v = v * 16 + c - L'A' + 10;
            else return false;
        }
        values[n++] = v;
    }
    g.Data1 = values[0]<<24 | values[1]<<16 | values[2]<<8 | values[3];
    g.Data2 = values[4]<<8 | values[5]; g.Data3 = values[6]<<8 | values[7];
    for (size_t i = 0; i < 8; ++i) g.Data4[i] = values[i + 8];
    return true;
}
inline wchar_t* symlink_target(const wchar_t* name)
{
    auto path = posix::to_native(expand(unquote(name)));
    struct stat st{};
    if (lstat(path.c_str(), &st) || !S_ISLNK(st.st_mode)) return nullptr;
    auto resolved = realpath(path.c_str(), nullptr);
    if (!resolved) return nullptr;
    auto result = copy(posix::from_native(resolved)); free(resolved); return result;
}
}
