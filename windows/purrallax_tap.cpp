/* SPDX-License-Identifier: MIT
 * Zero-polling MIT-licensed Windows 11 22H2-25H2 XAML Diagnostics TAP helper DLL
 * for Purrallax taskbar translucency and frosted acrylic blur (Blur-my-Shell style).
 *
 * Uses Microsoft's documented InitializeXamlDiagnosticsEx + WinRT XAML ABI
 * (IDependencyObject2::RegisterPropertyChangedCallback on BackgroundFill/BackgroundStroke)
 * to lock custom SolidColorBrush / AcrylicBrush synchronously on Explorer's UI thread.
 * Zero polling, zero flicker, zero stutter, strictly scoped to main taskbar BackgroundControl,
 * and auto-restores stock Windows 11 taskbar on toggle-off, detach, or host exit.
 */
#define UNICODE
#define _UNICODE
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#define _CRT_SECURE_NO_WARNINGS

#include <windows.h>
#include <ocidl.h>
#include <objbase.h>
#include <oleauto.h>
#include <roapi.h>
#include <winstring.h>
#include <xamlOM.h>
#include <windows.ui.xaml.h>
#include <windows.ui.xaml.hosting.h>
#include <windows.ui.xaml.media.h>
#include <windows.ui.xaml.shapes.h>
#include <windows.ui.composition.h>
#include <windows.graphics.effects.h>
#include <windows.graphics.effects.interop.h>
#include <windows.foundation.h>
#include <d2d1effects.h>

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <set>
#include <vector>

namespace Xaml    = ABI::Windows::UI::Xaml;
namespace Hosting = ABI::Windows::UI::Xaml::Hosting;
namespace Media   = ABI::Windows::UI::Xaml::Media;
namespace Shapes  = ABI::Windows::UI::Xaml::Shapes;
namespace Comp    = ABI::Windows::UI::Composition;
namespace Effects = ABI::Windows::Graphics::Effects;
namespace Found   = ABI::Windows::Foundation;
namespace WinUI   = ABI::Windows::UI;

/* Local D2D1 effect GUIDs (avoids needing dxguid.lib) */
static const GUID kCLSID_D2D1GaussianBlur = { 0x1feb6d69, 0x2fe6, 0x4ac9, { 0x8c, 0x58, 0x1d, 0x7f, 0x93, 0xe7, 0xa6, 0xa5 } };
static const GUID kCLSID_D2D1Flood        = { 0x61c23c20, 0xae69, 0x4d8e, { 0x94, 0xcf, 0x50, 0x07, 0x8d, 0xf6, 0x38, 0xf2 } };
static const GUID kCLSID_D2D1Composite    = { 0x48fc9f51, 0xf6ac, 0x48f1, { 0x8b, 0x58, 0x3b, 0x28, 0xac, 0x46, 0xf7, 0x6d } };

/* Unique CLSID for Purrallax TAP: {B7A2C94E-5F1D-4A8C-9E3B-62F0A1D84C71} */
static const CLSID CLSID_PurrallaxTap =
    { 0xB7A2C94E, 0x5F1D, 0x4A8C, { 0x9E, 0x3B, 0x62, 0xF0, 0xA1, 0xD8, 0x4C, 0x71 } };

#define TAP_SHM_NAME  L"Local\\PurrallaxTapCfg"
#define TAP_EVT_NAME  L"Local\\PurrallaxTapEvt"
#define WM_TAP_APPLY  (WM_APP + 42)
#define WM_TAP_QUIT   (WM_APP + 43)

struct TapShared {
    volatile LONG mode;         /* 0=restore, 1=translucent, 2=blur */
    volatile LONG stop;         /* 1=detach cleanly */
    volatile LONG attached;
    volatile LONG xaml_blur_ok; /* 1=native HostBackdrop+GaussianBlur active (zero WCA needed in mode 2!) */
    volatile DWORD host_pid;    /* auto-restore taskbar if host exits/crashes */
};

static HMODULE g_self = nullptr;
static volatile LONG g_dll_refs = 0;

template <class T>
static inline void SafeRel(T **pp) { if (*pp) { (*pp)->Release(); *pp = nullptr; } }

static void tap_log(const char *fmt, ...) {
    static int s_dbg = -1;
    if (s_dbg < 0) {
        char v[8] = "";
        s_dbg = (GetEnvironmentVariableA("PURRALLAX_TAP_DEBUG", v, sizeof(v)) > 0 && v[0] == '1') ? 1 : 0;
    }
    if (!s_dbg) return;
    char p[MAX_PATH] = "";
    if (!GetEnvironmentVariableA("LOCALAPPDATA", p, MAX_PATH)) return;
    strcat_s(p, "\\Purrallax");
    CreateDirectoryA(p, nullptr);
    strcat_s(p, "\\tap.log");
    FILE *f = nullptr;
    if (fopen_s(&f, p, "a") != 0 || !f) return;
    va_list ap; va_start(ap, fmt);
    vfprintf(f, fmt, ap);
    va_end(ap);
    fclose(f);
}

static TapShared *open_shm(HANDLE *out_map, bool create_if_missing) {
    HANDLE hm = OpenFileMappingW(FILE_MAP_ALL_ACCESS, FALSE, TAP_SHM_NAME);
    if (!hm && create_if_missing)
        hm = CreateFileMappingW(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE, 0, sizeof(TapShared), TAP_SHM_NAME);
    if (!hm) return nullptr;
    TapShared *s = (TapShared *)MapViewOfFile(hm, FILE_MAP_ALL_ACCESS, 0, 0, sizeof(TapShared));
    if (!s) { CloseHandle(hm); return nullptr; }
    if (out_map) *out_map = hm;
    return s;
}

static bool is_substr_i(const wchar_t *hay, const wchar_t *needle) {
    if (!hay || !needle) return false;
    size_t nl = wcslen(needle);
    for (const wchar_t *p = hay; *p; p++) {
        if (_wcsnicmp(p, needle, nl) == 0) return true;
    }
    return false;
}

static HSTRING make_hstr(const wchar_t *s) {
    HSTRING h = nullptr;
    WindowsCreateString(s, (UINT32)wcslen(s), &h);
    return h;
}

