/* =============================================================================
 * u2604-probe.c — x86_64 Windows PE 综合探针（无外部依赖，供 Wave 2B 上机用）
 *
 * 目的：在 Hangover 11.16 (ARM64 wine + FEX/ARM64EC) 前缀内，把「桌面体验完善包」
 *       的效果变成机器可判定的证据：
 *
 *   1. DPI      : SetProcessDpiAwarenessContext + GetDeviceCaps(LOGPIXELSX) + GetDpiForSystem
 *   2. CJK 字体 : EnumFontFamiliesExA 枚举 + GetGlyphIndicesW(GGI_MARK_NONEXISTING_GLYPHS)
 *                 实测中文字形是否真的解析出来（0xFFFF = 缺字 = 方块乱码）
 *   3. 剪贴板   : OpenClipboard/EnumClipboardFormats/IsClipboardFormatAvailable（只读，不清空）
 *   4. 音频     : DirectSoundEnumerateA + WASAPI IMMDeviceEnumerator::EnumAudioEndpoints
 *                 —— 只枚举设备，绝不播放（AUDIO_PLAYBACK=never 是硬承诺）
 *   5. D3D11    : 可选 --d3d11-offscreen（离屏 clear+readback）/ --d3d11-window=N（真窗口 present）
 *                 验证 DXVK 2.7.1 arm64ec -> PanVK 链路
 *
 * 编译（PC 侧或容器内均可）:
 *   x86_64-w64-mingw32-gcc -O2 -o u2604-probe.exe u2604-probe.c \
 *       -ldsound -ld3d11 -ldxgi -lole32 -lgdi32 -luser32
 *
 * 约定：所有输出都是 KEY=VALUE 行；末尾 PROBE_END rc=<N>，N 为失败位掩码。
 * =============================================================================
 */
#define INITGUID
#define COBJMACROS
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <mmsystem.h>
#include <dsound.h>
#include <mmdeviceapi.h>
#include <d3d11.h>
#include <dxgi.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ------------------------------------------------------------------ 状态位 */
#define RC_FONT_CJK_MISSING   0x01u   /* 目标字体缺中文形 */
#define RC_FONT_NO_CJK        0x02u   /* 系统里没有任何 CJK 家族 */
#define RC_CLIPBOARD          0x04u   /* 剪贴板打不开 */
#define RC_AUDIO_ENUM         0x08u   /* 音频枚举失败 */
#define RC_D3D11              0x10u   /* D3D11 链路失败 */
#define RC_DPI                0x20u   /* DPI 探测异常 */

static unsigned g_rc = 0;

static void kv_str(const char *k, const char *v)
{
    printf("%s=%s\n", k, v ? v : "");
}

/* ===================================================================== DPI */
typedef BOOL (WINAPI *PFN_SetProcessDpiAwarenessContext)(HANDLE);
typedef UINT (WINAPI *PFN_GetDpiForSystem)(void);

static void probe_dpi(void)
{
    HMODULE u32 = GetModuleHandleA("user32.dll");
    PFN_SetProcessDpiAwarenessContext pSpdac;
    PFN_GetDpiForSystem pGetDpi;
    HDC hdc;
    int logx, logy, hres, vres, bpp;

    printf("PROBE_DPI_BEGIN\n");
    pSpdac = (PFN_SetProcessDpiAwarenessContext)
        (void *)GetProcAddress(u32, "SetProcessDpiAwarenessContext");
    pGetDpi = (PFN_GetDpiForSystem)(void *)GetProcAddress(u32, "GetDpiForSystem");
    if (pSpdac) {
        /* DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2 == (HANDLE)-4 */
        BOOL ok = pSpdac((HANDLE)(LONG_PTR)-4);
        printf("SET_DPI_AWARE_V2=%d\n", (int)ok);
    } else {
        kv_str("SET_DPI_AWARE_V2", "unsupported");
    }

    hdc = GetDC(NULL);
    if (!hdc) {
        kv_str("DPI_DEVICE", "0x0");
        g_rc |= RC_DPI;
        printf("PROBE_DPI_END\n");
        return;
    }
    logx = GetDeviceCaps(hdc, LOGPIXELSX);
    logy = GetDeviceCaps(hdc, LOGPIXELSY);
    hres = GetDeviceCaps(hdc, HORZRES);
    vres = GetDeviceCaps(hdc, VERTRES);
    bpp  = GetDeviceCaps(hdc, BITSPIXEL);
    printf("DPI_DEVICE=%dx%d\n", logx, logy);
    printf("SCREEN_RES=%dx%d\n", hres, vres);
    printf("SCREEN_BPP=%d\n", bpp);
    printf("DPI_SCALE_PERCENT=%d\n", (logx * 100) / 96);
    if (pGetDpi)
        printf("DPI_SYSTEM=%u\n", (unsigned)pGetDpi());
    else
        kv_str("DPI_SYSTEM", "unsupported");
    ReleaseDC(NULL, hdc);

    if (logx <= 0 || logy <= 0)
        g_rc |= RC_DPI;
    printf("PROBE_DPI_END\n");
}

