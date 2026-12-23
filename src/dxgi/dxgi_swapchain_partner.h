#pragma once

#include "dxgi_include.h"

/* A private interface every swap chain answers on Windows. Compositors outside the window
 * manager use it to show a composition swap chain given to them as an object: its surface
 * handle can be opened with IDCompositionDevice::CreateSurfaceFromHandle. */
MIDL_INTERFACE("7652c85a-0df5-4567-bcdd-8176a332b99b")
IDXGIVkSwapChainPartner : public IUnknown {
  virtual HRESULT STDMETHODCALLTYPE Reserved3() = 0;
  virtual HRESULT STDMETHODCALLTYPE Reserved4() = 0;
  virtual HRESULT STDMETHODCALLTYPE Reserved5() = 0;
  virtual HRESULT STDMETHODCALLTYPE Reserved6() = 0;
  virtual HRESULT STDMETHODCALLTYPE Reserved7() = 0;
  virtual HRESULT STDMETHODCALLTYPE Reserved8() = 0;
  virtual HRESULT STDMETHODCALLTYPE Reserved9() = 0;
  virtual HRESULT STDMETHODCALLTYPE Reserved10() = 0;
  virtual HRESULT STDMETHODCALLTYPE GetSurfaceHandle(HANDLE* pHandle) = 0;
};

#ifndef _MSC_VER
__CRT_UUID_DECL(IDXGIVkSwapChainPartner, 0x7652c85a,0x0df5,0x4567,0xbc,0xdd,0x81,0x76,0xa3,0x32,0xb9,0x9b);
#endif

namespace dxvk {

  /**
   * \brief The partner interface of a swap chain
   *
   * Only the method that gives the surface handle is known. The handle belongs
   * to the swap chain: every call returns the same one, and the caller does not
   * close it. Swap chains for windows have none.
   */
  class DxgiSwapChainPartner : public IDXGIVkSwapChainPartner {

  public:

    DxgiSwapChainPartner(IDXGISwapChain* pParent)
    : m_parent(pParent) { }

    ULONG STDMETHODCALLTYPE AddRef() {
      return m_parent->AddRef();
    }

    ULONG STDMETHODCALLTYPE Release() {
      return m_parent->Release();
    }

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppvObject) {
      return m_parent->QueryInterface(riid, ppvObject);
    }

    HRESULT STDMETHODCALLTYPE Reserved3() { return Unknown(3); }
    HRESULT STDMETHODCALLTYPE Reserved4() { return Unknown(4); }
    HRESULT STDMETHODCALLTYPE Reserved5() { return Unknown(5); }
    HRESULT STDMETHODCALLTYPE Reserved6() { return Unknown(6); }
    HRESULT STDMETHODCALLTYPE Reserved7() { return Unknown(7); }
    HRESULT STDMETHODCALLTYPE Reserved8() { return Unknown(8); }
    HRESULT STDMETHODCALLTYPE Reserved9() { return Unknown(9); }
    HRESULT STDMETHODCALLTYPE Reserved10() { return Unknown(10); }

    HRESULT STDMETHODCALLTYPE GetSurfaceHandle(HANDLE* pHandle) {
      return DXGI_ERROR_UNSUPPORTED;
    }

  protected:

    IDXGISwapChain* m_parent;

  private:

    HRESULT Unknown(uint32_t Method) {
      Logger::warn(str::format("DxgiSwapChainPartner: Method ", Method, " not implemented"));
      return E_NOTIMPL;
    }

  };

}