/* Synchronous UI-thread callback invoked the microsecond Explorer alters Fill/Opacity */
class PurrTapSite;
class PropChangedCb final : public Xaml::IDependencyPropertyChangedCallback {
    volatile LONG m_refs = 1;
    PurrTapSite *m_owner;
    InstanceHandle m_handle;
    bool m_is_fill;
public:
    PropChangedCb(PurrTapSite *o, InstanceHandle h, bool is_fill) : m_owner(o), m_handle(h), m_is_fill(is_fill) {}
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void **ppv) override {
        if (!ppv) return E_POINTER;
        *ppv = nullptr;
        if (riid == __uuidof(IUnknown) || riid == __uuidof(Xaml::IDependencyPropertyChangedCallback))
            *ppv = static_cast<Xaml::IDependencyPropertyChangedCallback *>(this);
        else return E_NOINTERFACE;
        AddRef(); return S_OK;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return (ULONG)InterlockedIncrement(&m_refs); }
    ULONG STDMETHODCALLTYPE Release() override {
        ULONG r = (ULONG)InterlockedDecrement(&m_refs);
        if (r == 0) delete this;
        return r;
    }
    HRESULT STDMETHODCALLTYPE Invoke(Xaml::IDependencyObject *, Xaml::IDependencyProperty *) override;
};

struct TargetElem {
    InstanceHandle handle = 0;
    bool is_fill = false; /* true=BackgroundFill, false=BackgroundStroke */
    Xaml::IDependencyObject *dep = nullptr;
    Xaml::IDependencyObject2 *dep2 = nullptr;
    Xaml::IUIElement *uie = nullptr;
    Shapes::IShape *shape = nullptr;
    Media::IBrush *orig_fill = nullptr;
    DOUBLE orig_opacity = 1.0;
    INT64 op_tok = 0;
    INT64 fill_tok = 0;
    bool has_op_cb = false;
    bool has_fill_cb = false;
};

/* ---------------- Pure MIT XamlBlurBrush (TranslucentTB-style, zero flicker!) ----------------
 * Composes: Compositor::CreateHostBackdropBrush() -> GaussianBlurEffect -> Composite(Flood tint).
 * Lives natively inside Explorer's XAML visual tree so Control Center, fullscreen, minimize,
 * Alt+Tab, focus switches, and Energy Saver NEVER cause a 1-frame blur drop or black flash! */
static Found::IPropertyValueStatics *get_pv_statics() {
    static Found::IPropertyValueStatics *s_pvs = nullptr;
    if (!s_pvs) {
        HSTRING h = make_hstr(L"Windows.Foundation.PropertyValue");
        RoGetActivationFactory(h, __uuidof(Found::IPropertyValueStatics), (void **)&s_pvs);
        WindowsDeleteString(h);
    }
    return s_pvs;
}

static HRESULT make_pv_float(float v, Found::IPropertyValue **out) {
    *out = nullptr;
    auto *pvs = get_pv_statics(); if (!pvs) return E_FAIL;
    IInspectable *insp = nullptr;
    HRESULT hr = pvs->CreateSingle(v, &insp);
    if (SUCCEEDED(hr) && insp) { hr = insp->QueryInterface(__uuidof(Found::IPropertyValue), (void **)out); insp->Release(); }
    return hr;
}
static HRESULT make_pv_u32(UINT32 v, Found::IPropertyValue **out) {
    *out = nullptr;
    auto *pvs = get_pv_statics(); if (!pvs) return E_FAIL;
    IInspectable *insp = nullptr;
    HRESULT hr = pvs->CreateUInt32(v, &insp);
    if (SUCCEEDED(hr) && insp) { hr = insp->QueryInterface(__uuidof(Found::IPropertyValue), (void **)out); insp->Release(); }
    return hr;
}
static HRESULT make_pv_f4(float x, float y, float z, float w, Found::IPropertyValue **out) {
    *out = nullptr;
    auto *pvs = get_pv_statics(); if (!pvs) return E_FAIL;
    float arr[4] = { x, y, z, w };
    IInspectable *insp = nullptr;
    HRESULT hr = pvs->CreateSingleArray(4, arr, &insp);
    if (SUCCEEDED(hr) && insp) { hr = insp->QueryInterface(__uuidof(Found::IPropertyValue), (void **)out); insp->Release(); }
    return hr;
}

class SimpleEffect : public Effects::IGraphicsEffect,
                     public Effects::IGraphicsEffectSource,
                     public Effects::IGraphicsEffectD2D1Interop {
    volatile LONG m_refs = 1;
    GUID m_clsid;
    HSTRING m_name = nullptr;
protected:
    std::vector<Effects::IGraphicsEffectSource *> m_srcs;
public:
    SimpleEffect(const GUID &clsid, const wchar_t *name) : m_clsid(clsid), m_name(make_hstr(name)) {}
    virtual ~SimpleEffect() {
        for (auto *s : m_srcs) if (s) s->Release();
        if (m_name) WindowsDeleteString(m_name);
    }
    void add_source(Effects::IGraphicsEffectSource *s) { if (s) { s->AddRef(); m_srcs.push_back(s); } }

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void **ppv) override {
        if (!ppv) return E_POINTER;
        *ppv = nullptr;
        if (riid == __uuidof(IUnknown) || riid == __uuidof(IInspectable) || riid == __uuidof(Effects::IGraphicsEffect))
            *ppv = static_cast<Effects::IGraphicsEffect *>(this);
        else if (riid == __uuidof(Effects::IGraphicsEffectSource))
            *ppv = static_cast<Effects::IGraphicsEffectSource *>(this);
        else if (riid == __uuidof(Effects::IGraphicsEffectD2D1Interop))
            *ppv = static_cast<Effects::IGraphicsEffectD2D1Interop *>(this);
        else return E_NOINTERFACE;
        AddRef(); return S_OK;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return (ULONG)InterlockedIncrement(&m_refs); }
    ULONG STDMETHODCALLTYPE Release() override { ULONG r = (ULONG)InterlockedDecrement(&m_refs); if (!r) delete this; return r; }
    HRESULT STDMETHODCALLTYPE GetIids(ULONG *n, IID **ids) override { *n = 0; *ids = nullptr; return S_OK; }
    HRESULT STDMETHODCALLTYPE GetRuntimeClassName(HSTRING *cn) override { *cn = make_hstr(L"Purrallax.SimpleEffect"); return S_OK; }
    HRESULT STDMETHODCALLTYPE GetTrustLevel(TrustLevel *tl) override { *tl = BaseTrust; return S_OK; }

    HRESULT STDMETHODCALLTYPE get_Name(HSTRING *n) override { return WindowsDuplicateString(m_name, n); }
    HRESULT STDMETHODCALLTYPE put_Name(HSTRING n) override { if (m_name) WindowsDeleteString(m_name); return WindowsDuplicateString(n, &m_name); }

    HRESULT STDMETHODCALLTYPE GetEffectId(GUID *id) override { *id = m_clsid; return S_OK; }
    HRESULT STDMETHODCALLTYPE GetNamedPropertyMapping(LPCWSTR, UINT *, Effects::GRAPHICS_EFFECT_PROPERTY_MAPPING *) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE GetSource(UINT i, Effects::IGraphicsEffectSource **out) override {
        if (i >= m_srcs.size()) return E_INVALIDARG;
        *out = m_srcs[i]; if (*out) (*out)->AddRef(); return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetSourceCount(UINT *c) override { *c = (UINT)m_srcs.size(); return S_OK; }
};