/* ============================================================ CJK 字体探测 */
static int g_font_total;
static int g_has_yahei;
static int g_has_simsun;
static int g_has_simhei;
static int g_has_noto;
static int g_has_gb2312;
static char g_notofamily[64];

static int CALLBACK FontEnumProc(const LOGFONTA *lf, const TEXTMETRICA *tm,
                                 DWORD type, LPARAM lp)
{
    const char *f;
    (void)tm;
    (void)type;
    (void)lp;
    if (!lf)
        return 1;
    f = lf->lfFaceName;
    g_font_total++;
    if (strstr(f, "YaHei")) g_has_yahei = 1;
    if (strstr(f, "SimSun")) g_has_simsun = 1;
    if (strstr(f, "SimHei")) g_has_simhei = 1;
    if (strstr(f, "Noto") && g_notofamily[0] == 0 && !strstr(f, "@")) {
        size_t n = strlen(f);
        if (n < sizeof(g_notofamily)) {
            memcpy(g_notofamily, f, n + 1);
            g_has_noto = 1;
        }
    }
    if (lf->lfCharSet == GB2312_CHARSET)
        g_has_gb2312 = 1;
    return 1;
}

static void probe_fonts(HDC hdc)
{
    LOGFONTA lf;

    printf("PROBE_FONTS_BEGIN\n");
    memset(&lf, 0, sizeof(lf));
    lf.lfCharSet = DEFAULT_CHARSET;
    lf.lfFaceName[0] = 0;
    EnumFontFamiliesExA(hdc, &lf, FontEnumProc, 0, 0);
    printf("FONT_TOTAL=%d\n", g_font_total);
    printf("FONT_HAS_YaHei=%d\n", g_has_yahei);
    printf("FONT_HAS_SimSun=%d\n", g_has_simsun);
    printf("FONT_HAS_SimHei=%d\n", g_has_simhei);
    printf("FONT_HAS_Noto=%d\n", g_has_noto);
    printf("FONT_HAS_GB2312_CHARSET=%d\n", g_has_gb2312);
    kv_str("FONT_NOTO_SAMPLE", g_notofamily);
    printf("PROBE_FONTS_END\n");
}

/* 逐字形实测：0xFFFF 表示该字没有字形 —— 即用户看到的方块 */
static int glyph_check(HDC hdc, const char *face)
{
    wchar_t test[16], wface[128];
    HFONT f, old;
    WORD glyphs[12];
    SIZE sz;
    int n, i, missing = 0, conv, wlen;
    char buf[128];

    /* "中文测试字体" */
    test[0] = 0x4E2D; test[1] = 0x6587; test[2] = 0x6D4B; test[3] = 0x8BD5;
    test[4] = 0x5B57; test[5] = 0x4F53; test[6] = 0;
    n = 6;

    wlen = MultiByteToWideChar(CP_ACP, 0, face, -1, wface, 127);
    if (wlen <= 0)
        wface[0] = 0;
    else
        wface[127] = 0;

    f = CreateFontW(24, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
                    DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                    CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_DONTCARE, wface);
    if (!f) {
        printf("GLYPH_FONT_%s=create_failed\n", face);
        return 1;
    }
    old = (HFONT)SelectObject(hdc, f);
    conv = GetGlyphIndicesW(hdc, test, n, glyphs, GGI_MARK_NONEXISTING_GLYPHS);
    for (i = 0; i < n; i++)
        if (glyphs[i] == 0xFFFF)
            missing++;
    memset(&sz, 0, sizeof(sz));
    GetTextExtentPoint32W(hdc, test, n, &sz);
    SelectObject(hdc, old);
    DeleteObject(f);

    sprintf(buf, "missing=%d of %d (converted=%d) extent=%ldx%ld",
            missing, n, conv, (long)sz.cx, (long)sz.cy);
    printf("GLYPH_%s=%s\n", face, buf);
    return missing;
}

