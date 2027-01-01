/* SPDX-License-Identifier: MIT
 * Zero-polling MIT-licensed Windows 11 22H2-25H2 XAML Diagnostics TAP helper DLL
 * for Purrallax taskbar translucency and frosted blur.
 *
 * Uses Microsoft's documented InitializeXamlDiagnosticsEx + WinRT XAML ABI
 * (IDependencyObject2::RegisterPropertyChangedCallback on BackgroundFill/BackgroundStroke)
 * to clear Explorer's opaque taskbar XAML brush synchronously on Explorer's UI thread.
 * Zero polling, zero D2D effect overhead inside explorer.exe, strictly scoped to main &
 * secondary taskbar BackgroundControl, and auto-restores stock Windows 11 taskbar on
 * toggle-off, detach, or host exit.
 *
 * Mode 0: Restore stock Windows 11 taskbar brush & opacity.
 * Mode 1: Clear translucent taskbar (XAML BackgroundFill + Stroke hidden).
 * Mode 2: Frosted blur taskbar (XAML hidden + host applies DWM ACCENT_ENABLE_BLURBEHIND).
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
#include <windows.ui.xaml.media.h>
#include <windows.ui.xaml.shapes.h>
#include <windows.foundation.h>

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <set>
#include <vector>

namespace Xaml   = ABI::Windows::UI::Xaml;
namespace Media  = ABI::Windows::UI::Xaml::Media;
namespace Shapes = ABI::Windows::UI::Xaml::Shapes;
namespace WinUI  = ABI::Windows::UI;

/* Unique CLSID for Purrallax TAP: {B7A2C94E-5F1D-4A8C-9E3B-62F0A1D84C71} */
static const CLSID CLSID_PurrallaxTap =
    { 0xB7A2C94E, 0x5F1D, 0x4A8C, { 0x9E, 0x3B, 0x62, 0xF0, 0xA1, 0xD8, 0x4C, 0x71 } };

#define TAP_SHM_NAME  L"Local\\PurrallaxTapCfg"
#define TAP_EVT_NAME  L"Local\\PurrallaxTapEvt"
#define WM_TAP_APPLY  (WM_APP + 42)
#define WM_TAP_QUIT   (WM_APP + 43)

struct TapShared {
    volatile LONG mode;         /* 0=restore, 1=clear, 2=blur (XAML hidden for both 1 & 2) */
    volatile LONG stop;         /* 1=detach cleanly */
    volatile LONG attached;
    volatile LONG target_count;
    volatile DWORD host_pid;    /* auto-restore taskbar if host exits/crashes */
};

static HMODULE g_self = nullptr;
static volatile LONG g_dll_refs = 0;

template <class T>
static inline void SafeRel(T **pp) { if (*pp) { (*pp)->Release(); *pp = nullptr; } }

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
public:
    PropChangedCb(PurrTapSite *o, InstanceHandle h) : m_owner(o), m_handle(h) {}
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
                WinUI::Color c = { 0x06, 0x10, 0x10, 0x14 };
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

    void apply_target(TargetElem &t, int mode) {
        if (m_applying) return;
        m_applying = true;
        ensure_props_and_brushes();
        if (mode == 0) {
            if (t.uie) t.uie->put_Opacity(t.orig_opacity);
            if (t.is_fill && t.shape && t.orig_fill) t.shape->put_Fill(t.orig_fill);
        } else if (t.is_fill) {
            /* Keep BackgroundFill transparent in BOTH Clear (1) and Blur (2) modes!
             * For Mode 2, the host sets DWM ACCENT_ENABLE_BLURBEHIND on Shell_TrayWnd and
             * every Shell_SecondaryTrayWnd — silky-smooth frosted blur with zero black boxes. */
            if (m_clear_brush && t.shape) t.shape->put_Fill(m_clear_brush);
            if (t.uie) t.uie->put_Opacity(0.0);
        } else {
            /* Hide harsh top BackgroundStroke line cleanly in both translucent and blur modes */
            if (t.uie) t.uie->put_Opacity(0.0);
        }
        m_applying = false;
    }

    void apply_all(int mode) {
        for (auto &t : m_targets) apply_target(t, mode);
    }

    void restore_and_unhook_all() {
        apply_all(0);
        for (auto &t : m_targets) free_target(t);
        m_targets.clear();
        if (m_shm) InterlockedExchange(&m_shm->target_count, 0);
    }

    void track_target(InstanceHandle h, bool is_fill) {
        for (const auto &t : m_targets) if (t.handle == h) return;
        if (!m_diag) return;
        IInspectable *insp = nullptr;
        if (FAILED(m_diag->GetIInspectableFromHandle(h, &insp)) || !insp) return;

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
                auto *cb = new PropChangedCb(this, h);
                if (SUCCEEDED(t.dep2->RegisterPropertyChangedCallback(m_op_prop, cb, &t.op_tok)))
                    t.has_op_cb = true;
                cb->Release();
            }
            if (is_fill && m_fill_prop) {
                auto *cb = new PropChangedCb(this, h);
                if (SUCCEEDED(t.dep2->RegisterPropertyChangedCallback(m_fill_prop, cb, &t.fill_tok)))
                    t.has_fill_cb = true;
                cb->Release();
            }
        }
        m_targets.push_back(t);
        if (m_shm) InterlockedExchange(&m_shm->target_count, (LONG)m_targets.size());
        int mode = m_shm ? (int)m_shm->mode : 0;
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
    }

    PurrTapSite() { InterlockedIncrement(&g_dll_refs); }
    ~PurrTapSite() {
        m_watch_stop = 1;
        if (m_evt) SetEvent(m_evt);
        if (m_watch_thread) { WaitForSingleObject(m_watch_thread, 1500); CloseHandle(m_watch_thread); }
        restore_and_unhook_all();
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
                    if (m_shm) InterlockedExchange(&m_shm->target_count, (LONG)m_targets.size());
                    break;
                }
            }
            return S_OK;
        }
        /* Strictly target ONLY taskbar BackgroundControl (primary & secondary) — NEVER flyouts/tooltips! */
        bool is_tb_bg = (el.Type && is_substr_i(el.Type, L"TaskbarBackground")) &&
                        (el.Name && _wcsicmp(el.Name, L"BackgroundControl") == 0);
        if (is_tb_bg) {
            m_parents_to_bg.insert(el.Handle);
            return S_OK;
        }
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

} /* extern "C" */
