#include <algorithm>
#include <climits>
#include <cstring>
#include <mutex>

#include "dxgi_duplication.h"

#include "../wsi/wsi_monitor.h"

namespace dxvk {

  static dxvk::mutex           g_claimLock;
  static std::vector<HMONITOR> g_claimed;


  static int64_t QueryCounter() {
    LARGE_INTEGER now;
    QueryPerformanceCounter(&now);
    return now.QuadPart;
  }


  static int64_t CounterMs(int64_t Ticks) {
    LARGE_INTEGER freq;
    QueryPerformanceFrequency(&freq);
    return Ticks * 1000 / freq.QuadPart;
  }


  DxgiOutputDuplication::DxgiOutputDuplication(
          IDXGIOutput*          pOutput,
          HMONITOR              Monitor,
          ID3D11Device*         pDevice,
    const DXGI_OUTDUPL_DESC&    Desc,
    const RECT&                 Rect)
  : m_output(pOutput), m_monitor(Monitor), m_device(pDevice), m_desc(Desc), m_rect(Rect) {
    const LONG w = m_rect.right - m_rect.left;
    const LONG h = m_rect.bottom - m_rect.top;

    BITMAPINFO info = { };
    info.bmiHeader.biSize        = sizeof(info.bmiHeader);
    info.bmiHeader.biWidth       = w;
    info.bmiHeader.biHeight      = -h;
    info.bmiHeader.biPlanes      = 1;
    info.bmiHeader.biBitCount    = 32;
    info.bmiHeader.biCompression = BI_RGB;

    m_memDC  = CreateCompatibleDC(nullptr);
    m_bitmap = CreateDIBSection(m_memDC, &info, DIB_RGB_COLORS, reinterpret_cast<void**>(&m_bits), nullptr, 0);

    if (m_memDC && m_bitmap)
      m_oldBitmap = SelectObject(m_memDC, m_bitmap);

    m_picture.resize(size_t(w) * size_t(h));
    Logger::info(str::format("DXGI: Duplicating output ", w, "x", h, " at ", m_rect.left, ",", m_rect.top));
  }


  DxgiOutputDuplication::~DxgiOutputDuplication() {
    if (m_memDC) {
      if (m_oldBitmap)
        SelectObject(m_memDC, m_oldBitmap);
      DeleteDC(m_memDC);
    }

    if (m_bitmap)
      DeleteObject(m_bitmap);

    std::lock_guard<dxvk::mutex> lock(g_claimLock);
    auto entry = std::find(g_claimed.begin(), g_claimed.end(), m_monitor);

    if (entry != g_claimed.end())
      g_claimed.erase(entry);
  }


  bool DxgiOutputDuplication::Claim(HMONITOR Monitor) {
    std::lock_guard<dxvk::mutex> lock(g_claimLock);

    if (std::find(g_claimed.begin(), g_claimed.end(), Monitor) != g_claimed.end())
      return false;

    g_claimed.push_back(Monitor);
    return true;
  }


  HRESULT STDMETHODCALLTYPE DxgiOutputDuplication::QueryInterface(REFIID riid, void** ppvObject) {
    if (ppvObject == nullptr)
      return E_POINTER;

    *ppvObject = nullptr;

    if (riid == __uuidof(IUnknown)
     || riid == __uuidof(IDXGIObject)
     || riid == __uuidof(IDXGIOutputDuplication)) {
      *ppvObject = ref(this);
      return S_OK;
    }

    if (logQueryInterfaceError(__uuidof(IDXGIOutputDuplication), riid)) {
      Logger::warn("DxgiOutputDuplication::QueryInterface: Unknown interface query");
      Logger::warn(str::format(riid));
    }

    return E_NOINTERFACE;
  }


  HRESULT STDMETHODCALLTYPE DxgiOutputDuplication::GetParent(REFIID riid, void** ppParent) {
    return m_output->QueryInterface(riid, ppParent);
  }


  void STDMETHODCALLTYPE DxgiOutputDuplication::GetDesc(DXGI_OUTDUPL_DESC* pDesc) {
    if (pDesc)
      *pDesc = m_desc;
  }


