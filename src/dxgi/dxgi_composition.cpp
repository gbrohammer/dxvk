#include <algorithm>
#include <vector>

#include "dxgi_composition.h"
#include "dxgi_factory.h"

namespace dxvk {

  /* The window shows frames with premultiplied alpha (a visual over what is
   * under it): marked for winex11, counted per swap chain on it. */
  static const WCHAR PremultipliedProp[] = L"__wine_dxgi_premultiplied";

  static void MarkPremultiplied(HWND hWnd, int Change) {
    INT_PTR count = INT_PTR(GetPropW(hWnd, PremultipliedProp)) + Change;

    if (count > 0)
      SetPropW(hWnd, PremultipliedProp, HANDLE(count));
    else
      RemovePropW(hWnd, PremultipliedProp);
  }


  DxgiCompositionSwapChain::DxgiCompositionSwapChain(
          DxgiFactory*                pFactory,
          ID3D11Device*               pDevice,
    const DXGI_SWAP_CHAIN_DESC1*      pDesc)
  : m_factory (pFactory),
    m_device  (pDevice),
    m_desc    (*pDesc),
    m_wine    (this) {

  }


  DxgiCompositionSwapChain::~DxgiCompositionSwapChain() {
    ReleaseTarget();

    if (m_latencyEvent)
      CloseHandle(m_latencyEvent);
  }


  HRESULT DxgiCompositionSwapChain::Initialize() {
    if (m_desc.Flags & DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT) {
      m_latencyEvent = CreateSemaphoreW(nullptr, m_maxLatency, 16, nullptr);

      if (!m_latencyEvent)
        return E_OUTOFMEMORY;
    }

    Logger::info(str::format("DXGI: Composition swap chain ", m_desc.Width, "x", m_desc.Height,
      ", format ", m_desc.Format, ", alpha mode ", uint32_t(m_desc.AlphaMode), ", flags ", m_desc.Flags));

    return CreateBuffer();
  }


  bool DxgiCompositionSwapChain::IsFormatSupported(DXGI_FORMAT Format) {
    switch (Format) {
      case DXGI_FORMAT_B8G8R8A8_UNORM:
      case DXGI_FORMAT_R8G8B8A8_UNORM:
      case DXGI_FORMAT_R10G10B10A2_UNORM:
      case DXGI_FORMAT_R16G16B16A16_FLOAT:
        return true;
      default:
        return false;
    }
  }


  DXGI_FORMAT DxgiCompositionSwapChain::TargetFormat(DXGI_FORMAT Format) {
    return Format;
  }


  HRESULT DxgiCompositionSwapChain::CreateBuffer() {
    D3D11_TEXTURE2D_DESC desc = { };
    desc.Width            = m_desc.Width;
    desc.Height           = m_desc.Height;
    desc.MipLevels        = 1;
    desc.ArraySize        = 1;
    desc.Format           = m_desc.Format;
    desc.SampleDesc.Count = 1;
    desc.Usage            = D3D11_USAGE_DEFAULT;
    desc.BindFlags        = D3D11_BIND_RENDER_TARGET;

    if (m_desc.BufferUsage & DXGI_USAGE_SHADER_INPUT)
      desc.BindFlags |= D3D11_BIND_SHADER_RESOURCE;

    if (m_desc.BufferUsage & DXGI_USAGE_UNORDERED_ACCESS)
      desc.BindFlags |= D3D11_BIND_UNORDERED_ACCESS;

    m_buffer = nullptr;
    HRESULT hr = m_device->CreateTexture2D(&desc, nullptr, &m_buffer);

    if (FAILED(hr))
      Logger::err(str::format("DXGI: Composition swap chain: Failed to create ", m_desc.Width, "x", m_desc.Height, " buffer"));

    return hr;
  }


