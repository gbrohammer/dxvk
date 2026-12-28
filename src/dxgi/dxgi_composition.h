#pragma once

#include <d3d11.h>

#include "dxgi_object.h"
#include "dxgi_swapchain_media.h"
#include "dxgi_swapchain_partner.h"
#include "dxgi_composition_surface.h"

#include "../util/thread.h"
#include "dxgi_interfaces.h"

/* wine-sg's dcomp.dll tells a composition swap chain where its visual is shown when the
 * visual tree is committed: the window its DirectComposition target is bound to, and the
 * visual's offset in that window (include/wine/winedxgi.idl in wine-sg). */
MIDL_INTERFACE("7c3f5d2e-9a41-4b8e-b6d3-2f0e8a1c5b94")
IWineDXGICompositionSwapChain : public IUnknown {
  virtual HRESULT STDMETHODCALLTYPE set_target(HWND window, int x, int y) = 0;
};

#ifndef _MSC_VER
__CRT_UUID_DECL(IWineDXGICompositionSwapChain, 0x7c3f5d2e,0x9a41,0x4b8e,0xb6,0xd3,0x2f,0x0e,0x8a,0x1c,0x5b,0x94);
#endif

namespace dxvk {

  class DxgiFactory;

  /**
   * \brief Swap chain for composition
   *
   * IDXGIFactory2::CreateSwapChainForComposition. Such a swap chain has no window:
   * DirectComposition shows it as a visual's content. Wine has no compositor, so
   * once dcomp names the window the visual is in, presenting copies the back
   * buffer, on the GPU, into an ordinary swap chain on that window, at the
   * visual's offset; the rest of that window is transparent black. That swap
   * chain is flip-model, so lower windows do not draw over it, as the
   * compositor keeps them under a visual on Windows.
   */
  class DxgiCompositionSwapChain : public DxgiObject<IDXGISwapChain4> {

    class WineInterface : public IWineDXGICompositionSwapChain {
    public:
      WineInterface(DxgiCompositionSwapChain* pParent) : m_parent(pParent) { }
      ULONG STDMETHODCALLTYPE AddRef() { return m_parent->AddRef(); }
      ULONG STDMETHODCALLTYPE Release() { return m_parent->Release(); }
      HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppvObject) {
        return m_parent->QueryInterface(riid, ppvObject);
      }
      HRESULT STDMETHODCALLTYPE set_target(HWND window, int x, int y) {
        return m_parent->SetTarget(window, x, y);
      }
    private:
      DxgiCompositionSwapChain* m_parent;
    };

    class PartnerInterface : public DxgiSwapChainPartner {
    public:
      PartnerInterface(DxgiCompositionSwapChain* pParent)
      : DxgiSwapChainPartner(pParent), m_chain(pParent) { }
      HRESULT STDMETHODCALLTYPE GetSurfaceHandle(HANDLE* pHandle) {
        return m_chain->GetSurfaceHandle(pHandle);
      }
    private:
      DxgiCompositionSwapChain* m_chain;
    };

  public:

    DxgiCompositionSwapChain(
            DxgiFactory*                pFactory,
            ID3D11Device*               pDevice,
      const DXGI_SWAP_CHAIN_DESC1*      pDesc);

    ~DxgiCompositionSwapChain();

    HRESULT Initialize();

    static bool IsFormatSupported(DXGI_FORMAT Format);

    HRESULT SetTarget(HWND Window, int X, int Y);