  bool DxgiOutputDuplication::ReadScreen(std::vector<RECT>* pDirty) {
    const LONG w = m_rect.right - m_rect.left;
    const LONG h = m_rect.bottom - m_rect.top;

    if (!m_bits)
      return false;

    HDC screen = GetDC(nullptr);
    BOOL read = BitBlt(m_memDC, 0, 0, w, h, screen, m_rect.left, m_rect.top, SRCCOPY);
    ReleaseDC(nullptr, screen);
    GdiFlush();

    if (!read)
      return false;

    // The desktop is opaque. Compare it in tiles and note the changed
    // pixels' bounds in each tile; neighbouring changed tiles are merged
    // into the frame's dirty rectangles, as Windows reports the areas
    // that changed rather than one rectangle around all of them.
    const LONG cols = (w + TileSize - 1) / TileSize;
    const LONG rows = (h + TileSize - 1) / TileSize;

    m_tiles.assign(size_t(cols) * rows, RECT { LONG_MAX, LONG_MAX, LONG_MIN, LONG_MIN });
    bool any = false;

    for (LONG y = 0; y < h; y++) {
      uint32_t* src = m_bits + size_t(y) * w;
      uint32_t* dst = m_picture.data() + size_t(y) * w;
      RECT* tiles = &m_tiles[size_t(y / TileSize) * cols];

      for (LONG x = 0; x < w; x++)
        src[x] |= 0xff000000u;

      if (m_havePicture && !std::memcmp(src, dst, size_t(w) * 4))
        continue;

      for (LONG c = 0; c < cols; c++) {
        LONG x0 = c * TileSize, x1 = std::min(x0 + TileSize, w);

        if (m_havePicture && !std::memcmp(src + x0, dst + x0, size_t(x1 - x0) * 4))
          continue;

        LONG left = x0, right = x1;

        if (m_havePicture) {
          while (src[left] == dst[left])
            left++;
          while (src[right - 1] == dst[right - 1])
            right--;
        }

        RECT& t = tiles[c];
        t.left   = std::min(t.left, left);
        t.right  = std::max(t.right, right);
        t.top    = std::min(t.top, y);
        t.bottom = std::max(t.bottom, y + 1);
        any = true;
      }

      std::memcpy(dst, src, size_t(w) * 4);
    }

    if (!any)
      return false;

    // runs of changed tiles in a tile row, joined with the run of the same
    // columns in the row above
    struct Run { LONG c0, c1; size_t rect; };
    std::vector<Run> above, current;
    pDirty->clear();

    for (LONG r = 0; r < rows; r++) {
      const RECT* tiles = &m_tiles[size_t(r) * cols];
      current.clear();

      for (LONG c = 0; c < cols; ) {
        if (tiles[c].left == LONG_MAX) {
          c++;
          continue;
        }

        LONG c0 = c;
        RECT bounds = tiles[c];

        for (c++; c < cols && tiles[c].left != LONG_MAX; c++) {
          bounds.left   = std::min(bounds.left,   tiles[c].left);
          bounds.right  = std::max(bounds.right,  tiles[c].right);
          bounds.top    = std::min(bounds.top,    tiles[c].top);
          bounds.bottom = std::max(bounds.bottom, tiles[c].bottom);
        }

        size_t index = SIZE_MAX;

        for (const auto& run : above) {
          if (run.c0 == c0 && run.c1 == c)
            index = run.rect;
        }

        if (index != SIZE_MAX) {
          RECT& rect = (*pDirty)[index];
          rect.left   = std::min(rect.left,   bounds.left);
          rect.right  = std::max(rect.right,  bounds.right);
          rect.bottom = std::max(rect.bottom, bounds.bottom);
        } else {
          index = pDirty->size();
          pDirty->push_back(bounds);
        }

        current.push_back({ c0, c, index });
      }

      std::swap(above, current);
    }

    D3D11_TEXTURE2D_DESC desc = { };
    desc.Width            = w;
    desc.Height           = h;
    desc.MipLevels        = 1;
    desc.ArraySize        = 1;
    desc.Format           = DXGI_FORMAT_B8G8R8A8_UNORM;
    desc.SampleDesc.Count = 1;
    desc.Usage            = D3D11_USAGE_DEFAULT;
    desc.BindFlags        = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;

    D3D11_SUBRESOURCE_DATA data = { };
    data.pSysMem          = m_picture.data();
    data.SysMemPitch      = UINT(w) * 4;

    Com<ID3D11Texture2D> texture;

    if (FAILED(m_device->CreateTexture2D(&desc, &data, &texture))) {
      Logger::err("DxgiOutputDuplication: Failed to create the frame's texture");
      return false;
    }

    m_texture     = texture;
    m_havePicture = true;
    return true;
  }