  HRESULT DxgiCompositionSwapChain::SetTarget(HWND Window, int X, int Y) {
    std::lock_guard lock(m_mutex);

    bool changed = Window != m_window || X != m_x || Y != m_y;

    if (Window != m_window) {
      Logger::info(str::format("DXGI: Composition swap chain shown in window ", Window, " at ", X, ",", Y));
      ReleaseTarget();
      m_targetWidth = m_targetHeight = 0;
    }

    m_window = Window;
    m_x = X;
    m_y = Y;

    // The compositor shows the last frame where the visual now is. The device's
    // immediate context may be used here on the thread that presents (dcomp is
    // committed there by Chromium and most programs), or when it is protected;
    // otherwise the frame is shown at the next present.
    if (changed)
      ShowLastFrame([this] { PresentToTarget(0, 0); });

    return S_OK;
  }


  template<typename Fn>
  void DxgiCompositionSwapChain::ShowLastFrame(const Fn& Show) {
    if (!m_presentCount)
      return;

    Com<ID3D11DeviceContext> context;
    Com<ID3D11Multithread> multithread;
    m_device->GetImmediateContext(&context);

    if (GetCurrentThreadId() == m_presentThread)
      Show();
    else if (SUCCEEDED(context->QueryInterface(__uuidof(ID3D11Multithread), reinterpret_cast<void**>(&multithread)))
     && multithread->GetMultithreadProtected()) {
      multithread->Enter();
      Show();
      multithread->Leave();
    }
  }


  HRESULT DxgiCompositionSwapChain::GetSurfaceHandle(HANDLE* pHandle) {
    if (!pHandle)
      return E_INVALIDARG;

    std::lock_guard lock(m_mutex);

    if (!m_surface) {
      auto surface = std::make_unique<DxgiCompositionSurface>(m_device.ptr());
      HRESULT hr = surface->Initialize();

      if (FAILED(hr)) {
        Logger::err(str::format("DXGI: Composition swap chain: No surface handle: ", hr));
        return hr;
      }

      m_surface = std::move(surface);
      Logger::info("DXGI: Composition swap chain shown through its surface handle");
      ShowLastFrame([this] { PresentToSurface(); });
    }

    *pHandle = m_surface->GetHandle();
    return S_OK;
  }


  void DxgiCompositionSwapChain::PresentToSurface() {
    if (!m_buffer)
      return;

    UINT width  = m_sourceWidth  ? m_sourceWidth  : m_desc.Width;
    UINT height = m_sourceHeight ? m_sourceHeight : m_desc.Height;

    // The source region is stretched to the size of the buffers, then the matrix applies
    DxgiCompositionSurface::Placement placement;
    placement.scaleX  = m_matrix._11 * FLOAT(m_desc.Width)  / FLOAT(width);
    placement.scaleY  = m_matrix._22 * FLOAT(m_desc.Height) / FLOAT(height);
    placement.offsetX = m_matrix._31;
    placement.offsetY = m_matrix._32;

    m_surface->Present(m_buffer.ptr(), width, height,
      m_desc.AlphaMode != DXGI_ALPHA_MODE_PREMULTIPLIED, placement);
  }


  void DxgiCompositionSwapChain::ReleaseTarget() {
    m_target = nullptr;
    m_targetPresenter = nullptr;
    m_lastPlacement[0] = -1;

    if (m_alphaWindow) {
      MarkPremultiplied(m_alphaWindow, -1);
      m_alphaWindow = nullptr;
    }
  }