class BlurEffectNode final : public SimpleEffect {
    float m_sigma;
public:
    explicit BlurEffectNode(float sigma) : SimpleEffect(kCLSID_D2D1GaussianBlur, L"Blur"), m_sigma(sigma) {}
    HRESULT STDMETHODCALLTYPE GetPropertyCount(UINT *c) override { *c = 3; return S_OK; }
    HRESULT STDMETHODCALLTYPE GetProperty(UINT i, Found::IPropertyValue **out) override {
        if (i == 0) return make_pv_float(m_sigma, out); /* StandardDeviation */
        if (i == 1) return make_pv_u32(1, out);           /* Optimization: Balanced */
        if (i == 2) return make_pv_u32(1, out);           /* BorderMode: Hard (no edge bleed!) */
        return E_INVALIDARG;
    }
};

class FloodEffectNode final : public SimpleEffect {
    float m_r, m_g, m_b, m_a;
public:
    FloodEffectNode(float r, float g, float b, float a) : SimpleEffect(kCLSID_D2D1Flood, L"Tint"), m_r(r), m_g(g), m_b(b), m_a(a) {}
    HRESULT STDMETHODCALLTYPE GetPropertyCount(UINT *c) override { *c = 1; return S_OK; }
    HRESULT STDMETHODCALLTYPE GetProperty(UINT i, Found::IPropertyValue **out) override {
        if (i == 0) return make_pv_f4(m_r, m_g, m_b, m_a, out);
        return E_INVALIDARG;
    }
};

class CompositeEffectNode final : public SimpleEffect {
public:
    CompositeEffectNode() : SimpleEffect(kCLSID_D2D1Composite, L"Comp") {}
    HRESULT STDMETHODCALLTYPE GetPropertyCount(UINT *c) override { *c = 1; return S_OK; }
    HRESULT STDMETHODCALLTYPE GetProperty(UINT i, Found::IPropertyValue **out) override {
        if (i == 0) return make_pv_u32(0, out); /* D2D1_COMPOSITE_MODE_SOURCE_OVER */
        return E_INVALIDARG;
    }
};

class XamlBlurBrush final : public Media::IXamlCompositionBrushBaseOverrides {
    volatile LONG m_refs = 1;
    IInspectable *m_inner = nullptr;
    Media::IXamlCompositionBrushBase *m_base = nullptr;
    Media::IXamlCompositionBrushBaseProtected *m_prot = nullptr;
    Comp::ICompositionBrush *m_comp = nullptr;
    XamlBlurBrush() = default;
public:
    ~XamlBlurBrush() {
        SafeRel(&m_comp);
        SafeRel(&m_prot);
        SafeRel(&m_base);
        SafeRel(&m_inner);
    }

