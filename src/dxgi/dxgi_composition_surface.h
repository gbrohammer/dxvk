#pragma once

#include <array>
#include <memory>

#include <d3d11_4.h>

#include "dxgi_include.h"

#include "../util/thread.h"

namespace dxvk {

  /**
   * \brief Surface handle showing a composition swap chain
   *
   * Frames are copied, on the GPU, into shared textures in turn. A thread names
   * a texture to wine-sg's dcomp once the GPU has filled it: the surfaces made
   * from the handle are drawn with other devices, which do not wait for ours.
   */
  class DxgiCompositionSurface {

  public:

    /** Where a frame is shown in the surface */
    struct Placement {
      FLOAT scaleX, scaleY, offsetX, offsetY;
    };

    DxgiCompositionSurface(ID3D11Device* pDevice);

    ~DxgiCompositionSurface();

    HRESULT Initialize();

    HANDLE GetHandle() const {
      return m_handle;
    }

    HRESULT Present(ID3D11Texture2D* pTexture, UINT Width, UINT Height,
      BOOL Opaque, const Placement& Where);

    /** Holds the caller to the display's rate, as a full present queue does */
    void Pace(UINT SyncInterval);

  private:

    using PFN_CreateSurfaceHandle = HRESULT (WINAPI*)(DWORD, SECURITY_ATTRIBUTES*, HANDLE*);
    using PFN_PresentPlaced = HRESULT (CDECL*)(HANDLE, UINT, HANDLE, UINT, UINT, BOOL, const FLOAT*);

    /** The textures of one frame size and format; two frames may be in use by the
     *  drawing side while the next is written */
    struct Textures {
      struct Entry {
        Com<ID3D11Texture2D> texture;
        HANDLE handle = nullptr;
      };

      UINT        width  = 0;
      UINT        height = 0;
      DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN;
      std::array<Entry, 3> entries;

      ~Textures() {
        for (auto& e : entries) {
          if (e.handle)
            CloseHandle(e.handle);
        }
      }
    };

    struct Frame {
      std::shared_ptr<Textures> textures;
      UINT      index  = 0;
      UINT64    value  = 0;
      BOOL      opaque = FALSE;
      Placement placement = { };
    };

    Com<ID3D11Device>           m_device;
    Com<ID3D11Fence>            m_fence;
    HMODULE                     m_module  = nullptr;
    PFN_PresentPlaced           m_present = nullptr;
    HANDLE                      m_handle  = nullptr;
    HANDLE                      m_event   = nullptr;

    std::shared_ptr<Textures>   m_textures;
    UINT                        m_index = 0;
    UINT64                      m_value = 0;
    LONGLONG                    m_due   = 0;
    LONGLONG                    m_period = 0;

    dxvk::mutex                 m_mutex;
    dxvk::condition_variable    m_cond;
    Frame                       m_pending;
    bool                        m_hasPending = false;
    bool                        m_stop = false;
    dxvk::thread                m_thread;

    HRESULT CreateTextures(UINT Width, UINT Height, DXGI_FORMAT Format);

    void Run();

  };

}