  HRESULT DxgiCompositionSwapChain::UpdateTarget() {
    RECT rect = { };

    if (!m_window || !IsWindow(m_window) || !GetClientRect(m_window, &rect)) {
      ReleaseTarget();
      return S_OK;
    }

    UINT width  = UINT(rect.right  - rect.left);
    UINT height = UINT(rect.bottom - rect.top);

    if (!width || !height)
      return S_OK;

    if (!m_target) {
      // Its frames have alpha: winex11 gives the window's Vulkan surface an
      // X window with alpha and blends it over what is under the window
      if (m_desc.AlphaMode == DXGI_ALPHA_MODE_PREMULTIPLIED) {
        MarkPremultiplied(m_window, 1);
        m_alphaWindow = m_window;
      }

      DXGI_SWAP_CHAIN_DESC1 desc = { };
      desc.Width            = width;
      desc.Height           = height;
      desc.Format           = TargetFormat(m_desc.Format);
      desc.SampleDesc.Count = 1;
      desc.BufferUsage      = DXGI_USAGE_RENDER_TARGET_OUTPUT;
      desc.BufferCount      = 2;
      desc.Scaling          = DXGI_SCALING_STRETCH;
      desc.SwapEffect       = DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL;
      desc.AlphaMode        = DXGI_ALPHA_MODE_IGNORE;

      HRESULT hr = m_factory->CreateSwapChainForHwnd(m_device.ptr(), m_window, &desc, nullptr, nullptr, &m_target);

      if (FAILED(hr)) {
        Logger::err(str::format("DXGI: Composition swap chain: Failed to create swap chain for window ", m_window, ": ", hr));
        ReleaseTarget();
        return hr;
      }

      m_target->QueryInterface(__uuidof(IDXGIVkSwapChain4), reinterpret_cast<void**>(&m_targetPresenter));

      m_targetWidth  = width;
      m_targetHeight = height;
    } else if (width != m_targetWidth || height != m_targetHeight) {
      HRESULT hr = m_target->ResizeBuffers(0, width, height, DXGI_FORMAT_UNKNOWN, 0);

      if (FAILED(hr))
        return hr;

      m_lastPlacement[0] = -1;

      m_targetWidth  = width;
      m_targetHeight = height;
    }

    return S_OK;
  }


