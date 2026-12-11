#pragma once
#include <windows.h>
#include <cstdio>
#include <optional>
#include <string>
#include <string_view>

namespace quiet_test {
// Start the entire process on an unshown window desktop. Moving only main's
// thread leaves windows created by capture and Qt worker threads on the user's
// desktop. Never switch the input desktop, including on failure.
inline std::optional<int> RunOnPrivateDesktop() {
    constexpr auto marker=L"SCREENSHARE_PRIVATE_TEST_DESKTOP";
    wchar_t expected[128]{},actual[128]{};
    if(const auto length=GetEnvironmentVariableW(marker,expected,128)) {
        DWORD bytes=0;
        if(length<128 && GetUserObjectInformationW(GetThreadDesktop(GetCurrentThreadId()),UOI_NAME,actual,sizeof(actual),&bytes)
            && std::wstring_view(actual)==expected && std::wstring_view(actual).starts_with(L"ScreenShareTests-"))
            return std::nullopt;
        std::fputs("Test desktop isolation failed. No windows were opened.\n",stderr);return 1;
    }
    auto fail=[](const char* stage){std::fprintf(stderr,"Cannot isolate test at %s (Windows error %lu).\n",stage,GetLastError());return 1;};
    // An explicit desktop qualification on a dedicated machine can opt in to
    // active-display capture. Ordinary runs never fall back to that mode.
    wchar_t visible[2]{};
    if(GetEnvironmentVariableW(L"SCREENSHARE_VISIBLE_TESTS",visible,2)==1 && visible[0]==L'1')return std::nullopt;
    auto name=L"ScreenShareTests-"+std::to_wstring(GetCurrentProcessId())+L"-"+std::to_wstring(GetTickCount64());
    struct Desktop {HDESK value;~Desktop(){if(value)CloseDesktop(value);}} desktop{
        CreateDesktopW(name.c_str(),nullptr,nullptr,0,DESKTOP_CREATEWINDOW|DESKTOP_READOBJECTS|DESKTOP_WRITEOBJECTS,nullptr)};
    if(!desktop.value)return fail("CreateDesktop");
    struct Handle {HANDLE value;~Handle(){if(value)CloseHandle(value);}};
    Handle job{CreateJobObjectW(nullptr,nullptr)};
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
    limits.BasicLimitInformation.LimitFlags=JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
    if(!job.value || !SetInformationJobObject(job.value,JobObjectExtendedLimitInformation,&limits,sizeof(limits)))return fail("job setup");
    wchar_t exe[32768]{};
    if(!GetModuleFileNameW(nullptr,exe,32768))return fail("executable path");
    STARTUPINFOW start{sizeof(STARTUPINFOW)};start.lpDesktop=name.data();
    start.dwFlags=STARTF_USESTDHANDLES;
    start.hStdInput=GetStdHandle(STD_INPUT_HANDLE);start.hStdOutput=GetStdHandle(STD_OUTPUT_HANDLE);start.hStdError=GetStdHandle(STD_ERROR_HANDLE);
    auto command=std::wstring(GetCommandLineW());
    PROCESS_INFORMATION child{};
    if(!SetEnvironmentVariableW(marker,name.c_str()))return fail("desktop marker");
    if(!CreateProcessW(exe,command.data(),nullptr,nullptr,TRUE,CREATE_SUSPENDED|CREATE_NO_WINDOW,
        nullptr,nullptr,&start,&child))return fail("CreateProcess");
    Handle process{child.hProcess},thread{child.hThread};
    if(!AssignProcessToJobObject(job.value,process.value) || ResumeThread(thread.value)==DWORD(-1)){
        const int result=fail("starting isolated test");TerminateProcess(process.value,1);return result;
    }
    DWORD result=1;
    if(WaitForSingleObject(process.value,INFINITE)!=WAIT_OBJECT_0 || !GetExitCodeProcess(process.value,&result))return fail("waiting for test");
    return int(result);
}
}
