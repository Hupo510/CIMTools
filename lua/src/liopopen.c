/*
** $Id: liopopen.c $
** Win32 native replacement for 'l_popen' / 'l_pclose'
** See Copyright Notice in lua.h
*/


/*
** 背景
** ----
** CRT 的 '_popen' 内部通过 CreateProcess 启动 "%COMSPEC% /c <cmd>"，但没有
** 指定 CREATE_NO_WINDOW。在 GUI（/SUBSYSTEM:WINDOWS，无控制台）宿主程序里，
** 每调用一次 io.popen 都会闪出一个黑色控制台窗口。Lua 的 io.popen 没有
** 任何参数能抑制它，因为窗口是 CRT 创建子进程时产生的。
**
** 做法
** ----
** 用 Win32 API 重新实现同一语义：
**   - CreatePipe 建匿名管道，替代 _popen 的内部管道；
**   - CreateProcess 带 CREATE_NO_WINDOW（不创建控制台窗口），
**     再加 STARTF_USESHOWWINDOW + SW_HIDE 作为双保险；
**   - _open_osfhandle + _fdopen 把管道 HANDLE 转成 FILE*，让 liolib.c
**     里所有基于 stdio 的读写逻辑（fread/fwrite/fgets/fclose）无需改动；
**   - 进程 HANDLE 存在 lua_State 的 registry 里（key 为 FILE* 地址），
**     供 l_pclose 取回并等待退出。
**
** 编译条件
** --------
** 整个文件只在 LUA_USE_WINDOWS 下产生代码；liolib.c 里对应的重定向也在
** 同一个宏内，其它平台完全不受影响。定义 LUA_USE_CRT_POPEN 可回退到
** 原来的 _popen 实现（见 liolib.c）。
*/

#include "lprefix.h"

#include "lua.h"		/* 先包含 lua.h，才能拿到 LUA_USE_WINDOWS */


#if defined(LUA_USE_WINDOWS)		/* { */

#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <fcntl.h>
#include <io.h>
#include <stdint.h>


/*
** {======================================================
** FILE* -> 进程 HANDLE 的映射（存在 registry 里）
** 用 raw 存取：registry 是普通表，但 raw 不受元方法影响、也更快。
** =======================================================
*/

static void popen_setproc (lua_State *L, FILE *fp, HANDLE hProc) {
  lua_pushlightuserdata(L, (void *)fp);		/* key: FILE* 地址 */
  lua_pushlightuserdata(L, (void *)hProc);	/* value: 进程句柄 */
  lua_rawset(L, LUA_REGISTRYINDEX);
}


static HANDLE popen_getproc (lua_State *L, FILE *fp) {
  HANDLE hProc;
  lua_pushlightuserdata(L, (void *)fp);
  lua_rawget(L, LUA_REGISTRYINDEX);
  hProc = (HANDLE)lua_touserdata(L, -1);	/* 不存在时得到 NULL */
  lua_pop(L, 1);
  return hProc;
}


static void popen_delproc (lua_State *L, FILE *fp) {
  lua_pushlightuserdata(L, (void *)fp);
  lua_pushnil(L);
  lua_rawset(L, LUA_REGISTRYINDEX);
}

/* }====================================================== */


/*
** 打开 NUL 设备，用作 GUI 程序里"没有标准句柄"时的占位。
** STARTF_USESTDHANDLES 要求三个句柄都有效，否则 CreateProcess 会失败。
*/
static HANDLE popen_open_nul (void) {
  SECURITY_ATTRIBUTES sa;
  sa.nLength = (DWORD)sizeof(sa);
  sa.lpSecurityDescriptor = NULL;
  sa.bInheritHandle = TRUE;
  return CreateFileA("NUL", GENERIC_READ | GENERIC_WRITE,
                     FILE_SHARE_READ | FILE_SHARE_WRITE, &sa,
                     OPEN_EXISTING, 0, NULL);
}


