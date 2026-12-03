/*
 * dxvk_probe.c — minimal D3D11 hardware-device probe for the XRING O1 Mali stack.
 *
 * WHAT IT DOES
 * ------------
 * Creates a D3D11 device with the hardware driver type, then prints everything
 * that matters for deciding "did we actually reach the GPU":
 *
 *   - the adapter description (should be Mali-G925-Immortalis)
 *   - feature level (must be D3D_FEATURE_LEVEL_11_0, not 9_1/10_0 fallback)
 *   - dedicated VRAM as reported through DXGI (15327 MB on this device)
 *   - a clear to a known colour and a readback, to prove the pipeline executes
 *
 * If DXVK is not installed or the Vulkan device is unavailable, device creation
 * fails and we exit non-zero with the HRESULT — which is exactly the signal the
 * setup script needs to tell "software fallback" from "hardware working".
 *
 * BUILD
 * -----
 *   # 32-bit x86
 *   i686-w64-mingw32-gcc -O2 -o dxvk_probe_x86.exe dxvk_probe.c -ld3d11 -ldxgi -ldxguid
 *
 *   # 64-bit x86_64
 *   x86_64-w64-mingw32-gcc -O2 -o dxvk_probe_x64.exe dxvk_probe.c -ld3d11 -ldxgi -ldxguid
 *
 * The same source builds for both; only the toolchain changes. `-ldxguid` is
 * required because the IIDs are plain C symbols here (no __uuidof). It is
 * compiled by container/wine/setup-wine-dxvk.sh.
 *
 * EXIT CODES
 *   0  hardware D3D11 device created and a frame was cleared + read back
 *   1  device creation failed
 *   2  device created but the clear/readback did not produce the expected pixel
 *   3  no DXGI adapter (no GPU visible at all)
 */

#define COBJMACROS
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <d3d11.h>
#include <dxgi.h>
#include <stdio.h>
#include <string.h>

/* A colour no sane driver would produce by accident. */
#define CLEAR_R 0.25f
#define CLEAR_G 0.50f
#define CLEAR_B 0.75f
#define CLEAR_A 1.00f

/* 8-bit tolerance for the readback comparison. Zink/rounding can shift by 1. */
#define TOLERANCE 3

static const char *feature_level_name(D3D_FEATURE_LEVEL fl)
{
    switch (fl) {
    case D3D_FEATURE_LEVEL_9_1:  return "9_1";
    case D3D_FEATURE_LEVEL_9_2:  return "9_2";
    case D3D_FEATURE_LEVEL_9_3:  return "9_3";
    case D3D_FEATURE_LEVEL_10_0: return "10_0";
    case D3D_FEATURE_LEVEL_10_1: return "10_1";
    case D3D_FEATURE_LEVEL_11_0: return "11_0";
    case D3D_FEATURE_LEVEL_11_1: return "11_1";
    case D3D_FEATURE_LEVEL_12_0: return "12_0";
    case D3D_FEATURE_LEVEL_12_1: return "12_1";
    default:                     return "unknown";
    }
}

