#include <algorithm>

#include "dxgi_composition_surface.h"

namespace dxvk {

  DxgiCompositionSurface::DxgiCompositionSurface(ID3D11Device* pDevice)
  : m_device(pDevice) {

  }


  DxgiCompositionSurface::~DxgiCompositionSurface() {
    if (m_thread.joinable()) {
      { std::lock_guard lock(m_mutex);
        m_stop = true;
      }

      m_cond.notify_all();
      m_thread.join();
    }

    if (m_handle)
      CloseHandle(m_handle);

    if (m_event)
      CloseHandle(m_event);

    if (m_module)
      FreeLibrary(m_module);
  }


  HRESULT DxgiCompositionSurface::Initialize() {
    m_module = LoadLibraryW(L"dcomp.dll");

    if (!m_module)
      return E_NOTIMPL;

    auto create = reinterpret_cast<PFN_CreateSurfaceHandle>(
      reinterpret_cast<void*>(GetProcAddress(m_module, "DCompositionCreateSurfaceHandle")));
    m_present = reinterpret_cast<PFN_PresentPlaced>(
      reinterpret_cast<void*>(GetProcAddress(m_module, "__wine_dcomp_present_surface_handle_placed")));

    if (!create || !m_present) {
      Logger::warn("DXGI: dcomp cannot show swap chains in surface handles");
      return E_NOTIMPL;
    }

    Com<ID3D11Device5> device;
    HRESULT hr = m_device->QueryInterface(__uuidof(ID3D11Device5), reinterpret_cast<void**>(&device));

    if (SUCCEEDED(hr))
      hr = device->CreateFence(0, D3D11_FENCE_FLAG(0), __uuidof(ID3D11Fence), reinterpret_cast<void**>(&m_fence));

    if (FAILED(hr))
      return hr;

    m_event = CreateEventW(nullptr, FALSE, FALSE, nullptr);

    if (!m_event)
      return E_OUTOFMEMORY;

    // COMPOSITIONOBJECT_READ | COMPOSITIONOBJECT_WRITE, as Windows' handle has
    if (FAILED(hr = create(0x3, nullptr, &m_handle)))
      return hr;

    LARGE_INTEGER frequency;
    QueryPerformanceFrequency(&frequency);

    DEVMODEW mode = { };
    mode.dmSize = sizeof(mode);

    DWORD rate = EnumDisplaySettingsW(nullptr, ENUM_CURRENT_SETTINGS, &mode)
      && mode.dmDisplayFrequency > 1 ? mode.dmDisplayFrequency : 60;
    m_period = frequency.QuadPart / rate;

    m_thread = dxvk::thread([this] { Run(); });
    return S_OK;
  }


  HRESULT DxgiCompositionSurface::CreateTextures(UINT Width, UINT Height, DXGI_FORMAT Format) {
    // The old textures stay open until a frame in the new ones is shown, so
    // the new handles have other values
    auto textures = std::make_shared<Textures>();
    textures->width  = Width;
    textures->height = Height;
    textures->format = Format;

    D3D11_TEXTURE2D_DESC desc = { };
    desc.Width            = Width;
    desc.Height           = Height;
    desc.MipLevels        = 1;
    desc.ArraySize        = 1;
    desc.Format           = Format;
    desc.SampleDesc.Count = 1;
    desc.Usage            = D3D11_USAGE_DEFAULT;
    desc.BindFlags        = D3D11_BIND_SHADER_RESOURCE;
    desc.MiscFlags        = D3D11_RESOURCE_MISC_SHARED | D3D11_RESOURCE_MISC_SHARED_NTHANDLE;

    for (auto& e : textures->entries) {
      Com<IDXGIResource1> resource;
      HRESULT hr = m_device->CreateTexture2D(&desc, nullptr, &e.texture);

      if (SUCCEEDED(hr))
        hr = e.texture->QueryInterface(__uuidof(IDXGIResource1), reinterpret_cast<void**>(&resource));

      if (SUCCEEDED(hr))
        hr = resource->CreateSharedHandle(nullptr, DXGI_SHARED_RESOURCE_READ | DXGI_SHARED_RESOURCE_WRITE, nullptr, &e.handle);

      if (FAILED(hr)) {
        Logger::err(str::format("DXGI: Failed to create ", Width, "x", Height, " shared texture for a surface handle: ", hr));
        return hr;
      }
    }

    m_textures = std::move(textures);
    m_index = 0;
    return S_OK;
  }