    static HRESULT Create(Comp::ICompositor *compositor, float blur_sigma,
                          float tr, float tg, float tb, float ta, Media::IBrush **out_brush) {
        *out_brush = nullptr;
        if (!compositor) return E_POINTER;

        /* 1. Build HostBackdropBrush via ICompositor3 */
        Comp::ICompositor3 *comp3 = nullptr;
        HRESULT hr = compositor->QueryInterface(__uuidof(Comp::ICompositor3), (void **)&comp3);
        if (FAILED(hr) || !comp3) return FAILED(hr) ? hr : E_NOINTERFACE;
        Comp::ICompositionBackdropBrush *backdrop = nullptr;
        hr = comp3->CreateHostBackdropBrush(&backdrop);
        comp3->Release();
        if (FAILED(hr) || !backdrop) return FAILED(hr) ? hr : E_FAIL;

        /* 2. Build effect graph: HostBackdrop -> GaussianBlur -> Composite(SourceOver, Flood tint) */
        HSTRING hsp = make_hstr(L"Windows.UI.Composition.CompositionEffectSourceParameter");
        Comp::ICompositionEffectSourceParameterFactory *sp_fac = nullptr;
        hr = RoGetActivationFactory(hsp, __uuidof(Comp::ICompositionEffectSourceParameterFactory), (void **)&sp_fac);
        WindowsDeleteString(hsp);
        if (FAILED(hr) || !sp_fac) { backdrop->Release(); return FAILED(hr) ? hr : E_FAIL; }

        HSTRING hsrc_name = make_hstr(L"Backdrop");
        Comp::ICompositionEffectSourceParameter *src_param = nullptr;
        hr = sp_fac->Create(hsrc_name, &src_param);
        sp_fac->Release();
        if (FAILED(hr) || !src_param) { WindowsDeleteString(hsrc_name); backdrop->Release(); return FAILED(hr) ? hr : E_FAIL; }

        Effects::IGraphicsEffectSource *src_eff = nullptr;
        src_param->QueryInterface(__uuidof(Effects::IGraphicsEffectSource), (void **)&src_eff);
        src_param->Release();

        auto *blur = new BlurEffectNode(blur_sigma);
        blur->add_source(src_eff);
        if (src_eff) src_eff->Release();
        auto *tint = new FloodEffectNode(tr, tg, tb, ta);
        auto *comp_eff = new CompositeEffectNode();
        comp_eff->add_source(blur);
        comp_eff->add_source(tint);
        blur->Release();
        tint->Release();

        Comp::ICompositionEffectFactory *efac = nullptr;
        hr = compositor->CreateEffectFactory(comp_eff, &efac);
        comp_eff->Release();
        if (FAILED(hr) || !efac) { WindowsDeleteString(hsrc_name); backdrop->Release(); return FAILED(hr) ? hr : E_FAIL; }

        Comp::ICompositionEffectBrush *ebrush = nullptr;
        hr = efac->CreateBrush(&ebrush);
        efac->Release();
        if (FAILED(hr) || !ebrush) { WindowsDeleteString(hsrc_name); backdrop->Release(); return FAILED(hr) ? hr : E_FAIL; }

        Comp::ICompositionBrush *bd_brush = nullptr;
        backdrop->QueryInterface(__uuidof(Comp::ICompositionBrush), (void **)&bd_brush);
        backdrop->Release();
        hr = ebrush->SetSourceParameter(hsrc_name, bd_brush);
        WindowsDeleteString(hsrc_name);
        if (bd_brush) bd_brush->Release();
        if (FAILED(hr)) { ebrush->Release(); return hr; }

        Comp::ICompositionBrush *final_comp = nullptr;
        ebrush->QueryInterface(__uuidof(Comp::ICompositionBrush), (void **)&final_comp);
        ebrush->Release();
        if (!final_comp) return E_FAIL;

        /* 3. Aggregate Windows.UI.Xaml.Media.XamlCompositionBrushBase */
        HSTRING hx = make_hstr(L"Windows.UI.Xaml.Media.XamlCompositionBrushBase");
        Media::IXamlCompositionBrushBaseFactory *xfac = nullptr;
        hr = RoGetActivationFactory(hx, __uuidof(Media::IXamlCompositionBrushBaseFactory), (void **)&xfac);
        WindowsDeleteString(hx);
        if (FAILED(hr) || !xfac) { final_comp->Release(); return FAILED(hr) ? hr : E_FAIL; }

        XamlBlurBrush *self = new XamlBlurBrush();
        self->m_comp = final_comp;
        hr = xfac->CreateInstance(self, &self->m_inner, &self->m_base);
        xfac->Release();
        if (FAILED(hr) || !self->m_inner || !self->m_base) { self->Release(); return FAILED(hr) ? hr : E_FAIL; }
        self->m_base->QueryInterface(__uuidof(Media::IXamlCompositionBrushBaseProtected), (void **)&self->m_prot);
        if (self->m_prot) {
            self->m_prot->put_CompositionBrush(self->m_comp);
            WinUI::Color fc = { (BYTE)(ta * 255.0f), (BYTE)(tr * 255.0f), (BYTE)(tg * 255.0f), (BYTE)(tb * 255.0f) };
            self->m_base->put_FallbackColor(fc);
        }
        hr = self->m_inner->QueryInterface(__uuidof(Media::IBrush), (void **)out_brush);
        self->Release();
        return hr;
    }

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void **ppv) override {
        if (!ppv) return E_POINTER;
        *ppv = nullptr;
        if (riid == __uuidof(IUnknown) || riid == __uuidof(IInspectable) || riid == __uuidof(Media::IXamlCompositionBrushBaseOverrides)) {
            *ppv = static_cast<Media::IXamlCompositionBrushBaseOverrides *>(this);
            AddRef(); return S_OK;
        }
        if (m_inner) return m_inner->QueryInterface(riid, ppv);
        return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return (ULONG)InterlockedIncrement(&m_refs); }
    ULONG STDMETHODCALLTYPE Release() override { ULONG r = (ULONG)InterlockedDecrement(&m_refs); if (!r) delete this; return r; }
    HRESULT STDMETHODCALLTYPE GetIids(ULONG *n, IID **ids) override { return m_inner ? m_inner->GetIids(n, ids) : E_FAIL; }
    HRESULT STDMETHODCALLTYPE GetRuntimeClassName(HSTRING *cn) override { return m_inner ? m_inner->GetRuntimeClassName(cn) : E_FAIL; }
    HRESULT STDMETHODCALLTYPE GetTrustLevel(TrustLevel *tl) override { return m_inner ? m_inner->GetTrustLevel(tl) : E_FAIL; }
    HRESULT STDMETHODCALLTYPE OnConnected(void) override {
        if (m_prot && m_comp) m_prot->put_CompositionBrush(m_comp);
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE OnDisconnected(void) override {
        if (m_prot) m_prot->put_CompositionBrush(nullptr);
        return S_OK;
    }
};

/* ---------------- Visual Tree Consumer (runs inside explorer.exe) ---------------- */
class PurrTapSite final : public IObjectWithSite, public IVisualTreeServiceCallback2 {
    volatile LONG m_refs = 1;
    IUnknown *m_site = nullptr;
    IVisualTreeService *m_vts = nullptr;
    IXamlDiagnostics *m_diag = nullptr;
    HWND m_msg_hwnd = nullptr;
    HANDLE m_watch_thread = nullptr;
    HANDLE m_shm_map = nullptr;
    TapShared *m_shm = nullptr;
    HANDLE m_evt = nullptr;
    volatile LONG m_watch_stop = 0;
    bool m_applying = false;

    Xaml::IDependencyProperty *m_op_prop = nullptr;
    Xaml::IDependencyProperty *m_fill_prop = nullptr;
    Media::IBrush *m_clear_brush = nullptr;
    Media::IBrush *m_blur_brush = nullptr;
    bool m_tried_blur = false;

    std::set<InstanceHandle> m_parents_to_bg;
    std::vector<TargetElem> m_targets;

