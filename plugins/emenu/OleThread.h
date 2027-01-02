#ifndef _OLETHREAD_H_
#define _OLETHREAD_H_

#include "Plugin.h"
#ifdef _WIN32
#include "Handle.h"
#endif
class CFarMenu;

namespace OleThread
{
  CPlugin::EDoMenu OpenPlugin(int nOpenFrom, INT_PTR nItem);
  int ShowMenu(CFarMenu &Menu, LPCWSTR szTitle, int nSelItem=0, bool bAtCursorPos=false);

#ifdef _WIN32 // There is no OLE elsewhere, so everything happens in the main thread
  class CThreadTerminator
  {
  public:
    ~CThreadTerminator();
  };

  void Stop();
  void Startup();
  void Cleanup();
#endif
}

#endif
