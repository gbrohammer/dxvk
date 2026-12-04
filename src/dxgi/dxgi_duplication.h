#pragma once

#include <vector>

#include <d3d11.h>

#include "dxgi_object.h"

namespace dxvk {

  /**
   * \brief Desktop duplication
   *
   * The output's picture, read through the screen DC: on Wine that is
   * what the compositor shows (sg-compositor's screen capture or KWin's
   * screencast) or the X server's picture. A frame is delivered when the
   * picture changed, with the changed areas as its dirty rectangles, or when
   * the pointer moved or changed its shape, as on Windows. The pointer is
   * not in the picture; its place and shape come with the frame.
   */
  class DxgiOutputDuplication : public DxgiObject<IDXGIOutputDuplication> {

  public:

    DxgiOutputDuplication(
            IDXGIOutput*          pOutput,
            HMONITOR              Monitor,
            ID3D11Device*         pDevice,
      const DXGI_OUTDUPL_DESC&    Desc,
      const RECT&                 Rect);

    ~DxgiOutputDuplication();

    /**
     * \brief Claims the output for this process
     *
     * Windows refuses a second duplication of an output in the
     * same process while the first exists (E_INVALIDARG).
     * \returns \c false if it is claimed already
     */
    static bool Claim(HMONITOR Monitor);

    HRESULT STDMETHODCALLTYPE QueryInterface(
            REFIID                riid,
            void**                ppvObject) final;

    HRESULT STDMETHODCALLTYPE GetParent(
            REFIID                riid,
            void**                ppParent) final;

    void STDMETHODCALLTYPE GetDesc(
            DXGI_OUTDUPL_DESC*    pDesc) final;

    HRESULT STDMETHODCALLTYPE AcquireNextFrame(
            UINT                  TimeoutInMilliseconds,
            DXGI_OUTDUPL_FRAME_INFO* pFrameInfo,
            IDXGIResource**       ppDesktopResource) final;

    HRESULT STDMETHODCALLTYPE GetFrameDirtyRects(
            UINT                  DirtyRectsBufferSize,
            RECT*                 pDirtyRectsBuffer,
            UINT*                 pDirtyRectsBufferSizeRequired) final;

    HRESULT STDMETHODCALLTYPE GetFrameMoveRects(
            UINT                  MoveRectsBufferSize,
            DXGI_OUTDUPL_MOVE_RECT* pMoveRectBuffer,
            UINT*                 pMoveRectsBufferSizeRequired) final;

    HRESULT STDMETHODCALLTYPE GetFramePointerShape(
            UINT                  PointerShapeBufferSize,
            void*                 pPointerShapeBuffer,
            UINT*                 pPointerShapeBufferSizeRequired,
            DXGI_OUTDUPL_POINTER_SHAPE_INFO* pPointerShapeInfo) final;

    HRESULT STDMETHODCALLTYPE MapDesktopSurface(
            DXGI_MAPPED_RECT*     pLockedRect) final;

    HRESULT STDMETHODCALLTYPE UnMapDesktopSurface() final;

    HRESULT STDMETHODCALLTYPE ReleaseFrame() final;

  private:

    Com<IDXGIOutput>        m_output;
    HMONITOR                m_monitor;
    Com<ID3D11Device>       m_device;
    DXGI_OUTDUPL_DESC       m_desc;
    RECT                    m_rect;

    /* the screen read */
    HDC                     m_memDC   = nullptr;
    HBITMAP                 m_bitmap  = nullptr;
    HGDIOBJ                 m_oldBitmap = nullptr;
    uint32_t*               m_bits    = nullptr;
    std::vector<uint32_t>   m_picture;      /* the last picture delivered */
    std::vector<RECT>       m_tiles;        /* changed pixels in each tile */
    bool                    m_havePicture = false;
    Com<ID3D11Texture2D>    m_texture;      /* the last picture's texture */
    LARGE_INTEGER           m_lastRead    = { };

    /* the pointer */
    HCURSOR                 m_cursor      = nullptr;
    POINT                   m_cursorPos   = { };
    bool                    m_cursorShown = false;
    bool                    m_cursorKnown = false;
    std::vector<uint8_t>    m_shape;
    DXGI_OUTDUPL_POINTER_SHAPE_INFO m_shapeInfo = { };

    /* the frame held by the application */
    bool                    m_frameHeld = false;
    std::vector<RECT>       m_dirty;
    bool                    m_shapeChanged = false;

    static constexpr LONG TileSize = 32;

    bool ReadScreen(std::vector<RECT>* pDirty);

    bool ReadPointer(DXGI_OUTDUPL_POINTER_POSITION* pPosition, bool* pShapeChanged);

    void ReadPointerShape(HCURSOR Cursor);

  };

}