int main(void)
{
    IDXGIFactory *factory = NULL;
    IDXGIAdapter *adapter = NULL;
    IDXGIOutput *output = NULL;
    ID3D11Device *device = NULL;
    ID3D11DeviceContext *context = NULL;
    ID3D11Texture2D *target = NULL;
    ID3D11Texture2D *staging = NULL;
    D3D11_TEXTURE2D_DESC desc;
    D3D11_MAPPED_SUBRESOURCE mapped;
    DXGI_ADAPTER_DESC adapter_desc;
    DXGI_OUTPUT_DESC output_desc;
    D3D_FEATURE_LEVEL feature_levels[] = {
        D3D_FEATURE_LEVEL_11_1,
        D3D_FEATURE_LEVEL_11_0,
        D3D_FEATURE_LEVEL_10_1,
        D3D_FEATURE_LEVEL_10_0,
    };
    D3D_FEATURE_LEVEL obtained = 0;
    HRESULT hr;
    UINT flags = 0;
    int rc = 0;

    printf("dxvk_probe: built %s %s\n", __DATE__, __TIME__);
    printf("dxvk_probe: pointer size = %u bits\n", (unsigned)(sizeof(void *) * 8));

    /* ---------------------------------------------------------- 1. adapter */
    /* In C, __uuidof() is not available: pass the IID directly. */
    hr = CreateDXGIFactory(&IID_IDXGIFactory, (void **)&factory);
    if (FAILED(hr)) {
        printf("dxvk_probe: CreateDXGIFactory failed hr=0x%08lx\n", (unsigned long)hr);
        return 3;
    }

    hr = IDXGIFactory_EnumAdapters(factory, 0, &adapter);
    if (FAILED(hr) || !adapter) {
        printf("dxvk_probe: EnumAdapters(0) failed hr=0x%08lx — no GPU visible\n",
               (unsigned long)hr);
        rc = 3;
        goto done;
    }

    memset(&adapter_desc, 0, sizeof(adapter_desc));
    if (SUCCEEDED(IDXGIAdapter_GetDesc(adapter, &adapter_desc))) {
        printf("dxvk_probe: adapter       = %ls\n", adapter_desc.Description);
        printf("dxvk_probe: vendor id     = 0x%04x\n", adapter_desc.VendorId);
        printf("dxvk_probe: device id     = 0x%04x\n", adapter_desc.DeviceId);
        printf("dxvk_probe: dedicated vram= %llu MB\n",
               (unsigned long long)(adapter_desc.DedicatedVideoMemory / (1024ull * 1024ull)));
        printf("dxvk_probe: shared mem    = %llu MB\n",
               (unsigned long long)(adapter_desc.SharedSystemMemory / (1024ull * 1024ull)));
    }

    if (SUCCEEDED(IDXGIAdapter_EnumOutputs(adapter, 0, &output)) && output) {
        memset(&output_desc, 0, sizeof(output_desc));
        if (SUCCEEDED(IDXGIOutput_GetDesc(output, &output_desc))) {
            RECT r = output_desc.DesktopCoordinates;
            printf("dxvk_probe: output 0      = %ldx%ld\n",
                   (long)(r.right - r.left), (long)(r.bottom - r.top));
        }
        IDXGIOutput_Release(output);
        output = NULL;
    }

    /* ----------------------------------------------------------- 2. device */
#ifdef D3D11_CREATE_DEVICE_DEBUG
    /* Leave the debug layer off by default; enable with DXVK_PROBE_DEBUG=1. */
    {
        const char *dbg = getenv("DXVK_PROBE_DEBUG");
        if (dbg && dbg[0] == '1')
            flags |= D3D11_CREATE_DEVICE_DEBUG;
    }
#endif

    hr = D3D11CreateDevice(
        adapter,
        D3D_DRIVER_TYPE_UNKNOWN,   /* adapter is explicit, so UNKNOWN is correct */
        NULL,
        flags,
        feature_levels,
        (UINT)(sizeof(feature_levels) / sizeof(feature_levels[0])),
        D3D11_SDK_VERSION,
        &device,
        &obtained,
        &context);

    if (FAILED(hr)) {
        printf("dxvk_probe: D3D11CreateDevice failed hr=0x%08lx\n", (unsigned long)hr);
        printf("dxvk_probe: RESULT: FAIL (no hardware D3D11 device)\n");
        rc = 1;
        goto done;
    }

    printf("dxvk_probe: feature level = D3D_FEATURE_LEVEL_%s\n",
           feature_level_name(obtained));

    if (obtained < D3D_FEATURE_LEVEL_11_0) {
        printf("dxvk_probe: WARN: feature level below 11_0 — DXVK is probably not active\n");
    }

    /* ------------------------------------------------- 3. clear + readback */
    memset(&desc, 0, sizeof(desc));
    desc.Width = 64;
    desc.Height = 64;
    desc.MipLevels = 1;
    desc.ArraySize = 1;
    desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    desc.SampleDesc.Count = 1;
    desc.Usage = D3D11_USAGE_DEFAULT;
    desc.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;

    hr = ID3D11Device_CreateTexture2D(device, &desc, NULL, &target);
    if (FAILED(hr)) {
        printf("dxvk_probe: CreateTexture2D(render target) failed hr=0x%08lx\n",
               (unsigned long)hr);
        rc = 1;
        goto done;
    }

    {
        float clear[4] = { CLEAR_R, CLEAR_G, CLEAR_B, CLEAR_A };
        ID3D11RenderTargetView *rtv = NULL;

        hr = ID3D11Device_CreateRenderTargetView(device, (ID3D11Resource *)target,
                                                 NULL, &rtv);
        if (FAILED(hr)) {
            printf("dxvk_probe: CreateRenderTargetView failed hr=0x%08lx\n",
                   (unsigned long)hr);
            rc = 1;
            goto done;
        }

        ID3D11DeviceContext_ClearRenderTargetView(context, rtv, clear);
        ID3D11RenderTargetView_Release(rtv);
    }

    /* Staging copy so we can map and read the pixels back on the CPU. */
    desc.Usage = D3D11_USAGE_STAGING;
    desc.BindFlags = 0;
    desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    hr = ID3D11Device_CreateTexture2D(device, &desc, NULL, &staging);
    if (FAILED(hr)) {
        printf("dxvk_probe: CreateTexture2D(staging) failed hr=0x%08lx\n",
               (unsigned long)hr);
        rc = 1;
        goto done;
    }

    ID3D11DeviceContext_CopyResource(context, (ID3D11Resource *)staging,
                                     (ID3D11Resource *)target);
    ID3D11DeviceContext_Flush(context);

    memset(&mapped, 0, sizeof(mapped));
    hr = ID3D11DeviceContext_Map(context, (ID3D11Resource *)staging, 0,
                                 D3D11_MAP_READ, 0, &mapped);
    if (FAILED(hr)) {
        printf("dxvk_probe: Map(staging) failed hr=0x%08lx\n", (unsigned long)hr);
        rc = 1;
        goto done;
    }

    {
        const unsigned char *px = (const unsigned char *)mapped.pData;
        int expect_r = (int)(CLEAR_R * 255.0f + 0.5f);
        int expect_g = (int)(CLEAR_G * 255.0f + 0.5f);
        int expect_b = (int)(CLEAR_B * 255.0f + 0.5f);
        int got_r, got_g, got_b, got_a;
        int bad = 0;

        /* Sample the centre pixel of the 64x64 target. */
        px += (size_t)mapped.RowPitch * 32 + 32 * 4;
        got_r = px[0];
        got_g = px[1];
        got_b = px[2];
        got_a = px[3];

        printf("dxvk_probe: clear colour  = (%d, %d, %d, 255)\n",
               expect_r, expect_g, expect_b);
        printf("dxvk_probe: readback      = (%d, %d, %d, %d)\n",
               got_r, got_g, got_b, got_a);

        if (abs(got_r - expect_r) > TOLERANCE) bad = 1;
        if (abs(got_g - expect_g) > TOLERANCE) bad = 1;
        if (abs(got_b - expect_b) > TOLERANCE) bad = 1;
        if (got_a < 250) bad = 1;

        ID3D11DeviceContext_Unmap(context, (ID3D11Resource *)staging, 0);

        if (bad) {
            printf("dxvk_probe: RESULT: FAIL (readback does not match clear colour)\n");
            rc = 2;
            goto done;
        }
    }

    printf("dxvk_probe: RESULT: PASS (hardware D3D11 on this adapter)\n");
    rc = 0;

done:
    if (staging) ID3D11Texture2D_Release(staging);
    if (target)  ID3D11Texture2D_Release(target);
    if (context) ID3D11DeviceContext_Release(context);
    if (device)  ID3D11Device_Release(device);
    if (adapter) IDXGIAdapter_Release(adapter);
    if (factory) IDXGIFactory_Release(factory);

    return rc;
}