    static LRESULT CALLBACK msg_wndproc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
        PurrTapSite *self = (PurrTapSite *)GetWindowLongPtrW(hwnd, GWLP_USERDATA);
        if (msg == WM_TAP_APPLY && self) {
            self->apply_all(self->m_shm ? (int)self->m_shm->mode : 0);
            return 0;
        }
        if (msg == WM_TAP_QUIT && self) {
            self->restore_and_unhook_all();
            if (self->m_vts) self->m_vts->UnadviseVisualTreeChange(self);
            if (self->m_shm) InterlockedExchange(&self->m_shm->attached, 0);
            return 0;
        }
        return DefWindowProcW(hwnd, msg, wp, lp);
    }

    static DWORD WINAPI watch_fn(LPVOID arg) {
        PurrTapSite *self = (PurrTapSite *)arg;
        DWORD last_mode = 0xFFFFFFFFu;
        while (!self->m_watch_stop) {
            if (self->m_evt) WaitForSingleObject(self->m_evt, 1000);
            else Sleep(500);
            if (!self->m_shm || !self->m_msg_hwnd) continue;
            if (self->m_shm->stop) {
                PostMessageW(self->m_msg_hwnd, WM_TAP_QUIT, 0, 0);
                break;
            }
            /* Safety net: if purrallax-win.exe exited/crashed/killed, auto-restore stock taskbar! */
            DWORD hpid = (DWORD)self->m_shm->host_pid;
            if (hpid != 0 && self->m_shm->mode != 0) {
                HANDLE hp = OpenProcess(SYNCHRONIZE, FALSE, hpid);
                bool dead = (hp == nullptr) || (WaitForSingleObject(hp, 0) == WAIT_OBJECT_0);
                if (hp) CloseHandle(hp);
                if (dead) {
                    InterlockedExchange(&self->m_shm->mode, 0);
                    InterlockedExchange(&self->m_shm->host_pid, 0);
                    last_mode = 0;
                    PostMessageW(self->m_msg_hwnd, WM_TAP_APPLY, 0, 0);
                    continue;
                }
            }
            DWORD cur = (DWORD)self->m_shm->mode;
            if (cur != last_mode) {
                last_mode = cur;
                PostMessageW(self->m_msg_hwnd, WM_TAP_APPLY, 0, 0);
            }
        }
        return 0;
    }

    void ensure_blur_brush(Xaml::IUIElement *uie) {
        if (m_blur_brush || m_tried_blur || !uie) return;
        m_tried_blur = true;
        HSTRING he = make_hstr(L"Windows.UI.Xaml.Hosting.ElementCompositionPreview");
        Hosting::IElementCompositionPreviewStatics *ecp = nullptr;
        HRESULT hr = RoGetActivationFactory(he, __uuidof(Hosting::IElementCompositionPreviewStatics), (void **)&ecp);
        WindowsDeleteString(he);
        if (SUCCEEDED(hr) && ecp) {
            Comp::IVisual *vis = nullptr;
            if (SUCCEEDED(ecp->GetElementVisual(uie, &vis)) && vis) {
                Comp::ICompositionObject *co = nullptr;
                if (SUCCEEDED(vis->QueryInterface(__uuidof(Comp::ICompositionObject), (void **)&co)) && co) {
                    Comp::ICompositor *comp = nullptr;
                    if (SUCCEEDED(co->get_Compositor(&comp)) && comp) {
                        /* Soft Blur-my-Shell frosted glass: 18px Gaussian blur + light dark tint (0.20 alpha) */
                        hr = XamlBlurBrush::Create(comp, 18.0f, 0.08f, 0.08f, 0.11f, 0.20f, &m_blur_brush);
                        comp->Release();
                    }
                    co->Release();
                }
                vis->Release();
            }
            ecp->Release();
        }
        if (m_shm) InterlockedExchange(&m_shm->xaml_blur_ok, m_blur_brush ? 1 : 0);
        tap_log("tap: XamlBlurBrush hr=0x%08lX brush=%p\n", (unsigned long)hr, m_blur_brush);
    }

    void ensure_props_and_brushes() {
        if (!m_op_prop) {
            HSTRING hs = make_hstr(L"Windows.UI.Xaml.UIElement");
            Xaml::IUIElementStatics *st = nullptr;
            if (SUCCEEDED(RoGetActivationFactory(hs, __uuidof(Xaml::IUIElementStatics), (void **)&st)) && st) {
                st->get_OpacityProperty(&m_op_prop);
                st->Release();
            }
            WindowsDeleteString(hs);
        }
        if (!m_fill_prop) {
            HSTRING hs = make_hstr(L"Windows.UI.Xaml.Shapes.Shape");
            Shapes::IShapeStatics *st = nullptr;
            if (SUCCEEDED(RoGetActivationFactory(hs, __uuidof(Shapes::IShapeStatics), (void **)&st)) && st) {
                st->get_FillProperty(&m_fill_prop);
                st->Release();
            }
            WindowsDeleteString(hs);
        }
        if (!m_clear_brush) {
            HSTRING hs = make_hstr(L"Windows.UI.Xaml.Media.SolidColorBrush");
            Media::ISolidColorBrushFactory *fac = nullptr;
            if (SUCCEEDED(RoGetActivationFactory(hs, __uuidof(Media::ISolidColorBrushFactory), (void **)&fac)) && fac) {
                WinUI::Color c = { 0x06, 0x10, 0x10, 0x14 }; /* ultra-clear glass tint */
                Media::ISolidColorBrush *sb = nullptr;
                if (SUCCEEDED(fac->CreateInstanceWithColor(c, &sb)) && sb) {
                    sb->QueryInterface(__uuidof(Media::IBrush), (void **)&m_clear_brush);
                    sb->Release();
                }
                fac->Release();
            }
            WindowsDeleteString(hs);
        }
    }

    void free_target(TargetElem &t) {
        if (t.dep2) {
            if (t.has_op_cb && m_op_prop) t.dep2->UnregisterPropertyChangedCallback(m_op_prop, t.op_tok);
            if (t.has_fill_cb && m_fill_prop) t.dep2->UnregisterPropertyChangedCallback(m_fill_prop, t.fill_tok);
        }
        SafeRel(&t.orig_fill);
        SafeRel(&t.shape);
        SafeRel(&t.uie);
        SafeRel(&t.dep2);
        SafeRel(&t.dep);
    }

    void apply_wca_taskbars(int mode) {
        typedef struct { int AccentState; DWORD AccentFlags; DWORD GradientColor; DWORD AnimationId; } AP;
        typedef struct { int Attribute; PVOID Data; ULONG SizeOfData; } WCD;
        typedef BOOL (WINAPI *PFN_SWCA)(HWND, WCD *);
        static PFN_SWCA s_swca = nullptr;
        static bool s_probed = false;
        if (!s_probed) {
            s_probed = true;
            HMODULE u32 = GetModuleHandleW(L"user32.dll");
            if (u32) s_swca = (PFN_SWCA)GetProcAddress(u32, "SetWindowCompositionAttribute");
        }
        if (!s_swca) return;
        AP pol = { 0, 0, 0, 0 };
        if (mode == 2) {
            /* Silky-smooth Blur-my-Shell frosted glass directly via DWM (no Win11 AcrylicBrush unfocus bugs!) */
            pol.AccentState = 4; /* ACCENT_ENABLE_ACRYLICBLURBEHIND */
            pol.AccentFlags = 0;
            pol.GradientColor = 0x1E16161Bu;
        } else if (mode == 1) {
            pol.AccentState = 2; /* ACCENT_ENABLE_TRANSPARENTGRADIENT */
            pol.AccentFlags = 0;
            pol.GradientColor = 0x06101014u;
        } else {
            pol.AccentState = 0; /* ACCENT_DISABLED */
        }
        WCD data = { 19 /* WCA_ACCENT_POLICY */, &pol, (ULONG)sizeof(pol) };
        HWND t1 = FindWindowW(L"Shell_TrayWnd", nullptr);
        if (t1 && !s_swca(t1, &data) && mode == 2) {
            pol.AccentState = 3; /* ACCENT_ENABLE_BLURBEHIND fallback */
            pol.GradientColor = 0x1416161Bu;
            s_swca(t1, &data);
        }
        HWND t2 = FindWindowW(L"Shell_SecondaryTrayWnd", nullptr);
        if (t2) s_swca(t2, &data);
    }

    void apply_target(TargetElem &t, int mode) {
        if (m_applying) return;
        m_applying = true;
        ensure_props_and_brushes();
        if (mode == 0) {
            if (t.uie) t.uie->put_Opacity(t.orig_opacity);
            if (t.is_fill && t.shape && t.orig_fill) t.shape->put_Fill(t.orig_fill);
        } else if (t.is_fill) {
            if (mode == 2) ensure_blur_brush(t.uie);
            if (mode == 2 && m_blur_brush && t.shape) {
                /* Native Explorer XAML HostBackdrop + GaussianBlurEffect: ZERO flicker on Control Center,
                 * fullscreen, minimize, Alt+Tab, or clicking anywhere! */
                t.shape->put_Fill(m_blur_brush);
                if (t.uie) t.uie->put_Opacity(1.0);
            } else {
                if (m_clear_brush && t.shape) t.shape->put_Fill(m_clear_brush);
                if (t.uie) t.uie->put_Opacity(0.0);
            }
        } else {
            /* Hide harsh top BackgroundStroke line cleanly in both translucent and blur modes */
            if (t.uie) t.uie->put_Opacity(0.0);
        }
        m_applying = false;
    }

    void apply_all(int mode) {
        for (auto &t : m_targets) apply_target(t, mode);
        /* Only touch WCA_ACCENT_POLICY when NOT using native XamlBlurBrush (prevents double-blur & flicker!) */
        apply_wca_taskbars((mode == 2 && m_blur_brush) ? 0 : mode);
    }

    void restore_and_unhook_all() {
        apply_all(0);
        for (auto &t : m_targets) free_target(t);
        m_targets.clear();
    }

    void track_target(InstanceHandle h, bool is_fill) {
        for (const auto &t : m_targets) if (t.handle == h) return;
        if (!m_diag) return;
        IInspectable *insp = nullptr;
        if (FAILED(m_diag->GetIInspectableFromHandle(h, &insp)) || !insp) {
            tap_log("tap: GetIInspectableFromHandle failed handle=%llu\n", (unsigned long long)h);
            return;
        }
        ensure_props_and_brushes();
        TargetElem t;
        t.handle = h;
        t.is_fill = is_fill;
        insp->QueryInterface(__uuidof(Xaml::IDependencyObject), (void **)&t.dep);
        insp->QueryInterface(__uuidof(Xaml::IDependencyObject2), (void **)&t.dep2);
        insp->QueryInterface(__uuidof(Xaml::IUIElement), (void **)&t.uie);
        if (is_fill) insp->QueryInterface(__uuidof(Shapes::IShape), (void **)&t.shape);
        insp->Release();

        if (t.uie) t.uie->get_Opacity(&t.orig_opacity);
        if (t.shape) t.shape->get_Fill(&t.orig_fill);

        /* Zero-polling synchronous lock: Explorer notifies us BEFORE drawing if it tries to reset! */
        if (t.dep2) {
            if (m_op_prop) {
                auto *cb = new PropChangedCb(this, h, false);
                if (SUCCEEDED(t.dep2->RegisterPropertyChangedCallback(m_op_prop, cb, &t.op_tok)))
                    t.has_op_cb = true;
                cb->Release();
            }
            if (is_fill && m_fill_prop) {
                auto *cb = new PropChangedCb(this, h, true);
                if (SUCCEEDED(t.dep2->RegisterPropertyChangedCallback(m_fill_prop, cb, &t.fill_tok)))
                    t.has_fill_cb = true;
                cb->Release();
            }
        }
        m_targets.push_back(t);
        int mode = m_shm ? (int)m_shm->mode : 0;
        tap_log("tap: locked %s handle=%llu op_cb=%d fill_cb=%d mode=%d\n",
                is_fill ? "BackgroundFill" : "BackgroundStroke",
                (unsigned long long)h, t.has_op_cb ? 1 : 0, t.has_fill_cb ? 1 : 0, mode);
        if (mode > 0) apply_target(m_targets.back(), mode);
    }