  void DxgiOutputDuplication::ReadPointerShape(HCURSOR Cursor) {
    ICONINFO icon = { };

    // Another process's cursor may not be readable: the arrow then
    if (!Cursor || !GetIconInfo(Cursor, &icon)) {
      if (!GetIconInfo(LoadCursorW(nullptr, MAKEINTRESOURCEW(32512) /* IDC_ARROW */), &icon)) {
        m_shape.clear();
        m_shapeInfo = { };
        return;
      }
    }

    HDC screen = GetDC(nullptr);
    BITMAP bm = { };
    GetObjectW(icon.hbmColor ? icon.hbmColor : icon.hbmMask, sizeof(bm), &bm);

    BITMAPINFO info = { };
    info.bmiHeader.biSize        = sizeof(info.bmiHeader);
    info.bmiHeader.biWidth       = bm.bmWidth;
    info.bmiHeader.biHeight      = -bm.bmHeight;
    info.bmiHeader.biPlanes      = 1;
    info.bmiHeader.biCompression = BI_RGB;

    m_shapeInfo = { };
    m_shapeInfo.Width    = bm.bmWidth;
    m_shapeInfo.HotSpot  = { LONG(icon.xHotspot), LONG(icon.yHotspot) };

    if (icon.hbmColor) {
      // 32-bit BGRA; without alpha, the mask says what is transparent
      info.bmiHeader.biBitCount = 32;
      m_shapeInfo.Type   = DXGI_OUTDUPL_POINTER_SHAPE_TYPE_COLOR;
      m_shapeInfo.Height = bm.bmHeight;
      m_shapeInfo.Pitch  = bm.bmWidth * 4;
      m_shape.resize(size_t(m_shapeInfo.Pitch) * m_shapeInfo.Height);
      GetDIBits(screen, icon.hbmColor, 0, bm.bmHeight, m_shape.data(), &info, DIB_RGB_COLORS);

      bool alpha = false;

      for (size_t i = 3; i < m_shape.size() && !alpha; i += 4)
        alpha = m_shape[i] != 0;

      if (!alpha && icon.hbmMask) {
        std::vector<uint32_t> mask(size_t(bm.bmWidth) * bm.bmHeight);
        info.bmiHeader.biBitCount = 32;
        GetDIBits(screen, icon.hbmMask, 0, bm.bmHeight, mask.data(), &info, DIB_RGB_COLORS);

        for (size_t i = 0; i < mask.size(); i++)
          m_shape[i * 4 + 3] = (mask[i] & 0xffffff) ? 0 : 0xff;
      }
    } else {
      // monochrome: the AND mask above the XOR mask, one bit a pixel
      info.bmiHeader.biBitCount = 1;
      m_shapeInfo.Type   = DXGI_OUTDUPL_POINTER_SHAPE_TYPE_MONOCHROME;
      m_shapeInfo.Height = bm.bmHeight;
      m_shapeInfo.Pitch  = ((bm.bmWidth + 31) / 32) * 4;
      m_shape.resize(size_t(m_shapeInfo.Pitch) * m_shapeInfo.Height);

      struct { BITMAPINFOHEADER header; RGBQUAD colors[2]; } mono = { info.bmiHeader, { } };
      GetDIBits(screen, icon.hbmMask, 0, bm.bmHeight, m_shape.data(), reinterpret_cast<BITMAPINFO*>(&mono), DIB_RGB_COLORS);
    }

    ReleaseDC(nullptr, screen);

    if (icon.hbmColor)
      DeleteObject(icon.hbmColor);

    if (icon.hbmMask)
      DeleteObject(icon.hbmMask);
  }