  HRESULT DxgiCompositionSwapChain::PresentToTarget(UINT SyncInterval, UINT Flags,
      const DXGI_PRESENT_PARAMETERS* pPresentParameters) {
    if (FAILED(UpdateTarget()) || !m_target || !m_buffer)
      return S_OK;

    if ((m_matrix._11 != 1.0f || m_matrix._22 != 1.0f) && !std::exchange(m_warnedScale, true))
      Logger::warn("DXGI: Composition swap chain: Scaling transform not shown");

    UINT srcWidth  = m_sourceWidth  ? m_sourceWidth  : m_desc.Width;
    UINT srcHeight = m_sourceHeight ? m_sourceHeight : m_desc.Height;

    int dstX = m_x + int(m_matrix._31);
    int dstY = m_y + int(m_matrix._32);

    D3D11_BOX box = { 0, 0, 0, srcWidth, srcHeight, 1 };

    if (dstX < 0) { box.left = UINT(-dstX); dstX = 0; }
    if (dstY < 0) { box.top  = UINT(-dstY); dstY = 0; }

    box.right  = std::min<LONG>(box.right,  box.left + LONG(m_targetWidth)  - dstX);
    box.bottom = std::min<LONG>(box.bottom, box.top  + LONG(m_targetHeight) - dstY);

    bool covers = dstX == 0 && dstY == 0
      && box.right  - box.left >= m_targetWidth
      && box.bottom - box.top  >= m_targetHeight;

    // If the buffer is exactly what the window shows, which is by far the most
    // common case, present it directly instead of going through a back buffer.
    bool direct = covers && !box.left && !box.top
      && m_desc.Width == m_targetWidth && m_desc.Height == m_targetHeight
      && m_targetPresenter && SUCCEEDED(m_targetPresenter->SetPresentSource(m_buffer.ptr()));

    if (!direct) {
      Com<ID3D11Texture2D> target;

      if (FAILED(m_target->GetBuffer(0, __uuidof(ID3D11Texture2D), reinterpret_cast<void**>(&target))))
        return S_OK;

      Com<ID3D11DeviceContext> context;
      m_device->GetImmediateContext(&context);

      // The rest of the window shows nothing of this visual
      if (!covers) {
        Com<ID3D11RenderTargetView> rtv;

        if (SUCCEEDED(m_device->CreateRenderTargetView(target.ptr(), nullptr, &rtv))) {
          const FLOAT clear[4] = { 0.0f, 0.0f, 0.0f, 0.0f };
          context->ClearRenderTargetView(rtv.ptr(), clear);
        }
      }

      if (box.right > box.left && box.bottom > box.top)
        context->CopySubresourceRegion(target.ptr(), 0, UINT(dstX), UINT(dstY), 0, m_buffer.ptr(), 0, &box);
    }

    // The frame's dirty rectangles, where it is in the target, tell the target
    // what changed, when the frame is put there as the last one was: the
    // window system then takes only those parts again.
    const int placement[6] = { int(box.left), int(box.top), int(box.right), int(box.bottom), dstX, dstY };
    bool samePlacement = covers && std::equal(placement, placement + 6, m_lastPlacement);
    std::copy(placement, placement + 6, m_lastPlacement);

    UINT flags = Flags & ~(DXGI_PRESENT_RESTART | DXGI_PRESENT_DO_NOT_WAIT);

    if (samePlacement && pPresentParameters && pPresentParameters->DirtyRectsCount
     && pPresentParameters->pDirtyRects && !pPresentParameters->pScrollRect) {
      std::vector<RECT> rects;

      for (UINT i = 0; i < pPresentParameters->DirtyRectsCount; i++) {
        RECT r = pPresentParameters->pDirtyRects[i];
        r.left   = std::max<LONG>(r.left   - LONG(box.left) + dstX, 0);
        r.top    = std::max<LONG>(r.top    - LONG(box.top)  + dstY, 0);
        r.right  = std::min<LONG>(r.right  - LONG(box.left) + dstX, LONG(m_targetWidth));
        r.bottom = std::min<LONG>(r.bottom - LONG(box.top)  + dstY, LONG(m_targetHeight));

        if (r.left < r.right && r.top < r.bottom)
          rects.push_back(r);
      }

      if (!rects.empty()) {
        DXGI_PRESENT_PARAMETERS params = { };
        params.DirtyRectsCount = UINT(rects.size());
        params.pDirtyRects = rects.data();
        return m_target->Present1(SyncInterval, flags, &params);
      }
    }

    return m_target->Present(SyncInterval, flags);
  }


  HRESULT STDMETHODCALLTYPE DxgiCompositionSwapChain::QueryInterface(REFIID riid, void** ppvObject) {
    if (ppvObject == nullptr)
      return E_POINTER;

    *ppvObject = nullptr;

    if (riid == __uuidof(IUnknown)
     || riid == __uuidof(IDXGIObject)
     || riid == __uuidof(IDXGIDeviceSubObject)
     || riid == __uuidof(IDXGISwapChain)
     || riid == __uuidof(IDXGISwapChain1)
     || riid == __uuidof(IDXGISwapChain2)
     || riid == __uuidof(IDXGISwapChain3)
     || riid == __uuidof(IDXGISwapChain4)) {
      *ppvObject = ref(this);
      return S_OK;
    }

    if (riid == __uuidof(IWineDXGICompositionSwapChain)) {
      AddRef();
      *ppvObject = &m_wine;
      return S_OK;
    }

    if (riid == __uuidof(IDXGISwapChainMedia)) {
      *ppvObject = ref(&m_media);
      return S_OK;
    }

    if (riid == __uuidof(IDXGIVkSwapChainPartner)) {
      *ppvObject = ref(&m_partner);
      return S_OK;
    }

    if (logQueryInterfaceError(__uuidof(IDXGISwapChain4), riid)) {
      Logger::warn("DxgiCompositionSwapChain::QueryInterface: Unknown interface query");
      Logger::warn(str::format(riid));
    }

    return E_NOINTERFACE;
  }