    HRESULT GetSurfaceHandle(HANDLE* pHandle);

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppvObject) final;
    HRESULT STDMETHODCALLTYPE GetParent(REFIID riid, void** ppParent) final;
    HRESULT STDMETHODCALLTYPE GetDevice(REFIID riid, void** ppDevice) final;
    HRESULT STDMETHODCALLTYPE GetBuffer(UINT Buffer, REFIID riid, void** ppSurface) final;
    UINT STDMETHODCALLTYPE GetCurrentBackBufferIndex() final;
    HRESULT STDMETHODCALLTYPE GetContainingOutput(IDXGIOutput** ppOutput) final;
    HRESULT STDMETHODCALLTYPE GetDesc(DXGI_SWAP_CHAIN_DESC* pDesc) final;
    HRESULT STDMETHODCALLTYPE GetDesc1(DXGI_SWAP_CHAIN_DESC1* pDesc) final;
    HRESULT STDMETHODCALLTYPE GetFullscreenState(BOOL* pFullscreen, IDXGIOutput** ppTarget) final;
    HRESULT STDMETHODCALLTYPE GetFullscreenDesc(DXGI_SWAP_CHAIN_FULLSCREEN_DESC* pDesc) final;
    HRESULT STDMETHODCALLTYPE GetHwnd(HWND* pHwnd) final;
    HRESULT STDMETHODCALLTYPE GetCoreWindow(REFIID refiid, void** ppUnk) final;
    HRESULT STDMETHODCALLTYPE GetBackgroundColor(DXGI_RGBA* pColor) final;
    HRESULT STDMETHODCALLTYPE GetRotation(DXGI_MODE_ROTATION* pRotation) final;
    HRESULT STDMETHODCALLTYPE GetRestrictToOutput(IDXGIOutput** ppRestrictToOutput) final;
    HRESULT STDMETHODCALLTYPE GetFrameStatistics(DXGI_FRAME_STATISTICS* pStats) final;
    HRESULT STDMETHODCALLTYPE GetLastPresentCount(UINT* pLastPresentCount) final;
    BOOL STDMETHODCALLTYPE IsTemporaryMonoSupported() final;
    HRESULT STDMETHODCALLTYPE Present(UINT SyncInterval, UINT Flags) final;
    HRESULT STDMETHODCALLTYPE Present1(UINT SyncInterval, UINT PresentFlags,
      const DXGI_PRESENT_PARAMETERS* pPresentParameters) final;
    HRESULT STDMETHODCALLTYPE ResizeBuffers(UINT BufferCount, UINT Width, UINT Height,
            DXGI_FORMAT NewFormat, UINT SwapChainFlags) final;
    HRESULT STDMETHODCALLTYPE ResizeBuffers1(UINT BufferCount, UINT Width, UINT Height,
            DXGI_FORMAT Format, UINT SwapChainFlags, const UINT* pCreationNodeMask,
            IUnknown* const* ppPresentQueue) final;
    HRESULT STDMETHODCALLTYPE ResizeTarget(const DXGI_MODE_DESC* pNewTargetParameters) final;
    HRESULT STDMETHODCALLTYPE SetFullscreenState(BOOL Fullscreen, IDXGIOutput* pTarget) final;
    HRESULT STDMETHODCALLTYPE SetBackgroundColor(const DXGI_RGBA* pColor) final;
    HRESULT STDMETHODCALLTYPE SetRotation(DXGI_MODE_ROTATION Rotation) final;
    HANDLE STDMETHODCALLTYPE GetFrameLatencyWaitableObject() final;
    HRESULT STDMETHODCALLTYPE GetMatrixTransform(DXGI_MATRIX_3X2_F* pMatrix) final;
    HRESULT STDMETHODCALLTYPE GetMaximumFrameLatency(UINT* pMaxLatency) final;
    HRESULT STDMETHODCALLTYPE GetSourceSize(UINT* pWidth, UINT* pHeight) final;
    HRESULT STDMETHODCALLTYPE SetMatrixTransform(const DXGI_MATRIX_3X2_F* pMatrix) final;
    HRESULT STDMETHODCALLTYPE SetMaximumFrameLatency(UINT MaxLatency) final;
    HRESULT STDMETHODCALLTYPE SetSourceSize(UINT Width, UINT Height) final;
    HRESULT STDMETHODCALLTYPE CheckColorSpaceSupport(DXGI_COLOR_SPACE_TYPE ColorSpace,
            UINT* pColorSpaceSupport) final;
    HRESULT STDMETHODCALLTYPE SetColorSpace1(DXGI_COLOR_SPACE_TYPE ColorSpace) final;
    HRESULT STDMETHODCALLTYPE SetHDRMetaData(DXGI_HDR_METADATA_TYPE Type, UINT Size,
            void* pMetaData) final;

  private:

    dxvk::mutex                 m_mutex;
    Com<DxgiFactory>            m_factory;
    Com<ID3D11Device>           m_device;
    DXGI_SWAP_CHAIN_DESC1       m_desc;
    WineInterface               m_wine;
    DxgiSwapChainMedia          m_media = { this };
    PartnerInterface            m_partner = { this };

    // The surface handle, once one was asked for
    std::unique_ptr<DxgiCompositionSurface> m_surface;

    Com<ID3D11Texture2D>        m_buffer;
    UINT                        m_sourceWidth  = 0;
    UINT                        m_sourceHeight = 0;
    DXGI_MATRIX_3X2_F           m_matrix = { 1.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f };
    DXGI_RGBA                   m_background = { 0.0f, 0.0f, 0.0f, 0.0f };
    DXGI_COLOR_SPACE_TYPE       m_colorSpace = DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709;
    UINT                        m_presentCount = 0;
    bool                        m_statsDisjoint = true;
    DWORD                       m_presentThread = 0;
    UINT                        m_maxLatency = 1;
    HANDLE                      m_latencyEvent = nullptr;

    HWND                        m_window = nullptr;
    int                         m_x = 0;
    int                         m_y = 0;
    Com<IDXGISwapChain1>        m_target;
    Com<IDXGIVkSwapChain4>      m_targetPresenter;
    HWND                        m_alphaWindow = nullptr;
    UINT                        m_targetWidth  = 0;
    UINT                        m_targetHeight = 0;
    bool                        m_warnedScale  = false;
    // Where the last frame was put into the target (box corner and size,
    // destination): a frame put the same way may name what changed
    int                         m_lastPlacement[6] = { -1, -1, -1, -1, -1, -1 };

    HRESULT CreateBuffer();

    HRESULT PresentToTarget(UINT SyncInterval, UINT Flags,
      const DXGI_PRESENT_PARAMETERS* pPresentParameters = nullptr);

    HRESULT UpdateTarget();

    void PresentToSurface();

    template<typename Fn>
    void ShowLastFrame(const Fn& Show);

    void ReleaseTarget();

    static DXGI_FORMAT TargetFormat(DXGI_FORMAT Format);

  };

}