  bool DxgiOutputDuplication::ReadPointer(DXGI_OUTDUPL_POINTER_POSITION* pPosition, bool* pShapeChanged) {
    CURSORINFO cursor = { };
    cursor.cbSize = sizeof(cursor);

    *pShapeChanged = false;

    if (!GetCursorInfo(&cursor))
      cursor.flags = 0;

    bool shown = (cursor.flags & CURSOR_SHOWING)
      && cursor.ptScreenPos.x >= m_rect.left && cursor.ptScreenPos.x < m_rect.right
      && cursor.ptScreenPos.y >= m_rect.top  && cursor.ptScreenPos.y < m_rect.bottom;

    if (shown && (!m_cursorKnown || cursor.hCursor != m_cursor)) {
      ReadPointerShape(cursor.hCursor);
      m_cursor = cursor.hCursor;
      *pShapeChanged = !m_shape.empty();
    }

    bool moved = !m_cursorKnown || shown != m_cursorShown
      || (shown && (cursor.ptScreenPos.x != m_cursorPos.x || cursor.ptScreenPos.y != m_cursorPos.y));

    m_cursorKnown = true;
    m_cursorShown = shown;

    if (shown)
      m_cursorPos = cursor.ptScreenPos;

    // the shape's top left corner, relative to the output
    pPosition->Visible    = shown;
    pPosition->Position.x = m_cursorPos.x - m_rect.left - m_shapeInfo.HotSpot.x;
    pPosition->Position.y = m_cursorPos.y - m_rect.top  - m_shapeInfo.HotSpot.y;
    return moved || *pShapeChanged;
  }


  HRESULT STDMETHODCALLTYPE DxgiOutputDuplication::AcquireNextFrame(
          UINT                  TimeoutInMilliseconds,
          DXGI_OUTDUPL_FRAME_INFO* pFrameInfo,
          IDXGIResource**       ppDesktopResource) {
    InitReturnPtr(ppDesktopResource);

    if (!pFrameInfo || !ppDesktopResource)
      return E_INVALIDARG;

    if (m_frameHeld)
      return DXGI_ERROR_INVALID_CALL;

    // a changed screen layout ends the duplication; the application makes a new one
    RECT rect = { };

    if (!wsi::getDesktopCoordinates(m_monitor, &rect)
     || rect.right - rect.left != m_rect.right - m_rect.left
     || rect.bottom - rect.top != m_rect.bottom - m_rect.top)
      return DXGI_ERROR_ACCESS_LOST;

    m_rect = rect;

    // one read a refresh at most
    uint32_t refresh = m_desc.ModeDesc.RefreshRate.Denominator
      ? m_desc.ModeDesc.RefreshRate.Numerator / m_desc.ModeDesc.RefreshRate.Denominator : 0;
    int64_t interval = 1000 / std::clamp(refresh, 1u, 60u);
    int64_t start = CounterMs(QueryCounter());

    for (;;) {
      int64_t now = CounterMs(QueryCounter());
      int64_t wait = CounterMs(m_lastRead.QuadPart) + interval - now;

      if (m_lastRead.QuadPart && wait > 0) {
        if (now + wait - start > int64_t(TimeoutInMilliseconds)) {
          if (now - start < int64_t(TimeoutInMilliseconds))
            Sleep(DWORD(start + TimeoutInMilliseconds - now));
          return DXGI_ERROR_WAIT_TIMEOUT;
        }

        Sleep(DWORD(wait));
      }

      m_lastRead.QuadPart = QueryCounter();

      std::vector<RECT> dirty;
      bool changed = ReadScreen(&dirty);

      DXGI_OUTDUPL_POINTER_POSITION position = { };
      bool shapeChanged = false;
      bool pointer = ReadPointer(&position, &shapeChanged);

      if ((changed || pointer) && m_texture != nullptr) {
        int64_t time = QueryCounter();

        *pFrameInfo = { };
        pFrameInfo->LastPresentTime.QuadPart     = changed ? time : 0;
        pFrameInfo->LastMouseUpdateTime.QuadPart = pointer ? time : 0;
        pFrameInfo->AccumulatedFrames            = changed ? 1 : 0;
        pFrameInfo->PointerPosition              = position;
        pFrameInfo->TotalMetadataBufferSize      = changed ? UINT(dirty.size() * sizeof(RECT)) : 0;
        pFrameInfo->PointerShapeBufferSize       = shapeChanged ? UINT(m_shape.size()) : 0;

        m_dirty = changed ? std::move(dirty) : std::vector<RECT>();

        m_shapeChanged = shapeChanged;
        m_frameHeld    = true;
        return m_texture->QueryInterface(__uuidof(IDXGIResource), reinterpret_cast<void**>(ppDesktopResource));
      }

      if (CounterMs(QueryCounter()) - start >= int64_t(TimeoutInMilliseconds)) {
        return DXGI_ERROR_WAIT_TIMEOUT;
      }
    }
  }