  HRESULT STDMETHODCALLTYPE DxgiCompositionSwapChain::GetParent(REFIID riid, void** ppParent) {
    return m_factory->QueryInterface(riid, ppParent);
  }


  HRESULT STDMETHODCALLTYPE DxgiCompositionSwapChain::GetDevice(REFIID riid, void** ppDevice) {
    return m_device->QueryInterface(riid, ppDevice);
  }


  HRESULT STDMETHODCALLTYPE DxgiCompositionSwapChain::GetBuffer(UINT Buffer, REFIID riid, void** ppSurface) {
    if (!ppSurface)
      return E_POINTER;

    *ppSurface = nullptr;

    // Flip model: only the current back buffer can be written
    if (Buffer)
      return DXGI_ERROR_INVALID_CALL;

    std::lock_guard lock(m_mutex);

    if (!m_buffer)
      return DXGI_ERROR_INVALID_CALL;

    return m_buffer->QueryInterface(riid, ppSurface);
  }


  UINT STDMETHODCALLTYPE DxgiCompositionSwapChain::GetCurrentBackBufferIndex() {
    return 0;
  }


  HRESULT STDMETHODCALLTYPE DxgiCompositionSwapChain::GetContainingOutput(IDXGIOutput** ppOutput) {
    InitReturnPtr(ppOutput);

    if (!ppOutput)
      return E_INVALIDARG;

    Com<IDXGIDevice> dxgiDevice;
    Com<IDXGIAdapter> adapter;

    if (FAILED(m_device->QueryInterface(__uuidof(IDXGIDevice), reinterpret_cast<void**>(&dxgiDevice)))
     || FAILED(dxgiDevice->GetAdapter(&adapter)))
      return DXGI_ERROR_INVALID_CALL;

    return adapter->EnumOutputs(0, ppOutput);
  }


  HRESULT STDMETHODCALLTYPE DxgiCompositionSwapChain::GetDesc(DXGI_SWAP_CHAIN_DESC* pDesc) {
    if (!pDesc)
      return E_INVALIDARG;

    std::lock_guard lock(m_mutex);

    pDesc->BufferDesc.Width            = m_desc.Width;
    pDesc->BufferDesc.Height           = m_desc.Height;
    pDesc->BufferDesc.RefreshRate      = { 0, 1 };
    pDesc->BufferDesc.Format           = m_desc.Format;
    pDesc->BufferDesc.ScanlineOrdering = DXGI_MODE_SCANLINE_ORDER_UNSPECIFIED;
    pDesc->BufferDesc.Scaling          = DXGI_MODE_SCALING_UNSPECIFIED;
    pDesc->SampleDesc                  = m_desc.SampleDesc;
    pDesc->BufferUsage                 = m_desc.BufferUsage;
    pDesc->BufferCount                 = m_desc.BufferCount;
    pDesc->OutputWindow                = nullptr;
    pDesc->Windowed                    = TRUE;
    pDesc->SwapEffect                  = m_desc.SwapEffect;
    pDesc->Flags                       = m_desc.Flags;
    return S_OK;
  }


  HRESULT STDMETHODCALLTYPE DxgiCompositionSwapChain::GetDesc1(DXGI_SWAP_CHAIN_DESC1* pDesc) {
    if (!pDesc)
      return E_INVALIDARG;

    std::lock_guard lock(m_mutex);
    *pDesc = m_desc;
    return S_OK;
  }


  HRESULT STDMETHODCALLTYPE DxgiCompositionSwapChain::GetFullscreenState(BOOL* pFullscreen, IDXGIOutput** ppTarget) {
    if (pFullscreen)
      *pFullscreen = FALSE;

    if (ppTarget)
      *ppTarget = nullptr;

    return S_OK;
  }


  HRESULT STDMETHODCALLTYPE DxgiCompositionSwapChain::GetFullscreenDesc(DXGI_SWAP_CHAIN_FULLSCREEN_DESC* pDesc) {
    // Only swap chains for windows have one
    return DXGI_ERROR_INVALID_CALL;
  }