static void probe_glyphs(HDC hdc)
{
    int miss;
    printf("PROBE_GLYPH_BEGIN\n");
    miss = glyph_check(hdc, "Microsoft YaHei");
    if (g_has_simsun)
        miss += glyph_check(hdc, "SimSun");
    if (g_has_noto)
        miss += glyph_check(hdc, g_notofamily);
    printf("GLYPH_MISSING_TOTAL=%d\n", miss);
    if (miss > 0)
        g_rc |= RC_FONT_CJK_MISSING;
    if (!g_has_yahei && !g_has_noto && !g_has_gb2312)
        g_rc |= RC_FONT_NO_CJK;
    printf("PROBE_GLYPH_END\n");
}

/* ================================================================ 剪贴板 */
static void probe_clipboard(void)
{
    int opened = 0, formats = 0, uni = -1;
    UINT f = 0;

    printf("PROBE_CLIPBOARD_BEGIN\n");
    if (OpenClipboard(NULL)) {
        opened = 1;
        while ((f = EnumClipboardFormats(f)) != 0)
            formats++;
        uni = IsClipboardFormatAvailable(CF_UNICODETEXT) ? 1 : 0;
        CloseClipboard();
    }
    printf("CLIPBOARD_OPEN=%d\n", opened);
    printf("CLIPBOARD_FORMATS=%d\n", formats);
    printf("CLIPBOARD_HAS_UNICODETEXT=%d\n", uni);
    if (!opened)
        g_rc |= RC_CLIPBOARD;
    printf("PROBE_CLIPBOARD_END\n");
}

/* ============================================================ 键盘/IME */
static void probe_keyboard(void)
{
    printf("PROBE_KBD_BEGIN\n");
    printf("KEYBOARD_LAYOUTS=%u\n", (unsigned)GetKeyboardLayoutList(0, NULL));
    printf("KEYBOARD_KLID_DEFAULT=%lu\n",
           (unsigned long)(uintptr_t)GetKeyboardLayout(0));
    printf("PROBE_KBD_END\n");
}

/* ================================================================ 音频 */
static int g_ds_dev;
static char g_ds_buf[32];

static BOOL CALLBACK DSEnumProc(LPGUID guid, LPCSTR desc, LPCSTR module, LPVOID ctx)
{
    (void)guid;
    (void)module;
    (void)ctx;
    g_ds_dev++;
    sprintf(g_ds_buf, "DSOUND_DEVICE_%d", g_ds_dev);
    kv_str(g_ds_buf, desc ? desc : "(unnamed)");
    return TRUE;
}

