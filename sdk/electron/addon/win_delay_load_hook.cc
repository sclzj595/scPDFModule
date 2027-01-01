/*
 * Windows 延迟加载钩子（与 node-gyp src/win_delay_load_hook.cc 同源）。
 *
 * node.lib 的导入表指向宿主可执行文件 HOST_BINARY（node.exe）：在 Node 下直接命中
 * 当前进程；但在 Electron（electron.exe）里找不到 node.exe，加载插件时会错绑/崩溃。
 * 链接时对本文件启用 /DELAYLOAD:node.exe 后，首次调用 N-API 时走本钩子，把
 * HOST_BINARY 重定向为当前进程镜像（Electron 主进程 / utilityProcess 均可），
 * 其余 DLL（如 libnode.dll）仍按系统规则解析。
 */

#ifdef _MSC_VER

#pragma managed(push, off)

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif

#include <windows.h>

#include <delayimp.h>
#include <string.h>

static FARPROC WINAPI load_exe_hook(unsigned int event, DelayLoadInfo* info) {
  HMODULE m;
  if (event != dliNotePreLoadLibrary)
    return NULL;

  if (_stricmp(info->szDll, HOST_BINARY) != 0)
    return NULL;

  // try for libnode.dll to compat node.js that using 'vcbuild.bat dll'
  m = GetModuleHandle(TEXT("libnode.dll"));
  if (m == NULL) m = GetModuleHandle(NULL);
  return (FARPROC) m;
}

decltype(__pfnDliNotifyHook2) __pfnDliNotifyHook2 = load_exe_hook;

#pragma managed(pop)

#endif