/*
** 取标准句柄；GUI 程序里通常是 NULL，此时退化成 NUL。
** '*pNul' 记录本次是否新开了 NUL（调用者负责关闭）。
*/
static HANDLE popen_std_handle (DWORD which, HANDLE *pNul) {
  HANDLE h = GetStdHandle(which);
  if (h == NULL || h == INVALID_HANDLE_VALUE) {
    if (*pNul == INVALID_HANDLE_VALUE)
      *pNul = popen_open_nul();
    h = *pNul;
  }
  return h;
}


/* 启动失败时清理子进程 */
static void popen_killchild (PROCESS_INFORMATION *pi) {
  TerminateProcess(pi->hProcess, 1);
  CloseHandle(pi->hProcess);
  CloseHandle(pi->hThread);
}


/*
** 对应 _popen(cmd, mode)。mode 已由 liolib.c 的 l_checkmodep 校验过，
** 只可能是 "r"/"w"/"rb"/"wb"/"rt"/"wt"。
*/
FILE *l_popen_win32 (lua_State *L, const char *cmd, const char *mode) {
  SECURITY_ATTRIBUTES sa;
  STARTUPINFOA si;
  PROCESS_INFORMATION pi;
  HANDLE hRead = INVALID_HANDLE_VALUE;
  HANDLE hWrite = INVALID_HANDLE_VALUE;
  HANDLE hChild;			/* 子进程侧管道端 */
  HANDLE hParent;			/* 父进程侧管道端 */
  HANDLE hNul = INVALID_HANDLE_VALUE;
  FILE *fp;
  char comspec[MAX_PATH];
  char *fullcmd;
  size_t cmdsize;
  int isread;
  int fd;
  int osflags;

  if (mode[0] == 'r')
    isread = 1;
  else if (mode[0] == 'w')
    isread = 0;
  else {				/* 不该发生 */
    errno = EINVAL;
    return NULL;
  }

  /* 先冲刷所有输出流，保证子进程看到的是最新内容（与 _popen 一致） */
  fflush(NULL);

  /* 拼 "%COMSPEC% /c <cmd>"，与 CRT 的行为保持一致（支持 dir、echo 等内建命令） */
  {
    DWORD n = GetEnvironmentVariableA("COMSPEC", comspec,
                                      (DWORD)sizeof(comspec));
    if (n == 0 || n >= (DWORD)sizeof(comspec))
      strcpy(comspec, "cmd.exe");	/* 极少见：回退到 PATH 查找 */
  }
  cmdsize = strlen(comspec) + strlen(cmd) + 8;
  fullcmd = (char *)malloc(cmdsize);
  if (fullcmd == NULL) {
    errno = ENOMEM;
    return NULL;
  }
  snprintf(fullcmd, cmdsize, "%s /c %s", comspec, cmd);

  /* 建匿名管道；两端都可继承，稍后再把父进程那端改掉 */
  sa.nLength = (DWORD)sizeof(sa);
  sa.lpSecurityDescriptor = NULL;
  sa.bInheritHandle = TRUE;
  if (!CreatePipe(&hRead, &hWrite, &sa, 0)) {
    free(fullcmd);
    errno = EMFILE;
    return NULL;
  }

  hParent = (isread ? hRead : hWrite);
  hChild = (isread ? hWrite : hRead);

  /*
  ** 关键：父进程使用的这一端必须不可继承。否则子进程也持有一份，
  ** 管道永远等不到 EOF，读命令输出时会一直卡住。
  */
  SetHandleInformation(hParent, HANDLE_FLAG_INHERIT, 0);

  ZeroMemory(&si, sizeof(si));
  si.cb = (DWORD)sizeof(si);
  si.dwFlags = STARTF_USESHOWWINDOW | STARTF_USESTDHANDLES;
  si.wShowWindow = SW_HIDE;		/* 即使将来去掉 NO_WINDOW 也不显示 */

  if (isread) {				/* 读模式：子进程 stdout/stderr -> 管道 */
    si.hStdInput = popen_std_handle(STD_INPUT_HANDLE, &hNul);
    si.hStdOutput = hChild;
    /*
    ** 注意：这里把 stderr 也接到管道（CRT 的 _popen 只接 stdout）。
    ** GUI 宿主程序没有控制台，若不合并，子进程的错误信息会被直接丢弃。
    ** 想与 _popen 严格一致，把这行改成
    **   si.hStdError = popen_std_handle(STD_ERROR_HANDLE, &hNul);
    */
    si.hStdError = hChild;
  }
  else {				/* 写模式：管道 -> 子进程 stdin */
    si.hStdInput = hChild;
    si.hStdOutput = popen_std_handle(STD_OUTPUT_HANDLE, &hNul);
    si.hStdError = popen_std_handle(STD_ERROR_HANDLE, &hNul);
  }

  ZeroMemory(&pi, sizeof(pi));
  if (!CreateProcessA(NULL,		/* 由命令行推断可执行文件 */
                      fullcmd,		/* 必须可写，不能传字符串常量 */
                      NULL, NULL,
                      TRUE,		/* 继承管道句柄 */
                      CREATE_NO_WINDOW,	/* ★ 不创建控制台窗口 ★ */
                      NULL, NULL, &si, &pi)) {
    if (hNul != INVALID_HANDLE_VALUE)
      CloseHandle(hNul);
    CloseHandle(hRead);
    CloseHandle(hWrite);
    free(fullcmd);
    errno = ENOENT;
    return NULL;
  }

  if (hNul != INVALID_HANDLE_VALUE)
    CloseHandle(hNul);			/* 子进程已继承副本 */
  free(fullcmd);

  /*
  ** 关掉子进程侧的管道端：子进程已有继承的副本，父进程不再需要。
  ** 必须关闭，否则读模式永远收不到 EOF。
  */
  CloseHandle(hChild);

  /* HANDLE -> FILE*；'b' 决定二进制/文本模式，与传入的 mode 一致 */
  osflags = (isread ? _O_RDONLY : _O_WRONLY) | _O_NOINHERIT |
            ((strchr(mode, 'b') != NULL) ? _O_BINARY : _O_TEXT);
  fd = _open_osfhandle((intptr_t)hParent, osflags);
  if (fd == -1) {
    CloseHandle(hParent);
    popen_killchild(&pi);
    errno = EMFILE;
    return NULL;
  }

  fp = _fdopen(fd, mode);
  if (fp == NULL) {
    _close(fd);				/* 同时关掉底层 HANDLE */
    popen_killchild(&pi);
    errno = EMFILE;
    return NULL;
  }

  CloseHandle(pi.hThread);		/* 不需要线程句柄 */
  popen_setproc(L, fp, pi.hProcess);	/* 记下映射，供 pclose 使用 */
  return fp;
}


/*
** 对应 _pclose(fp)：关闭流、等子进程退出、返回退出码（失败返回 -1）。
*/
int l_pclose_win32 (lua_State *L, FILE *fp) {
  HANDLE hProc = popen_getproc(L, fp);
  DWORD code = 0;

  if (hProc == NULL) {			/* 不是本模块打开的流 */
    errno = EINVAL;
    return -1;
  }

  popen_delproc(L, fp);			/* 先删映射，避免重复 pclose 二次等待 */

  fclose(fp);				/* 关管道端，子进程随即收到 EOF */

  WaitForSingleObject(hProc, INFINITE);
  if (!GetExitCodeProcess(hProc, &code))
    code = (DWORD)-1;
  CloseHandle(hProc);
  return (int)code;
}


#else					/* }{ */

/*
** 非 Windows 平台：本文件不产生任何代码（l_popen 用不到它）。
** 加一个空声明，避免"空翻译单元"的告警。
*/
typedef int lua_liopopen_unused;

#endif					/* } */