static void probe_audio(void)
{
    HRESULT hr;
    IMMDeviceEnumerator *en = NULL;
    IMMDeviceCollection *col = NULL;
    IMMDevice *def = NULL;
    UINT n = 0;
    int com_inited = 0;

    printf("PROBE_AUDIO_BEGIN\n");
    kv_str("AUDIO_PLAYBACK", "never");
    kv_str("AUDIO_PLAY", "never");

    hr = DirectSoundEnumerateA(DSEnumProc, NULL);
    printf("DSOUND_ENUM_HR=0x%08lx\n", (unsigned long)hr);
    printf("DSOUND_DEVICES=%d\n", g_ds_dev);

    hr = CoInitializeEx(NULL, COINIT_MULTITHREADED);
    if (SUCCEEDED(hr) || hr == RPC_E_CHANGED_MODE)
        com_inited = 1;
    printf("COM_INIT=0x%08lx\n", (unsigned long)hr);

    if (com_inited) {
        hr = CoCreateInstance(&CLSID_MMDeviceEnumerator, NULL, CLSCTX_ALL,
                              &IID_IMMDeviceEnumerator, (void **)&en);
        printf("WASAPI_CO_CREATE=0x%08lx\n", (unsigned long)hr);
        if (SUCCEEDED(hr) && en) {
            hr = en->lpVtbl->EnumAudioEndpoints(en, eRender, DEVICE_STATE_ACTIVE, &col);
            printf("WASAPI_ENUM_HR=0x%08lx\n", (unsigned long)hr);
            if (SUCCEEDED(hr) && col) {
                col->lpVtbl->GetCount(col, &n);
                printf("WASAPI_RENDER_DEVICES=%u\n", (unsigned)n);
                col->lpVtbl->Release(col);
            }
            hr = en->lpVtbl->GetDefaultAudioEndpoint(en, eRender, eConsole, &def);
            printf("WASAPI_DEFAULT_HR=0x%08lx\n", (unsigned long)hr);
            if (def) {
                def->lpVtbl->Release(def);
            }
            en->lpVtbl->Release(en);
        }
        CoUninitialize();
    }

    if (g_ds_dev <= 0 || n == 0)
        g_rc |= RC_AUDIO_ENUM;
    printf("PROBE_AUDIO_END\n");
}

/* ================================================================ D3D11 */
static ID3D11Device *g_dev;
static ID3D11DeviceContext *g_ctx;

static void d3d11_adapter(void)
{
    IDXGIDevice *dxdev = NULL;
    IDXGIAdapter *ad = NULL;
    DXGI_ADAPTER_DESC d;
    char name[256];
    int i;

    memset(&d, 0, sizeof(d));
    if (FAILED(ID3D11Device_QueryInterface(g_dev, &IID_IDXGIDevice, (void **)&dxdev)))
        return;
    if (SUCCEEDED(IDXGIDevice_GetAdapter(dxdev, &ad))) {
        if (SUCCEEDED(IDXGIAdapter_GetDesc(ad, &d))) {
            for (i = 0; i < 127 && d.Description[i]; i++)
                name[i] = (char)d.Description[i];
            name[i] = 0;
            kv_str("ADAPTER_NAME", name);
            printf("ADAPTER_VENDOR=0x%04x DEVICE=0x%04x VRAM_MB=%lu\n",
                   (unsigned)d.VendorId, (unsigned)d.DeviceId,
                   (unsigned long)(d.DedicatedVideoMemory >> 20));
        }
        IDXGIAdapter_Release(ad);
    }
    IDXGIDevice_Release(dxdev);
}