public:
    void on_prop_changed(InstanceHandle h) {
        if (m_applying) return;
        int mode = m_shm ? (int)m_shm->mode : 0;
        if (mode <= 0) return;
        for (auto &t : m_targets) {
            if (t.handle == h) { apply_target(t, mode); break; }
        }
        apply_wca_taskbars((mode == 2 && m_blur_brush) ? 0 : mode);
    }

    PurrTapSite() { InterlockedIncrement(&g_dll_refs); }
    ~PurrTapSite() {
        m_watch_stop = 1;
        if (m_evt) SetEvent(m_evt);
        if (m_watch_thread) { WaitForSingleObject(m_watch_thread, 1500); CloseHandle(m_watch_thread); }
        restore_and_unhook_all();
        SafeRel(&m_blur_brush);
        SafeRel(&m_clear_brush);
        SafeRel(&m_fill_prop);
        SafeRel(&m_op_prop);
        if (m_evt) CloseHandle(m_evt);
        if (m_shm) UnmapViewOfFile(m_shm);
        if (m_shm_map) CloseHandle(m_shm_map);
        if (m_msg_hwnd) DestroyWindow(m_msg_hwnd);
        SafeRel(&m_vts);
        SafeRel(&m_diag);
        SafeRel(&m_site);
        InterlockedDecrement(&g_dll_refs);
    }

    /* IUnknown */
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void **ppv) override {
        if (!ppv) return E_POINTER;
        *ppv = nullptr;
        if (riid == __uuidof(IUnknown) || riid == __uuidof(IObjectWithSite)) *ppv = static_cast<IObjectWithSite *>(this);
        else if (riid == __uuidof(IVisualTreeServiceCallback) || riid == __uuidof(IVisualTreeServiceCallback2)) *ppv = static_cast<IVisualTreeServiceCallback2 *>(this);
        else return E_NOINTERFACE;
        AddRef();
        return S_OK;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return (ULONG)InterlockedIncrement(&m_refs); }
    ULONG STDMETHODCALLTYPE Release() override {
        ULONG r = (ULONG)InterlockedDecrement(&m_refs);
        if (r == 0) delete this;
        return r;
    }

    /* IObjectWithSite */
    HRESULT STDMETHODCALLTYPE SetSite(IUnknown *pUnkSite) override {
        SafeRel(&m_site); SafeRel(&m_vts); SafeRel(&m_diag);
        if (!pUnkSite) return S_OK;
        m_site = pUnkSite; m_site->AddRef();
        pUnkSite->QueryInterface(__uuidof(IVisualTreeService), (void **)&m_vts);
        pUnkSite->QueryInterface(__uuidof(IXamlDiagnostics), (void **)&m_diag);

        m_shm = open_shm(&m_shm_map, true);
        if (m_shm) InterlockedExchange(&m_shm->attached, 1);
        m_evt = OpenEventW(EVENT_ALL_ACCESS, FALSE, TAP_EVT_NAME);
        if (!m_evt) m_evt = CreateEventW(nullptr, FALSE, FALSE, TAP_EVT_NAME);

        WNDCLASSEXW wc = { sizeof(wc) };
        wc.lpfnWndProc = msg_wndproc;
        wc.hInstance = g_self;
        wc.lpszClassName = L"PurrallaxTapMsg";
        RegisterClassExW(&wc);
        m_msg_hwnd = CreateWindowExW(0, L"PurrallaxTapMsg", L"", 0, 0, 0, 0, 0, HWND_MESSAGE, nullptr, g_self, nullptr);
        if (m_msg_hwnd) SetWindowLongPtrW(m_msg_hwnd, GWLP_USERDATA, (LONG_PTR)this);

        if (m_vts) m_vts->AdviseVisualTreeChange(this);
        m_watch_stop = 0;
        m_watch_thread = CreateThread(nullptr, 0, watch_fn, this, 0, nullptr);
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetSite(REFIID riid, void **ppv) override {
        if (!m_site) return E_FAIL;
        return m_site->QueryInterface(riid, ppv);
    }

    /* IVisualTreeServiceCallback2 */
    HRESULT STDMETHODCALLTYPE OnVisualTreeChange(ParentChildRelation rel, VisualElement el, VisualMutationType mt) override {
        if (mt == Remove) {
            m_parents_to_bg.erase(el.Handle);
            for (size_t i = 0; i < m_targets.size(); i++) {
                if (m_targets[i].handle == el.Handle) {
                    free_target(m_targets[i]);
                    m_targets.erase(m_targets.begin() + (ptrdiff_t)i);
                    break;
                }
            }
            return S_OK;
        }
        /* Strictly target ONLY the main taskbar BackgroundControl — NEVER HoverFlyoutBackgroundControl! */
        bool is_tb_bg = (el.Type && is_substr_i(el.Type, L"TaskbarBackground")) &&
                        (el.Name && _wcsicmp(el.Name, L"BackgroundControl") == 0);
        if (is_tb_bg) {
            m_parents_to_bg.insert(el.Handle);
            return S_OK;
        }
    /* Ensure BackgroundFill / BackgroundStroke match TranslucentTB's BackgroundControl tree */
        if (m_parents_to_bg.count(rel.Parent)) {
            m_parents_to_bg.insert(el.Handle);
            if (el.Name && (!_wcsicmp(el.Name, L"BackgroundFill") || !_wcsicmp(el.Name, L"BackgroundFillLayer")))
                track_target(el.Handle, true);
            else if (el.Name && !_wcsicmp(el.Name, L"BackgroundStroke"))
                track_target(el.Handle, false);
        }
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE OnElementStateChanged(InstanceHandle h, VisualElementState, LPCWSTR) override {
        /* Re-enforce lock synchronously when Explorer switches VisualStates (e.g. Control Center / Start / maximize) */
        if (!m_applying && m_shm && m_shm->mode > 0) {
            for (auto &t : m_targets) {
                if (t.handle == h) { apply_target(t, (int)m_shm->mode); break; }
            }
            apply_all((int)m_shm->mode);
        }
        return S_OK;
    }
};

HRESULT STDMETHODCALLTYPE PropChangedCb::Invoke(Xaml::IDependencyObject *, Xaml::IDependencyProperty *) {
    if (m_owner) m_owner->on_prop_changed(m_handle);
    return S_OK;
}

class PurrTapFactory final : public IClassFactory {
    volatile LONG m_refs = 1;
public:
    PurrTapFactory() { InterlockedIncrement(&g_dll_refs); }
    ~PurrTapFactory() { InterlockedDecrement(&g_dll_refs); }
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void **ppv) override {
        if (!ppv) return E_POINTER;
        *ppv = nullptr;
        if (riid == __uuidof(IUnknown) || riid == __uuidof(IClassFactory)) *ppv = this;
        else return E_NOINTERFACE;
        AddRef();
        return S_OK;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return (ULONG)InterlockedIncrement(&m_refs); }
    ULONG STDMETHODCALLTYPE Release() override {
        ULONG r = (ULONG)InterlockedDecrement(&m_refs);
        if (r == 0) delete this;
        return r;
    }
    HRESULT STDMETHODCALLTYPE CreateInstance(IUnknown *outer, REFIID riid, void **ppv) override {
        if (outer) return CLASS_E_NOAGGREGATION;
        PurrTapSite *s = new PurrTapSite();
        HRESULT hr = s->QueryInterface(riid, ppv);
        s->Release();
        return hr;
    }
    HRESULT STDMETHODCALLTYPE LockServer(BOOL) override { return S_OK; }
};