  HRESULT STDMETHODCALLTYPE DxgiOutputDuplication::GetFrameDirtyRects(
          UINT                  DirtyRectsBufferSize,
          RECT*                 pDirtyRectsBuffer,
          UINT*                 pDirtyRectsBufferSizeRequired) {
    if (!pDirtyRectsBufferSizeRequired)
      return E_INVALIDARG;

    if (!m_frameHeld)
      return DXGI_ERROR_INVALID_CALL;

    UINT size = UINT(m_dirty.size() * sizeof(RECT));
    *pDirtyRectsBufferSizeRequired = size;

    if (DirtyRectsBufferSize < size)
      return DXGI_ERROR_MORE_DATA;

    if (size) {
      if (!pDirtyRectsBuffer)
        return E_INVALIDARG;

      std::memcpy(pDirtyRectsBuffer, m_dirty.data(), size);
    }

    return S_OK;
  }


  HRESULT STDMETHODCALLTYPE DxgiOutputDuplication::GetFrameMoveRects(
          UINT                  MoveRectsBufferSize,
          DXGI_OUTDUPL_MOVE_RECT* pMoveRectBuffer,
          UINT*                 pMoveRectsBufferSizeRequired) {
    if (!pMoveRectsBufferSizeRequired)
      return E_INVALIDARG;

    if (!m_frameHeld)
      return DXGI_ERROR_INVALID_CALL;

    *pMoveRectsBufferSizeRequired = 0;
    return S_OK;
  }


  HRESULT STDMETHODCALLTYPE DxgiOutputDuplication::GetFramePointerShape(
          UINT                  PointerShapeBufferSize,
          void*                 pPointerShapeBuffer,
          UINT*                 pPointerShapeBufferSizeRequired,
          DXGI_OUTDUPL_POINTER_SHAPE_INFO* pPointerShapeInfo) {
    if (!pPointerShapeBufferSizeRequired || !pPointerShapeInfo)
      return E_INVALIDARG;

    if (!m_frameHeld)
      return DXGI_ERROR_INVALID_CALL;

    UINT size = UINT(m_shape.size());
    *pPointerShapeBufferSizeRequired = size;

    if (PointerShapeBufferSize < size)
      return DXGI_ERROR_MORE_DATA;

    if (size) {
      if (!pPointerShapeBuffer)
        return E_INVALIDARG;

      std::memcpy(pPointerShapeBuffer, m_shape.data(), size);
    }

    *pPointerShapeInfo = m_shapeInfo;
    return S_OK;
  }


  HRESULT STDMETHODCALLTYPE DxgiOutputDuplication::MapDesktopSurface(DXGI_MAPPED_RECT* pLockedRect) {
    // the desktop image is in video memory (DesktopImageInSystemMemory is FALSE)
    return DXGI_ERROR_INVALID_CALL;
  }


  HRESULT STDMETHODCALLTYPE DxgiOutputDuplication::UnMapDesktopSurface() {
    return DXGI_ERROR_INVALID_CALL;
  }


  HRESULT STDMETHODCALLTYPE DxgiOutputDuplication::ReleaseFrame() {
    if (!m_frameHeld)
      return DXGI_ERROR_INVALID_CALL;

    m_frameHeld = false;
    return S_OK;
  }

}