static int d3d11_offscreen(void)
{
    D3D_FEATURE_LEVEL fl = 0;
    D3D_FEATURE_LEVEL want[2];
    HRESULT hr;
    D3D11_TEXTURE2D_DESC td;
    D3D11_RENDER_TARGET_VIEW_DESC rd;
    D3D11_MAPPED_SUBRESOURCE map;
    ID3D11Texture2D *tex = NULL, *stg = NULL;
    ID3D11RenderTargetView *rtv = NULL;
    float color[4] = { 0.25f, 0.75f, 0.5f, 1.0f };
    unsigned char px[4] = { 0, 0, 0, 0 };
    int rc = 0;

    printf("PROBE_D3D11_OFFSCREEN_BEGIN\n");
    want[0] = D3D_FEATURE_LEVEL_11_1;
    want[1] = D3D_FEATURE_LEVEL_11_0;
    hr = D3D11CreateDevice(NULL, D3D_DRIVER_TYPE_HARDWARE, NULL, 0, want, 2,
                           D3D11_SDK_VERSION, &g_dev, &fl, &g_ctx);
    printf("D3D11_DEVICE_HR=0x%08lx\n", (unsigned long)hr);
    printf("D3D11_FEATURE_LEVEL=0x%x\n", (unsigned)fl);
    if (FAILED(hr)) {
        g_rc |= RC_D3D11;
        kv_str("D3D11_RESULT", "FAIL:device");
        printf("PROBE_D3D11_OFFSCREEN_END\n");
        return 1;
    }
    d3d11_adapter();

    memset(&td, 0, sizeof(td));
    td.Width = 64; td.Height = 64; td.MipLevels = 1; td.ArraySize = 1;
    td.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    td.SampleDesc.Count = 1;
    td.Usage = D3D11_USAGE_DEFAULT;
    td.BindFlags = D3D11_BIND_RENDER_TARGET;

    hr = ID3D11Device_CreateTexture2D(g_dev, &td, NULL, &tex);
    printf("D3D11_CREATE_RT_HR=0x%08lx\n", (unsigned long)hr);
    if (FAILED(hr)) { g_rc |= RC_D3D11; kv_str("D3D11_RESULT", "FAIL:rt"); return 1; }

    memset(&rd, 0, sizeof(rd));
    rd.Format = td.Format;
    rd.ViewDimension = D3D11_RTV_DIMENSION_TEXTURE2D;
    hr = ID3D11Device_CreateRenderTargetView(g_dev, (ID3D11Resource *)tex, &rd, &rtv);
    printf("D3D11_CREATE_RTV_HR=0x%08lx\n", (unsigned long)hr);
    if (FAILED(hr)) { g_rc |= RC_D3D11; kv_str("D3D11_RESULT", "FAIL:rtv"); return 1; }

    ID3D11DeviceContext_ClearRenderTargetView(g_ctx, rtv, color);

    td.Usage = D3D11_USAGE_STAGING;
    td.BindFlags = 0;
    td.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    hr = ID3D11Device_CreateTexture2D(g_dev, &td, NULL, &stg);
    if (FAILED(hr)) { g_rc |= RC_D3D11; kv_str("D3D11_RESULT", "FAIL:staging"); return 1; }

    ID3D11DeviceContext_CopyResource(g_ctx, (ID3D11Resource *)stg, (ID3D11Resource *)tex);
    memset(&map, 0, sizeof(map));
    hr = ID3D11DeviceContext_Map(g_ctx, (ID3D11Resource *)stg, 0, D3D11_MAP_READ, 0, &map);
    printf("D3D11_MAP_HR=0x%08lx\n", (unsigned long)hr);
    if (FAILED(hr)) { g_rc |= RC_D3D11; kv_str("D3D11_RESULT", "FAIL:map"); return 1; }
    memcpy(px, map.pData, 4);
    ID3D11DeviceContext_Unmap(g_ctx, (ID3D11Resource *)stg, 0);

    printf("CLEAR_READBACK_PIXEL=%u,%u,%u,%u expect=64,191,128,255\n",
           px[0], px[1], px[2], px[3]);
    rc = (px[0] == 64 && px[1] == 191 && px[2] == 128) ? 0 : 1;
    kv_str("D3D11_OFFSCREEN_RESULT", rc == 0 ? "OK" : "FAIL:readback");
    if (rc != 0)
        g_rc |= RC_D3D11;

    ID3D11RenderTargetView_Release(rtv);
    ID3D11Texture2D_Release(tex);
    ID3D11Texture2D_Release(stg);
    printf("PROBE_D3D11_OFFSCREEN_END\n");
    return rc;
}

static LRESULT CALLBACK probe_wndproc(HWND h, UINT m, WPARAM w, LPARAM l)
{
    if (m == WM_DESTROY) { PostQuitMessage(0); return 0; }
    return DefWindowProcA(h, m, w, l);
}