  HRESULT STDMETHODCALLTYPE DxgiCompositionSwapChain::GetHwnd(HWND* pHwnd) {
    if (pHwnd)
      *pHwnd = nullptr;

    return DXGI_ERROR_INVALID_CALL;
  }


  HRESULT STDMETHODCALLTYPE DxgiCompositionSwapChain::GetCoreWindow(REFIID refiid, void** ppUnk) {
    InitReturnPtr(ppUnk);
    return DXGI_ERROR_INVALID_CALL;
  }


  HRESULT STDMETHODCALLTYPE DxgiCompositionSwapChain::GetBackgroundColor(DXGI_RGBA* pColor) {
    if (!pColor)
      return E_INVALIDARG;

    *pColor = m_background;
    return S_OK;
  }


  HRESULT STDMETHODCALLTYPE DxgiCompositionSwapChain::GetRotation(DXGI_MODE_ROTATION* pRotation) {
    if (!pRotation)
      return E_INVALIDARG;

    *pRotation = DXGI_MODE_ROTATION_IDENTITY;
    return S_OK;
  }


  HRESULT STDMETHODCALLTYPE DxgiCompositionSwapChain::GetRestrictToOutput(IDXGIOutput** ppRestrictToOutput) {
    InitReturnPtr(ppRestrictToOutput);
    return S_OK;
  }


  HRESULT STDMETHODCALLTYPE DxgiCompositionSwapChain::GetFrameStatistics(DXGI_FRAME_STATISTICS* pStats) {
    if (!pStats)
      return E_INVALIDARG;

    LARGE_INTEGER now;
    QueryPerformanceCounter(&now);

    std::lock_guard lock(m_mutex);
    pStats->PresentCount        = m_presentCount;
    pStats->PresentRefreshCount = m_presentCount;
    pStats->SyncRefreshCount    = m_presentCount;
    pStats->SyncQPCTime         = now;
    pStats->SyncGPUTime.QuadPart = 0;

    // As on Windows, the first call says the statistics start here
    return std::exchange(m_statsDisjoint, false)
      ? DXGI_ERROR_FRAME_STATISTICS_DISJOINT : S_OK;
  }


  HRESULT STDMETHODCALLTYPE DxgiCompositionSwapChain::GetLastPresentCount(UINT* pLastPresentCount) {
    if (!pLastPresentCount)
      return E_INVALIDARG;

    std::lock_guard lock(m_mutex);
    *pLastPresentCount = m_presentCount;
    return S_OK;
  }


  BOOL STDMETHODCALLTYPE DxgiCompositionSwapChain::IsTemporaryMonoSupported() {
    return FALSE;
  }


  HRESULT STDMETHODCALLTYPE DxgiCompositionSwapChain::Present(UINT SyncInterval, UINT Flags) {
    return Present1(SyncInterval, Flags, nullptr);
  }


  HRESULT STDMETHODCALLTYPE DxgiCompositionSwapChain::Present1(
          UINT                      SyncInterval,
          UINT                      PresentFlags,
    const DXGI_PRESENT_PARAMETERS*  pPresentParameters) {
    if (SyncInterval > 4)
      return DXGI_ERROR_INVALID_CALL;

    if (PresentFlags & DXGI_PRESENT_TEST)
      return S_OK;

    std::lock_guard lock(m_mutex);

    // The whole buffer is shown; dirty rectangles say what changed.
    // DXGI_PRESENT_DO_NOT_SEQUENCE shows the last frame again, which the
    // target still shows: the buffer may hold a frame being drawn.
    if (!(PresentFlags & DXGI_PRESENT_DO_NOT_SEQUENCE)) {
      PresentToTarget(SyncInterval, PresentFlags, pPresentParameters);

      if (m_surface) {
        PresentToSurface();

        // A window's swap chain waits for the display, a surface handle does not
        if (!m_target)
          m_surface->Pace(SyncInterval);
      }
    }

    m_presentCount += 1;
    m_presentThread = GetCurrentThreadId();

    if (m_latencyEvent)
      ReleaseSemaphore(m_latencyEvent, 1, nullptr);

    return S_OK;
  }