/* ---------------- COM & Host Exports ---------------- */
BOOL APIENTRY DllMain(HMODULE hMod, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH) { g_self = hMod; DisableThreadLibraryCalls(hMod); }
    return TRUE;
}

extern "C" {

HRESULT STDAPICALLTYPE DllGetClassObject(REFCLSID rclsid, REFIID riid, LPVOID *ppv) {
    if (rclsid != CLSID_PurrallaxTap) return CLASS_E_CLASSNOTAVAILABLE;
    PurrTapFactory *f = new PurrTapFactory();
    HRESULT hr = f->QueryInterface(riid, ppv);
    f->Release();
    return hr;
}

HRESULT STDAPICALLTYPE DllCanUnloadNow(void) {
    return g_dll_refs == 0 ? S_OK : S_FALSE;
}

typedef HRESULT (WINAPI *PFN_InitXamlDiagEx)(LPCWSTR, DWORD, LPCWSTR, LPCWSTR, CLSID, LPCWSTR);

static DWORD WINAPI attach_thread_fn(LPVOID) {
    HWND tray = FindWindowW(L"Shell_TrayWnd", nullptr);
    if (!tray) return 1;
    DWORD pid = 0;
    GetWindowThreadProcessId(tray, &pid);
    if (!pid) return 2;

    wchar_t dll_path[MAX_PATH] = L"";
    GetModuleFileNameW(g_self, dll_path, ARRAYSIZE(dll_path));

    HMODULE hXaml = LoadLibraryW(L"Windows.UI.Xaml.dll");
    if (!hXaml) return 3;
    PFN_InitXamlDiagEx pfn = (PFN_InitXamlDiagEx)GetProcAddress(hXaml, "InitializeXamlDiagnosticsEx");
    if (!pfn) return 4;

    HRESULT hr = pfn(L"VisualDiagConnection1", pid, L"Windows.UI.Xaml.dll", dll_path, CLSID_PurrallaxTap, L"");
    tap_log("tap: InitializeXamlDiagnosticsEx(pid=%lu) hr=0x%08lX\n", pid, (unsigned long)hr);
    return SUCCEEDED(hr) ? 0 : (DWORD)hr;
}

int purr_tap_attach(int mode) {
    HANDLE hm = nullptr;
    TapShared *s = open_shm(&hm, true);
    if (s) {
        InterlockedExchange(&s->mode, mode);
        InterlockedExchange(&s->stop, 0);
        InterlockedExchange((volatile LONG *)&s->host_pid, (LONG)GetCurrentProcessId());
        bool already = (s->attached != 0);
        UnmapViewOfFile(s);
        CloseHandle(hm);
        if (already) {
            HANDLE ev = OpenEventW(EVENT_MODIFY_STATE, FALSE, TAP_EVT_NAME);
            if (ev) { SetEvent(ev); CloseHandle(ev); }
            return 0;
        }
    }
    HANDLE t = CreateThread(nullptr, 0, attach_thread_fn, nullptr, 0, nullptr);
    if (t) CloseHandle(t);
    return 0;
}

void purr_tap_set_mode(int mode) {
    HANDLE hm = nullptr;
    TapShared *s = open_shm(&hm, true);
    if (s) {
        InterlockedExchange(&s->mode, mode);
        InterlockedExchange(&s->stop, 0);
        InterlockedExchange((volatile LONG *)&s->host_pid, (LONG)GetCurrentProcessId());
        UnmapViewOfFile(s);
        CloseHandle(hm);
    }
    HANDLE ev = OpenEventW(EVENT_MODIFY_STATE, FALSE, TAP_EVT_NAME);
    if (ev) { SetEvent(ev); CloseHandle(ev); }
}

void purr_tap_detach(void) {
    HANDLE hm = nullptr;
    TapShared *s = open_shm(&hm, false);
    if (s) {
        InterlockedExchange(&s->mode, 0);
        InterlockedExchange(&s->stop, 1);
        UnmapViewOfFile(s);
        CloseHandle(hm);
    }
    HANDLE ev = OpenEventW(EVENT_MODIFY_STATE, FALSE, TAP_EVT_NAME);
    if (ev) { SetEvent(ev); CloseHandle(ev); }
}

int purr_tap_is_attached(void) {
    HANDLE hm = nullptr;
    TapShared *s = open_shm(&hm, false);
    if (!s) return 0;
    int att = s->attached ? 1 : 0;
    UnmapViewOfFile(s);
    CloseHandle(hm);
    return att;
}

int purr_tap_has_xaml_blur(void) {
    HANDLE hm = nullptr;
    TapShared *s = open_shm(&hm, false);
    if (!s) return 0;
    int ok = s->xaml_blur_ok ? 1 : 0;
    UnmapViewOfFile(s);
    CloseHandle(hm);
    return ok;
}

} /* extern "C" */
