#pragma once
#include "posix_support.hpp"
#include <sys/wait.h>
#include <algorithm>

namespace farcmds
{
inline std::wstring current_directory()
{
    auto size = FSF.GetCurrentDirectory(0, nullptr);
    std::vector<wchar_t> b(size + 1);
    if (size) FSF.GetCurrentDirectory(b.size(), b.data());
    return b.data();
}
inline std::wstring path(const wchar_t* input)
{
    auto s = expand(unquote(input));
    if (!s.empty() && s.front() != L'/') s = current_directory() + L"/" + s;
    return s;
}
inline void error(const wchar_t* detail)
{
    const wchar_t* items[] = {L"FAR Commands", detail, L"OK"};
    PsInfo.Message(&MainGuid, nullptr, FMSG_WARNING, nullptr, items, 3, 1);
}
inline bool read(const wchar_t* name, size_t limit, std::wstring& result)
{
    auto native = posix::to_native(path(name));
    int fd = open(native.c_str(), O_RDONLY | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0) return false;
    struct stat st{};
    if (fstat(fd, &st) || !S_ISREG(st.st_mode)) { close(fd); return false; }
    std::string bytes;
    char buf[8192];
    while (bytes.size() < limit)
    {
        auto n = ::read(fd, buf, std::min(sizeof buf, limit - bytes.size()));
        if (n < 0 && errno == EINTR) continue;
        if (n < 0) { close(fd); return false; }
        if (!n) break;
        bytes.append(buf, n);
    }
    close(fd);
    result.clear();
    if (bytes.size() >= 2 && ((unsigned char)bytes[0] == 0xff && (unsigned char)bytes[1] == 0xfe ||
                              (unsigned char)bytes[0] == 0xfe && (unsigned char)bytes[1] == 0xff))
    {
        bool le = (unsigned char)bytes[0] == 0xff;
        auto unit = [&](size_t i) { return le ? (unsigned char)bytes[i] | (unsigned char)bytes[i+1]<<8 :
                                                          (unsigned char)bytes[i]<<8 | (unsigned char)bytes[i+1]; };
        for (size_t i = 2; i + 1 < bytes.size(); i += 2)
        {
            unsigned c = unit(i);
            if (c >= 0xd800 && c <= 0xdbff && i + 3 < bytes.size())
            {
                unsigned next = unit(i+2);
                if (next >= 0xdc00 && next <= 0xdfff) { c = 0x10000 + ((c-0xd800)<<10) + next-0xdc00; i += 2; }
            }
            result += (c >= 0xd800 && c <= 0xdfff) ? 0xfffd : c;
        }
    }
    else
    {
        if (bytes.starts_with("\xef\xbb\xbf")) bytes.erase(0,3);
        result = posix::from_native(bytes);
    }
    return true;
}
inline std::wstring content(int fromFile, const wchar_t* input)
{
    if (!fromFile) return unquote(input);
    std::wstring result;
    if (!read(input, Opt.MaxDataSize, result)) { error(L"Cannot read input file"); return {}; }
    result.resize(std::min(result.size(), result.find_first_of(L"\r\n")));
    return unquote(result);
}
inline wchar_t* whereis(int fromFile, wchar_t* input, bool directories)
{
    auto name = expand(content(fromFile, input));
    if (name.empty()) return nullptr;
    std::vector<std::wstring> dirs{current_directory()};
    if (auto home = getenv("FARHOME")) dirs.push_back(posix::from_native(home));
    if (auto env = getenv("PATH"))
    {
        std::wstring paths = posix::from_native(env);
        size_t start = 0;
        do { auto end = paths.find(L':', start); dirs.push_back(paths.substr(start, end-start));
             if (end == paths.npos) break; start = end+1; } while (true);
    }
    for (auto& dir: dirs)
    {
        auto candidate = name.find(L'/') != name.npos ? path(name.c_str()) :
                         path(((dir.empty() ? current_directory() : dir) + L"/" + name).c_str());
        struct stat st{};
        if (!stat(posix::to_native(candidate).c_str(), &st) && (directories || !S_ISDIR(st.st_mode))) return copy(candidate);
        if (name.find(L'/') != name.npos) break;
    }
    return nullptr;
}
inline bool make_link(wchar_t* input)
{
    std::wstring s = input;
    std::vector<std::wstring> args;
    // Quoted tokens, no escape or shell expansion. Absolute paths are never options.
    for (size_t i = 0; i < s.size();)
    {
        while (i < s.size() && IsSpace(s[i])) ++i;
        if (i == s.size()) break;
        std::wstring word; bool quoted = false;
        while (i < s.size() && (quoted || !IsSpace(s[i])))
        { if (s[i] == L'"') quoted = !quoted; else word += s[i]; ++i; }
        if (quoted) return false;
        args.push_back(word);
    }
    bool sym = false; MKLINK_FLAGS flags = MLF_NONE; size_t i = 0;
    for (; i < args.size(); ++i)
    {
        if (!FSF.LStricmp(args[i].c_str(), L"/s")) sym = true;
        else if (!FSF.LStricmp(args[i].c_str(), L"/n")) flags |= MLF_DONOTUPDATEPANEL;
        else if (!FSF.LStricmp(args[i].c_str(), L"/msg")) flags |= MLF_SHOWERRMSG;
        else break;
    }
    if (args.size() - i != 2 || args[i].empty() || args[i+1].empty()) return false;
    auto source = path(args[i].c_str()), dest = path(args[i+1].c_str());
    struct stat st{};
    bool directory = !stat(posix::to_native(source).c_str(), &st) && S_ISDIR(st.st_mode);
    if (!FSF.MkLink(source.c_str(), dest.c_str(), sym || directory ? LINK_SYMLINK : LINK_HARDLINK, flags))
        error(L"Cannot create link");
    return true;
}
struct temporary
{
    int fd = -1; std::string name;
    temporary()
    {
        const char* base = getenv("TMPDIR");
        name = std::string(base && *base ? base : "/tmp") + "/farcmds-XXXXXX";
        fd = mkstemp(name.data());
        if (fd >= 0) fcntl(fd, F_SETFD, FD_CLOEXEC); else name.clear();
    }
    ~temporary() { if (fd >= 0) close(fd); if (!name.empty()) unlink(name.c_str()); }
    temporary(const temporary&) = delete;
};
inline bool capture(std::wstring command, int mode, int out, int err)
{
    auto cwd = current_directory();
    if (command.starts_with(L"|"))
    {
        auto end = command.find(L'|', 1);
        if (end == command.npos) return false;
        cwd = path(command.substr(1, end-1).c_str()); command.erase(0, end+1);
    }
    if (command.find_first_not_of(L" \t") == command.npos) return false;
    auto native = posix::to_native(expand(command)), dir = posix::to_native(cwd);
    int nullfd = open("/dev/null", O_RDWR | O_CLOEXEC);
    if (nullfd < 0) return false;
    pid_t pid = fork();
    if (!pid)
    {
        if (chdir(dir.c_str()) || dup2(nullfd, 0) < 0 ||
            dup2(mode == cmtStdErr ? nullfd : out, 1) < 0 ||
            dup2(mode == cmtStdOut ? nullfd : mode == cmtDiff ? err : out, 2) < 0) _exit(126);
        execl("/bin/sh", "sh", "-c", native.c_str(), (char*)nullptr); _exit(127);
    }
    close(nullfd);
    if (pid < 0) return false;
    int status;
    while (waitpid(pid, &status, 0) < 0) { if (errno != EINTR) return false; }
    return WIFEXITED(status) && WEXITSTATUS(status) == 0;
}
inline void present(int kind, const std::wstring& file, bool temp, int line, int column)
{
    struct stat st{};
    bool exists = !stat(posix::to_native(file).c_str(), &st);
    if ((exists && !S_ISREG(st.st_mode)) || (!exists && (kind != 1 || !Opt.EditNewFiles)))
    { error(L"Cannot open file"); return; }
    if (temp && exists && !st.st_size && !Opt.ViewZeroFiles) return;
    // Temporary files are modal: their lifetime ends only after Far closes them.
    if (kind == 0) PsInfo.Viewer(file.c_str(), nullptr, 0,0,-1,-1,
        temp ? VF_DISABLEHISTORY : VF_NONMODAL|VF_ENABLE_F6|VF_IMMEDIATERETURN, CP_DEFAULT);
    else if (kind == 1) PsInfo.Editor(file.c_str(), nullptr,0,0,-1,-1,
        temp ? EF_DISABLEHISTORY : EF_NONMODAL|EF_ENABLE_F6|EF_IMMEDIATERETURN, line,column,CP_DEFAULT);
    else
    {
        std::wstring text;
        if (read(file.c_str(), Opt.MaxDataSize, text)) FSF.CopyToClipboard(FCT_STREAM, text.c_str());
        else error(L"Cannot read clipboard input");
    }
}
inline void execute(int kind, wchar_t* input, bool command, wchar_t* runFile, int mode, int show, int line, int column)
{
    if (!command)
    {
        if (kind == 3) { error(L"Use run:filename<command"); return; }
        present(kind, path(input), false, line, column); return;
    }
    if (show != scoHide) { error(L"Console replay modes are unavailable on POSIX; use <> capture"); return; }
    temporary out, err;
    if (out.fd < 0 || err.fd < 0) { error(L"Cannot create temporary file"); return; }
    int destination = out.fd;
    if (kind == 3)
    {
        if (!runFile || unquote(runFile).empty()) { error(L"Use run:filename<command"); return; }
        auto target = posix::to_native(path(runFile));
        destination = open(target.c_str(), O_WRONLY | O_CREAT | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC, 0600);
        struct stat st{};
        if (destination < 0 || fstat(destination, &st) || !S_ISREG(st.st_mode) || ftruncate(destination, 0))
        { if (destination >= 0) close(destination); error(L"Cannot open output file"); return; }
    }
    if (kind >= 2 && mode == cmtDiff) mode = cmtAllInOne;
    bool ok = capture(input, mode, destination, err.fd);
    if (kind == 3) close(destination);
    if (!ok) error(L"Command failed");
    if (kind != 3)
    {
        present(kind, posix::from_native(out.name), true, line, column);
        if (mode == cmtDiff) present(kind, posix::from_native(err.name), true, line, column);
    }
}
}
static wchar_t* loadFile(const wchar_t* name, DWORD, BOOL, size_t& shift, bool& found)
{
    std::wstring text; shift = 0;
    found = farcmds::read(name, Opt.MaxDataSize, text);
    if (!found) { farcmds::error(L"Cannot read input file"); return nullptr; }
    return farcmds::copy(text);
}