  HRESULT STDMETHODCALLTYPE DxgiCompositionSwapChain::ResizeBuffers(
          UINT                      BufferCount,
          UINT                      Width,
          UINT                      Height,
          DXGI_FORMAT               NewFormat,
          UINT                      SwapChainFlags) {
    if (NewFormat != DXGI_FORMAT_UNKNOWN && !IsFormatSupported(NewFormat))
      return DXGI_ERROR_INVALID_CALL;

    std::lock_guard lock(m_mutex);
    DXGI_SWAP_CHAIN_DESC1 old = m_desc;

    if (BufferCount)
      m_desc.BufferCount = BufferCount;

    // A composition swap chain has no window to take a size from
    if (Width)
      m_desc.Width = Width;

    if (Height)
      m_desc.Height = Height;

    if (NewFormat != DXGI_FORMAT_UNKNOWN)
      m_desc.Format = NewFormat;

    m_desc.Flags = SwapChainFlags;
    m_sourceWidth = m_sourceHeight = 0;

    if (m_desc.Format != old.Format)
      ReleaseTarget();

    HRESULT hr = CreateBuffer();

    if (FAILED(hr)) {
      m_desc = old;
      CreateBuffer();
    }

    return hr;
  }


  HRESULT STDMETHODCALLTYPE DxgiCompositionSwapChain::ResizeBuffers1(
          UINT                      BufferCount,
          UINT                      Width,
          UINT                      Height,
          DXGI_FORMAT               Format,
          UINT                      SwapChainFlags,
    const UINT*                     pCreationNodeMask,
          IUnknown* const*          ppPresentQueue) {
    return ResizeBuffers(BufferCount, Width, Height, Format, SwapChainFlags);
  }


  HRESULT STDMETHODCALLTYPE DxgiCompositionSwapChain::ResizeTarget(const DXGI_MODE_DESC* pNewTargetParameters) {
    return DXGI_ERROR_INVALID_CALL;
  }


  HRESULT STDMETHODCALLTYPE DxgiCompositionSwapChain::SetFullscreenState(BOOL Fullscreen, IDXGIOutput* pTarget) {
    return Fullscreen ? DXGI_ERROR_INVALID_CALL : S_OK;
  }


  HRESULT STDMETHODCALLTYPE DxgiCompositionSwapChain::SetBackgroundColor(const DXGI_RGBA* pColor) {
    if (!pColor)
      return E_INVALIDARG;

    m_background = *pColor;
    return S_OK;
  }


  HRESULT STDMETHODCALLTYPE DxgiCompositionSwapChain::SetRotation(DXGI_MODE_ROTATION Rotation) {
    return Rotation == DXGI_MODE_ROTATION_IDENTITY ? S_OK : DXGI_ERROR_INVALID_CALL;
  }


  HANDLE STDMETHODCALLTYPE DxgiCompositionSwapChain::GetFrameLatencyWaitableObject() {
    HANDLE result = nullptr;

    if (m_latencyEvent && !DuplicateHandle(GetCurrentProcess(), m_latencyEvent,
        GetCurrentProcess(), &result, 0, FALSE, DUPLICATE_SAME_ACCESS))
      result = nullptr;

    return result;
  }


  HRESULT STDMETHODCALLTYPE DxgiCompositionSwapChain::GetMatrixTransform(DXGI_MATRIX_3X2_F* pMatrix) {
    if (!pMatrix)
      return E_INVALIDARG;

    std::lock_guard lock(m_mutex);
    *pMatrix = m_matrix;
    return S_OK;
  }