static int d3d11_window(int frames)
{
    WNDCLASSA wc;
    HWND hwnd;
    RECT wrect = { 0, 0, 320, 240 };
    IDXGIDevice *dxdev = NULL;
    IDXGIAdapter *ad = NULL;
    IDXGIFactory *factory = NULL;
    IDXGISwapChain *sc = NULL;
    ID3D11Texture2D *backbuf = NULL;
    ID3D11RenderTargetView *rtv = NULL;
    DXGI_SWAP_CHAIN_DESC sd;
    HRESULT hr;
    int i, ok = 0, rc = 0;

    printf("PROBE_D3D11_WINDOW_BEGIN\n");
    memset(&wc, 0, sizeof(wc));
    wc.lpfnWndProc = probe_wndproc;
    wc.hInstance = GetModuleHandleA(NULL);
    wc.lpszClassName = "U2604Probe";
    RegisterClassA(&wc);
    AdjustWindowRect(&wrect, WS_OVERLAPPEDWINDOW, FALSE);
    hwnd = CreateWindowExA(0, "U2604Probe", "u2604-probe", WS_OVERLAPPEDWINDOW,
                           40, 40, wrect.right - wrect.left, wrect.bottom - wrect.top,
                           NULL, NULL, wc.hInstance, NULL);
    if (!hwnd) {
        kv_str("D3D11_WINDOW_RESULT", "FAIL:window");
        g_rc |= RC_D3D11;
        return 1;
    }
    ShowWindow(hwnd, SW_SHOW);
    kv_str("WINDOW_CREATED", "1");

    if (FAILED(ID3D11Device_QueryInterface(g_dev, &IID_IDXGIDevice, (void **)&dxdev))) {
        kv_str("D3D11_WINDOW_RESULT", "FAIL:qi");
        g_rc |= RC_D3D11;
        DestroyWindow(hwnd);
        return 1;
    }
    IDXGIDevice_GetAdapter(dxdev, &ad);
    if (FAILED(IDXGIAdapter_GetParent(ad, &IID_IDXGIFactory, (void **)&factory))) {
        kv_str("D3D11_WINDOW_RESULT", "FAIL:factory");
        g_rc |= RC_D3D11;
        IDXGIAdapter_Release(ad);
        IDXGIDevice_Release(dxdev);
        DestroyWindow(hwnd);
        return 1;
    }

    memset(&sd, 0, sizeof(sd));
    sd.BufferCount = 2;
    sd.BufferDesc.Width = 320;
    sd.BufferDesc.Height = 240;
    sd.BufferDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    sd.OutputWindow = hwnd;
    sd.SampleDesc.Count = 1;
    sd.Windowed = TRUE;
    sd.SwapEffect = DXGI_SWAP_EFFECT_DISCARD;

    hr = IDXGIFactory_CreateSwapChain(factory, (IUnknown *)g_dev, &sd, &sc);
    printf("D3D11_SWAPCHAIN_HR=0x%08lx\n", (unsigned long)hr);
    if (FAILED(hr) || !sc) {
        kv_str("D3D11_WINDOW_RESULT", "FAIL:swapchain");
        g_rc |= RC_D3D11;
        IDXGIFactory_Release(factory);
        IDXGIAdapter_Release(ad);
        IDXGIDevice_Release(dxdev);
        DestroyWindow(hwnd);
        return 1;
    }

    hr = IDXGISwapChain_GetBuffer(sc, 0, &IID_ID3D11Texture2D, (void **)&backbuf);
    printf("D3D11_GETBACKBUFFER_HR=0x%08lx\n", (unsigned long)hr);
    if (FAILED(hr) || !backbuf) {
        kv_str("D3D11_WINDOW_RESULT", "FAIL:backbuffer");
        g_rc |= RC_D3D11;
        IDXGISwapChain_Release(sc);
        IDXGIFactory_Release(factory);
        IDXGIAdapter_Release(ad);
        IDXGIDevice_Release(dxdev);
        DestroyWindow(hwnd);
        return 1;
    }
    if (FAILED(ID3D11Device_CreateRenderTargetView(g_dev, (ID3D11Resource *)backbuf,
                                                   NULL, &rtv))) {
        kv_str("D3D11_WINDOW_RESULT", "FAIL:rtv");
        g_rc |= RC_D3D11;
        backbuf->lpVtbl->Release(backbuf);
        IDXGISwapChain_Release(sc);
        IDXGIFactory_Release(factory);
        IDXGIAdapter_Release(ad);
        IDXGIDevice_Release(dxdev);
        DestroyWindow(hwnd);
        return 1;
    }

    for (i = 0; i < frames; i++) {
        float c[4] = { 0.1f, 0.2f + 0.1f * i, 0.6f, 1.0f };
        MSG msg;
        while (PeekMessageA(&msg, NULL, 0, 0, PM_REMOVE)) {
            TranslateMessage(&msg);
            DispatchMessageA(&msg);
        }
        ID3D11DeviceContext_ClearRenderTargetView(g_ctx, rtv, c);
        hr = IDXGISwapChain_Present(sc, 0, 0);
        printf("PRESENT[%d]=0x%08lx\n", i, (unsigned long)hr);
        if (FAILED(hr))
            break;
        ok++;
    }
    printf("SWAPCHAIN_RESULT=%s frames_presented=%d want=%d\n",
           ok == frames ? "OK" : "FAIL", ok, frames);
    kv_str("D3D11_WINDOW_RESULT", ok == frames ? "OK" : "FAIL:present");
    if (ok != frames)
        g_rc |= RC_D3D11;

    rtv->lpVtbl->Release(rtv);
    backbuf->lpVtbl->Release(backbuf);
    IDXGISwapChain_Release(sc);
    IDXGIFactory_Release(factory);
    IDXGIAdapter_Release(ad);
    IDXGIDevice_Release(dxdev);
    DestroyWindow(hwnd);
    printf("PROBE_D3D11_WINDOW_END\n");
    return rc;
}

