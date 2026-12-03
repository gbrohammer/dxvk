#pragma once

#include "dxgi_include.h"

namespace dxvk {

  /**
   * \brief IDXGISwapChainMedia of a swap chain
   *
   * Windows answers it for every swap chain: windowed with any swap
   * effect, and composition swap chains. There are no custom present
   * durations (both limits 0, which Windows reports where the display has
   * none, and SetPresentDuration still succeeds). The statistics are the
   * swap chain's own, and the mode is composed: Windows reports none only
   * while frames were presented and none shown yet, and a present counts
   * here at once (before any present, Windows' fields are all zero).
   */
  class DxgiSwapChainMedia : public IDXGISwapChainMedia {

  public:

    DxgiSwapChainMedia(IDXGISwapChain* pParent)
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

    HRESULT STDMETHODCALLTYPE GetFrameStatisticsMedia(DXGI_FRAME_STATISTICS_MEDIA* pStats) {
      if (!pStats)
        return E_INVALIDARG;

      DXGI_FRAME_STATISTICS stats = { };
      HRESULT hr = m_parent->GetFrameStatistics(&stats);

      if (FAILED(hr) && hr != DXGI_ERROR_FRAME_STATISTICS_DISJOINT)
        return hr;

      pStats->PresentCount            = stats.PresentCount;
      pStats->PresentRefreshCount     = stats.PresentRefreshCount;
      pStats->SyncRefreshCount        = stats.SyncRefreshCount;
      pStats->SyncQPCTime             = stats.SyncQPCTime;
      pStats->SyncGPUTime             = stats.SyncGPUTime;
      pStats->CompositionMode         = DXGI_FRAME_PRESENTATION_MODE_COMPOSED;
      pStats->ApprovedPresentDuration = 0;
      return hr;
    }

    HRESULT STDMETHODCALLTYPE SetPresentDuration(UINT Duration) {
      return S_OK;
    }

    HRESULT STDMETHODCALLTYPE CheckPresentDurationSupport(UINT DesiredPresentDuration,
            UINT* pClosestSmallerPresentDuration, UINT* pClosestLargerPresentDuration) {
      if (!pClosestSmallerPresentDuration || !pClosestLargerPresentDuration)
        return E_INVALIDARG;

      *pClosestSmallerPresentDuration = 0;
      *pClosestLargerPresentDuration  = 0;
      return S_OK;
    }

  private:

    IDXGISwapChain* m_parent;

  };

}