  HRESULT STDMETHODCALLTYPE DxgiCompositionSwapChain::GetMaximumFrameLatency(UINT* pMaxLatency) {
    if (!pMaxLatency)
      return E_INVALIDARG;

    if (!m_latencyEvent)
      return DXGI_ERROR_INVALID_CALL;

    *pMaxLatency = m_maxLatency;
    return S_OK;
  }


  HRESULT STDMETHODCALLTYPE DxgiCompositionSwapChain::GetSourceSize(UINT* pWidth, UINT* pHeight) {
    if (!pWidth || !pHeight)
      return E_INVALIDARG;

    std::lock_guard lock(m_mutex);
    *pWidth  = m_sourceWidth  ? m_sourceWidth  : m_desc.Width;
    *pHeight = m_sourceHeight ? m_sourceHeight : m_desc.Height;
    return S_OK;
  }


  HRESULT STDMETHODCALLTYPE DxgiCompositionSwapChain::SetMatrixTransform(const DXGI_MATRIX_3X2_F* pMatrix) {
    if (!pMatrix)
      return E_INVALIDARG;

    // Only a scale and a translation are allowed
    if (pMatrix->_12 != 0.0f || pMatrix->_21 != 0.0f || pMatrix->_11 <= 0.0f || pMatrix->_22 <= 0.0f)
      return DXGI_ERROR_INVALID_CALL;

    std::lock_guard lock(m_mutex);
    m_matrix = *pMatrix;
    return S_OK;
  }


  HRESULT STDMETHODCALLTYPE DxgiCompositionSwapChain::SetMaximumFrameLatency(UINT MaxLatency) {
    if (!m_latencyEvent || !MaxLatency || MaxLatency > DXGI_MAX_SWAP_CHAIN_BUFFERS)
      return DXGI_ERROR_INVALID_CALL;

    std::lock_guard lock(m_mutex);

    if (MaxLatency > m_maxLatency)
      ReleaseSemaphore(m_latencyEvent, MaxLatency - m_maxLatency, nullptr);

    m_maxLatency = MaxLatency;
    return S_OK;
  }


  HRESULT STDMETHODCALLTYPE DxgiCompositionSwapChain::SetSourceSize(UINT Width, UINT Height) {
    std::lock_guard lock(m_mutex);

    if (!Width || !Height || Width > m_desc.Width || Height > m_desc.Height)
      return DXGI_ERROR_INVALID_CALL;

    m_sourceWidth  = Width;
    m_sourceHeight = Height;
    return S_OK;
  }


  HRESULT STDMETHODCALLTYPE DxgiCompositionSwapChain::CheckColorSpaceSupport(
          DXGI_COLOR_SPACE_TYPE     ColorSpace,
          UINT*                     pColorSpaceSupport) {
    if (!pColorSpaceSupport)
      return E_INVALIDARG;

    bool supported = ColorSpace == DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709
      || (ColorSpace == DXGI_COLOR_SPACE_RGB_FULL_G10_NONE_P709 && m_desc.Format == DXGI_FORMAT_R16G16B16A16_FLOAT);

    *pColorSpaceSupport = supported ? DXGI_SWAP_CHAIN_COLOR_SPACE_SUPPORT_FLAG_PRESENT : 0;
    return S_OK;
  }


  HRESULT STDMETHODCALLTYPE DxgiCompositionSwapChain::SetColorSpace1(DXGI_COLOR_SPACE_TYPE ColorSpace) {
    UINT support = 0;
    CheckColorSpaceSupport(ColorSpace, &support);

    if (!support)
      return E_INVALIDARG;

    m_colorSpace = ColorSpace;
    return S_OK;
  }


  HRESULT STDMETHODCALLTYPE DxgiCompositionSwapChain::SetHDRMetaData(
          DXGI_HDR_METADATA_TYPE    Type,
          UINT                      Size,
          void*                     pMetaData) {
    return S_OK;
  }

}