/* ================================================================ main */
static void usage(void)
{
    printf("usage: u2604-probe.exe [--d3d11-offscreen] [--d3d11-window=N] [--d3d11-frames=N]\n");
}

int main(int argc, char **argv)
{
    int i, want_off = 0, want_win = 0, frames = 30, have_dev = 0;
    D3D_FEATURE_LEVEL fl = 0;
    D3D_FEATURE_LEVEL want[2];
    HRESULT hr;

    for (i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--d3d11-offscreen") == 0)
            want_off = 1;
        else if (strcmp(argv[i], "--d3d11-window") == 0)
            want_win = 1;
        else if (strncmp(argv[i], "--d3d11-window=", 15) == 0) {
            want_win = 1;
            frames = atoi(argv[i] + 15);
        } else if (strncmp(argv[i], "--d3d11-frames=", 15) == 0) {
            frames = atoi(argv[i] + 15);
        } else if (strcmp(argv[i], "--help") == 0 || strcmp(argv[i], "-h") == 0) {
            usage();
            return 0;
        } else {
            printf("UNKNOWN_ARG=%s\n", argv[i]);
            usage();
            return 2;
        }
    }
    if (frames <= 0)
        frames = 1;

    setvbuf(stdout, NULL, _IONBF, 0);
    printf("PROBE_START\n");
    printf("PROBE_ARCH=x86_64\n");
    printf("PROBE_BUILD=u2604-wine-polish\n");

    probe_dpi();
    {
        HDC hdc = GetDC(NULL);
        probe_fonts(hdc);
        probe_glyphs(hdc);
        ReleaseDC(NULL, hdc);
    }
    probe_clipboard();
    probe_keyboard();
    probe_audio();

    if (want_off || want_win) {
        want[0] = D3D_FEATURE_LEVEL_11_1;
        want[1] = D3D_FEATURE_LEVEL_11_0;
        hr = D3D11CreateDevice(NULL, D3D_DRIVER_TYPE_HARDWARE, NULL, 0, want, 2,
                               D3D11_SDK_VERSION, &g_dev, &fl, &g_ctx);
        printf("D3D11_DEVICE_HR=0x%08lx\n", (unsigned long)hr);
        printf("D3D11_FEATURE_LEVEL=0x%x\n", (unsigned)fl);
        if (SUCCEEDED(hr) && g_dev && g_ctx) {
            have_dev = 1;
            d3d11_adapter();
            if (want_off)
                d3d11_offscreen();
            if (want_win)
                d3d11_window(frames);
            ID3D11DeviceContext_Release(g_ctx);
            ID3D11Device_Release(g_dev);
            g_dev = NULL;
            g_ctx = NULL;
        } else {
            g_rc |= RC_D3D11;
            kv_str("D3D11_RESULT", "FAIL:device");
        }
        (void)have_dev;
    }

    printf("AUDIO_PLAYBACK=never\n");
    printf("PROBE_END rc=%u (0x%x)\n", g_rc, g_rc);
    return (int)g_rc;
}
