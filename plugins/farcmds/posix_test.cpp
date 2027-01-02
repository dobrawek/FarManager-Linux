// Functional tests load the real native plugin. Clipboard and plugin management
// are host doubles; all filesystem mutations are confined to a private fixture.
#include <plugin_test_host.hpp>
#include <sys/stat.h>
#include <fcntl.h>
#include "posix_support.hpp"

static std::wstring cwd, clipboard, panelDir, moduleName;
static std::vector<std::wstring> files{L"Case", L"case", L"file.txt"};
static std::vector<std::wstring> viewed, edited;
static std::vector<std::string> output;
static size_t selected;
static int messages, helps, copies, loads, unloads, finds;
static intptr_t findMode, line, column;
static GUID foundGuid;
static std::vector<std::string> temporaryNames;
static bool failPlugins;
static int compare(const wchar_t* a, const wchar_t* b) { return wcscasecmp(a,b); }
static int compareN(const wchar_t* a, const wchar_t* b, intptr_t n) { return wcsncasecmp(a,b,n); }
static wchar_t* left(wchar_t* s) { auto p=s; while (*p==L' ' || *p==L'\t') ++p; wmemmove(s,p,wcslen(p)+1); return s; }
static wchar_t* right(wchar_t* s) { auto n=wcslen(s); while(n && (s[n-1]==L' ' || s[n-1]==L'\t')) s[--n]=0; return s; }
static void unquote(wchar_t* s) { auto v=farcmds::unquote(s); wcscpy(s,v.c_str()); }
static int number(const wchar_t* s) { return wcstol(s,nullptr,10); }
static size_t directory(size_t n, wchar_t* p) { return host::copy_string(cwd,p,n); }
static const wchar_t* messageText(const GUID*, intptr_t) { return L"FARCmds"; }
static intptr_t message(const GUID*,const GUID*,FARMESSAGEFLAGS,const wchar_t*,const wchar_t*const*,size_t,intptr_t) { ++messages; return 0; }
static BOOL help(const wchar_t*,const wchar_t*,FARHELPFLAGS) { ++helps; return TRUE; }
static BOOL clip(FARCLIPBOARD_TYPE type,const wchar_t* s) { CHECK(type==FCT_STREAM); clipboard=s?s:L""; ++copies; return TRUE; }
static intptr_t panel(HANDLE, FILE_CONTROL_COMMANDS cmd,intptr_t n,void* p)
{
    switch(cmd)
    {
    case FCTL_GETPANELINFO: {auto& info=*static_cast<PanelInfo*>(p); info.ItemsNumber=files.size(); info.CurrentItem=0; info.TopPanelItem=0; return 1;}
    case FCTL_SETPANELDIRECTORY: panelDir=static_cast<FarPanelDirectory*>(p)->Name; return 1;
    case FCTL_GETPANELITEM:
        if (!p) return sizeof(PluginPanelItem);
        static_cast<FarGetPluginPanelItem*>(p)->Item->FileName=files.at(n).c_str(); return 1;
    case FCTL_REDRAWPANEL: if(p) selected=static_cast<PanelRedrawInfo*>(p)->CurrentItem; return 1;
    default: CHECK(false); return 0;
    }
}
static void record(const wchar_t* name, unsigned long long flags)
{
    auto native=posix::to_native(name);
    output.push_back(host::read_file(native));
    if(flags & VF_DISABLEHISTORY)
    {
        CHECK(!(flags & VF_NONMODAL));
        struct stat st{}; CHECK(!stat(native.c_str(),&st)); CHECK((st.st_mode&0777)==0600);
        temporaryNames.push_back(native);
    }
}
static intptr_t viewer(const wchar_t* name,const wchar_t*,intptr_t,intptr_t,intptr_t,intptr_t,VIEWER_FLAGS flags,uintptr_t)
{ viewed.push_back(name); record(name,flags); return 1; }
static intptr_t editor(const wchar_t* name,const wchar_t*,intptr_t,intptr_t,intptr_t,intptr_t,EDITOR_FLAGS flags,intptr_t l,intptr_t c,uintptr_t)
{ edited.push_back(name); line=l; column=c; record(name,flags); return EEC_NOT_MODIFIED; }
static intptr_t plugins(HANDLE h,FAR_PLUGINS_CONTROL_COMMANDS cmd,intptr_t n,void* p)
{
    if(cmd==PCTL_LOADPLUGIN) { ++loads; CHECK(n==PLT_PATH); moduleName=static_cast<wchar_t*>(p); return failPlugins?0:42; }
    if(cmd==PCTL_FINDPLUGIN) { ++finds; findMode=n; if(n==PFM_GUID) foundGuid=*static_cast<GUID*>(p); else moduleName=static_cast<wchar_t*>(p); return failPlugins?0:42; }
    if(cmd==PCTL_UNLOADPLUGIN) { CHECK(h==reinterpret_cast<HANDLE>(42)); ++unloads; return 1; }
    CHECK(false); return 0;
}
static BOOL mklink(const wchar_t* src,const wchar_t* dst,LINK_TYPE type,MKLINK_FLAGS)
{
    auto a=posix::to_native(src),b=posix::to_native(dst);
    CHECK(a.starts_with(posix::to_native(cwd))); CHECK(b.starts_with(posix::to_native(cwd)));
    return (type==LINK_HARDLINK ? ::link(a.c_str(),b.c_str()) : ::symlink(a.c_str(),b.c_str()))==0;
}
int main(int argc,char** argv)
{
    if(argc!=3) return 2;
    host::plugin plugin(argv[1]); host::temp_directory fixture(argv[2]);
    cwd=posix::from_native(fixture.Path); setenv("TMPDIR",fixture.Path.c_str(),1);
    FarStandardFunctions fs{}; fs.StructSize=sizeof fs;
    fs.LStricmp=compare; fs.LStrnicmp=compareN; fs.Trim=host::trim; fs.LTrim=left; fs.RTrim=right;
    fs.Unquote=unquote; fs.atoi=number; fs.PointToName=host::point_to_name;
    fs.GetCurrentDirectory=directory; fs.CopyToClipboard=clip; fs.MkLink=mklink;
    PluginStartupInfo info{}; info.StructSize=sizeof info; info.FSF=&fs; info.ModuleName=L"FARCmds.so";
    info.SettingsControl=host::settings_control; info.GetMsg=messageText; info.PanelControl=panel;
    info.Message=message; info.ShowHelp=help; info.Viewer=viewer; info.Editor=editor; info.PluginsControl=plugins;
    auto startup=PLUGIN_FUNCTION(plugin,SetStartupInfoW); startup(&info);
    auto open=PLUGIN_FUNCTION(plugin,OpenW);
    auto command=[&](std::wstring const& s) { OpenCommandLineInfo cl{sizeof cl,s.c_str()}; OpenInfo oi{}; oi.StructSize=sizeof oi; oi.OpenFrom=OPEN_COMMANDLINE; oi.Data=reinterpret_cast<intptr_t>(&cl); open(&oi); };
    auto write=[&](std::string const& name,std::string const& data) { CHECK(host::write_file(fixture.Path+"/"+name,data)); };
    write("file.txt","hello UTF-8: żółw 🦀\n");
    write("semi;$(touch sentinel)","literal");
    command(L"view:semi;$(touch sentinel)"); CHECK(output.back()=="literal");
    write("żółw 🦀.txt","unicode filename"); command(L"view:żółw 🦀.txt"); CHECK(output.back()=="unicode filename");
    command(L"edit:[12,3] file.txt"); CHECK(line==12 && column==3); CHECK(edited.back()==cwd+L"/file.txt");
    command(L"edit: new file"); CHECK(edited.back()==cwd+L"/new file");
    command(L"clip:file.txt"); CHECK(clipboard==L"hello UTF-8: żółw 🦀\n");
    write("empty",""); command(L"clip:empty"); CHECK(clipboard.empty());
    int previous=copies; command(L"clip:missing"); CHECK(copies==previous);
    write("utf16",std::string("\xff\xfe\x3d\xd8\x00\xde",6)); command(L"clip:utf16"); CHECK(clipboard==L"😀");
    command(L"goto:\""+cwd+L"/case\""); CHECK(selected==1); CHECK(panelDir==cwd+L"/");
    write("path",posix::to_native(cwd)+"/file.txt\nignored"); command(L"goto:<path"); CHECK(selected==2);
    write("1path",posix::to_native(cwd)+"/file.txt"); command(L"goto:<1path"); CHECK(selected==2);
    command(L"goto:"+cwd+L"/"); CHECK(panelDir==cwd+L"/");
    setenv("FARHOME",fixture.Path.c_str(),1); setenv("PATH",fixture.Path.c_str(),1);
    command(L"whereis:file.txt"); CHECK(panelDir==cwd+L"/"); CHECK(selected==2);
    command(L"whereis:<path"); CHECK(selected==2);
    std::filesystem::create_directory(fixture.Path+"/bin");
    write("bin/Case","lookup"); setenv("PATH",(fixture.Path+"/bin").c_str(),1);
    command(L"whereis:Case"); CHECK(panelDir==cwd+L"/bin/"); CHECK(selected==0);
    command(L"whereis:missing"); CHECK(panelDir==cwd+L"/bin/");
    setenv("FC_TEST",fixture.Path.c_str(),1);
    command(L"view:%FC_TEST%/file.txt"); CHECK(viewed.back()==cwd+L"/file.txt");
    command(L"link: bin dirlink"); CHECK(std::filesystem::is_symlink(fixture.Path+"/dirlink"));
    command(L"link: /n file.txt hard"); struct stat a{},b{}; CHECK(!stat((fixture.Path+"/file.txt").c_str(),&a)); CHECK(!stat((fixture.Path+"/hard").c_str(),&b)); CHECK(a.st_ino==b.st_ino);
    command(L"link: /s \""+cwd+L"/file.txt\" \""+cwd+L"/soft link\""); CHECK(std::filesystem::is_symlink(fixture.Path+"/soft link"));
    command(L"goto:<\""+cwd+L"/soft link\""); CHECK(selected==2);
    command(L"link: \"unterminated"); CHECK(helps>0);
    command(L"load:some plugin.so"); CHECK(loads==1); CHECK(moduleName==cwd+L"/some plugin.so");
    command(L"unload:some plugin.so"); CHECK(unloads==1 && findMode==PFM_MODULENAME);
    command(L"unload:{00112233-4455-6677-8899-aabbccddeeff}"); CHECK(unloads==2 && findMode==PFM_GUID); CHECK(foundGuid.Data1==0x00112233 && foundGuid.Data4[7]==0xff);
    command(L"load:<path"); CHECK(loads==2 && moduleName==cwd+L"/file.txt");
    failPlugins=true;
    int loadErrors=messages; command(L"load:missing.so"); CHECK(messages==loadErrors+1);
    command(L"unload:missing.so"); CHECK(unloads==2); failPlugins=false;
    command(L"load:<missing"); CHECK(loads==3);
    host::Numbers[L"MaxDataSize"]=4; startup(&info);
    command(L"clip:file.txt"); CHECK(clipboard==L"hell");
    host::Numbers[L"MaxDataSize"]=1048576; startup(&info);
    host::Numbers[L"EditNewFiles"]=0; startup(&info);
    auto editCount=edited.size(); command(L"edit:missing"); CHECK(edited.size()==editCount);
    host::Numbers[L"EditNewFiles"]=1; startup(&info);
    host::Numbers[L"ViewZeroFiles"]=0; startup(&info);
    auto viewCount=viewed.size(); command(L"view:<:"); CHECK(viewed.size()==viewCount);
    host::Numbers[L"ViewZeroFiles"]=1; startup(&info);
    command(L"view:<printf captured"); CHECK(output.back()=="captured");
    command(L"view:<1 printf out; printf err >&2"); CHECK(output.back()=="out");
    command(L"view:<2 printf out; printf err >&2"); CHECK(output.back()=="err");
    command(L"view:<? printf out; printf err >&2"); CHECK(output[output.size()-2]=="out" && output.back()=="err");
    command(L"edit:<printf edit-output"); CHECK(output.back()=="edit-output");
    command(L"clip:<? printf out; printf err >&2"); CHECK(clipboard==L"outerr");
    std::wstring longText(9000,L'x'); command(L"clip:<printf '"+longText+L"'"); CHECK(clipboard==longText);
    command(L"clip:<|"+cwd+L"|pwd"); CHECK(clipboard==cwd+L"\n");
    command(L"run:result<printf result"); CHECK(host::read_file(fixture.Path+"/result")=="result");
    command(LR"(run:"out<name"<printf quoted)"); CHECK(host::read_file(fixture.Path+"/out<name")=="quoted");
    CHECK(!mkfifo((fixture.Path+"/fifo").c_str(),0600));
    auto fifoCount=copies; command(L"clip:fifo"); CHECK(copies==fifoCount);
    command(L"view:bin");
    auto before=viewed.size(); command(L"view:missing; printf injected > sentinel"); CHECK(viewed.size()==before);
    command(L"run:printf injected > sentinel"); CHECK(!std::filesystem::exists(fixture.Path+"/sentinel"));
    command(L"run:soft link<printf overwritten"); CHECK(host::read_file(fixture.Path+"/file.txt")=="hello UTF-8: żółw 🦀\n");
    int errors=messages; command(L"view:<+printf unsupported"); CHECK(messages==errors+1);
    errors=messages; command(L"view:<exit 7"); CHECK(messages==errors+1);
    int helpBefore=helps; command(L"viewExtra:file.txt"); CHECK(helps==helpBefore+1);
    for(auto& name:temporaryNames) CHECK(!std::filesystem::exists(name));
    for(auto& item:std::filesystem::directory_iterator(fixture.Path)) CHECK(!item.path().filename().string().starts_with("farcmds-"));
    CHECK(host::OpenSettings==0);
    CHECK(!std::filesystem::exists(fixture.Path+"/sentinel"));
    std::printf("FARCmds functional tests: %d failures\n",host::Failures);
    return host::Failures?1:0;
}