  HRESULT DxgiCompositionSurface::Present(ID3D11Texture2D* pTexture, UINT Width, UINT Height,
      BOOL Opaque, const Placement& Where) {
    D3D11_TEXTURE2D_DESC desc;
    pTexture->GetDesc(&desc);

    // One frame at a time: the last one has to be named before the next is
    // written, or its texture could be written while it is drawn
    { std::unique_lock lock(m_mutex);
      m_cond.wait(lock, [this] { return !m_hasPending; });
    }

    if (!m_textures || m_textures->width != Width || m_textures->height != Height || m_textures->format != desc.Format) {
      HRESULT hr = CreateTextures(Width, Height, desc.Format);

      if (FAILED(hr))
        return hr;
    }

    Com<ID3D11DeviceContext> context;
    Com<ID3D11DeviceContext4> context4;
    m_device->GetImmediateContext(&context);

    HRESULT hr = context->QueryInterface(__uuidof(ID3D11DeviceContext4), reinterpret_cast<void**>(&context4));

    if (FAILED(hr))
      return hr;

    D3D11_BOX box = { 0, 0, 0, Width, Height, 1 };
    context->CopySubresourceRegion(m_textures->entries[m_index].texture.ptr(), 0, 0, 0, 0, pTexture, 0, &box);
    context4->Signal(m_fence.ptr(), ++m_value);
    context->Flush();

    { std::lock_guard lock(m_mutex);
      m_pending.textures  = m_textures;
      m_pending.index     = m_index;
      m_pending.value     = m_value;
      m_pending.opaque    = Opaque;
      m_pending.placement = Where;
      m_hasPending = true;
    }

    m_cond.notify_all();
    m_index = (m_index + 1) % UINT(m_textures->entries.size());
    return S_OK;
  }


  void DxgiCompositionSurface::Pace(UINT SyncInterval) {
    LARGE_INTEGER now;
    QueryPerformanceCounter(&now);

    // One frame may be queued
    m_due = std::max(m_due + LONGLONG(SyncInterval) * m_period, now.QuadPart);

    LARGE_INTEGER frequency;
    QueryPerformanceFrequency(&frequency);

    LONGLONG wait = m_due - m_period - now.QuadPart;

    if (SyncInterval && wait > 0)
      Sleep(DWORD(wait * 1000 / frequency.QuadPart) + 1);
  }


  void DxgiCompositionSurface::Run() {
    env::setThreadName("dxvk-surface");

    // The textures of the frame shown, which dcomp may still open
    std::shared_ptr<Textures> shown;

    while (true) {
      Frame frame;

      { std::unique_lock lock(m_mutex);
        m_cond.wait(lock, [this] { return m_hasPending || m_stop; });

        if (!m_hasPending)
          return;

        frame = std::move(m_pending);
      }

      if (SUCCEEDED(m_fence->SetEventOnCompletion(frame.value, m_event)))
        WaitForSingleObject(m_event, 1000);

      m_present(m_handle, frame.index, frame.textures->entries[frame.index].handle,
        frame.textures->width, frame.textures->height, frame.opaque, &frame.placement.scaleX);
      shown = std::move(frame.textures);

      { std::lock_guard lock(m_mutex);
        m_hasPending = false;
      }

      m_cond.notify_all();
    }
  }

}
