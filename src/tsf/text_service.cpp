#include "text_service.h"
#include "dll_globals.h"
#include "edit_sessions.h"
#include "../common/guids.h"

#include <shellapi.h>
#include <new>
#include <string>

namespace hkstroke {

namespace {

// Preserved key GUID for Ctrl+Space toggle (when ToggleKey::CtrlSpace is selected).
// {7E4A9D21-6C3B-4F8E-9A15-2B7D4E8C1F10}
constexpr GUID kGuidPreservedCtrlSpace = {
    0x7e4a9d21, 0x6c3b, 0x4f8e, { 0x9a, 0x15, 0x2b, 0x7d, 0x4e, 0x8c, 0x1f, 0x10 }
};

constexpr uint64_t kUserDictSaveDebounceMs = 5000;

class StrokeDisplayAttributeInfo final : public ITfDisplayAttributeInfo {
public:
    StrokeDisplayAttributeInfo() noexcept { DllAddRef(); }
    ~StrokeDisplayAttributeInfo() noexcept { DllRelease(); }

    STDMETHODIMP QueryInterface(REFIID riid, void** ppvObject) override {
        if (!ppvObject) return E_INVALIDARG;
        *ppvObject = nullptr;
        if (IsEqualIID(riid, IID_IUnknown) || IsEqualIID(riid, IID_ITfDisplayAttributeInfo)) {
            *ppvObject = static_cast<ITfDisplayAttributeInfo*>(this);
            AddRef();
            return S_OK;
        }
        return E_NOINTERFACE;
    }

    STDMETHODIMP_(ULONG) AddRef() override {
        return static_cast<ULONG>(InterlockedIncrement(&ref_count_));
    }

    STDMETHODIMP_(ULONG) Release() override {
        LONG c = InterlockedDecrement(&ref_count_);
        if (c == 0) delete this;
        return static_cast<ULONG>(c);
    }

    STDMETHODIMP GetGUID(GUID* pguid) override {
        if (!pguid) return E_INVALIDARG;
        *pguid = GUID_HKStrokeIME_DisplayAttr;
        return S_OK;
    }

    STDMETHODIMP GetDescription(BSTR* pbstrDesc) override {
        if (!pbstrDesc) return E_INVALIDARG;
        *pbstrDesc = SysAllocString(L"HKStroke IME Composing");
        return *pbstrDesc ? S_OK : E_OUTOFMEMORY;
    }

    STDMETHODIMP GetAttributeInfo(TF_DISPLAYATTRIBUTE* pda) override {
        if (!pda) return E_INVALIDARG;
        *pda = {};
        pda->crText.type = TF_CT_NONE;
        pda->crBk.type = TF_CT_NONE;
        pda->lsStyle = TF_LS_DOT;
        pda->fBoldLine = FALSE;
        pda->crLine.type = TF_CT_NONE;
        pda->bAttr = TF_ATTR_INPUT;
        return S_OK;
    }

    STDMETHODIMP SetAttributeInfo(const TF_DISPLAYATTRIBUTE*) override {
        return E_NOTIMPL;
    }

    STDMETHODIMP Reset() override {
        return S_OK;
    }

private:
    LONG ref_count_ = 1;
};

class DisplayAttributeEnum final : public IEnumTfDisplayAttributeInfo {
public:
    DisplayAttributeEnum() noexcept { DllAddRef(); }
    ~DisplayAttributeEnum() noexcept { DllRelease(); }

    STDMETHODIMP QueryInterface(REFIID riid, void** ppvObject) override {
        if (!ppvObject) return E_INVALIDARG;
        *ppvObject = nullptr;
        if (IsEqualIID(riid, IID_IUnknown) || IsEqualIID(riid, IID_IEnumTfDisplayAttributeInfo)) {
            *ppvObject = static_cast<IEnumTfDisplayAttributeInfo*>(this);
            AddRef();
            return S_OK;
        }
        return E_NOINTERFACE;
    }

    STDMETHODIMP_(ULONG) AddRef() override {
        return static_cast<ULONG>(InterlockedIncrement(&ref_count_));
    }

    STDMETHODIMP_(ULONG) Release() override {
        LONG c = InterlockedDecrement(&ref_count_);
        if (c == 0) delete this;
        return static_cast<ULONG>(c);
    }

    STDMETHODIMP Clone(IEnumTfDisplayAttributeInfo** ppEnum) override {
        if (!ppEnum) return E_INVALIDARG;
        DisplayAttributeEnum* clone = new (std::nothrow) DisplayAttributeEnum();
        if (!clone) return E_OUTOFMEMORY;
        clone->index_ = index_;
        *ppEnum = clone;
        return S_OK;
    }

    STDMETHODIMP Next(ULONG ulCount, ITfDisplayAttributeInfo** rgInfo, ULONG* pcFetched) override {
        if (pcFetched) *pcFetched = 0;
        if (!rgInfo) return E_INVALIDARG;
        ULONG fetched = 0;
        if (ulCount > 0 && index_ == 0) {
            StrokeDisplayAttributeInfo* info = new (std::nothrow) StrokeDisplayAttributeInfo();
            if (!info) return E_OUTOFMEMORY;
            rgInfo[0] = info;
            index_ = 1;
            fetched = 1;
        }
        if (pcFetched) *pcFetched = fetched;
        return (fetched == ulCount) ? S_OK : S_FALSE;
    }

    STDMETHODIMP Reset() override {
        index_ = 0;
        return S_OK;
    }

    STDMETHODIMP Skip(ULONG ulCount) override {
        index_ += ulCount;
        return (index_ <= 1) ? S_OK : S_FALSE;
    }

private:
    LONG  ref_count_ = 1;
    ULONG index_ = 0;
};

char TranslateVkToAscii(UINT vk, UINT scan_code, bool shift_down) noexcept {
    BYTE key_state[256] = {};
    if (shift_down) {
        key_state[VK_SHIFT] = 0x80;
    }
    HKL layout = GetKeyboardLayout(0);
    WCHAR buf[4] = {};
    int n = ToUnicodeEx(vk, scan_code, key_state, buf, 4, 0, layout);
    if (n == 1 && buf[0] >= 0x20 && buf[0] <= 0x7E) {
        return static_cast<char>(buf[0]);
    }
    return 0;
}

bool FileExistsW(const std::wstring& path) {
    DWORD attrs = GetFileAttributesW(path.c_str());
    return (attrs != INVALID_FILE_ATTRIBUTES) && !(attrs & FILE_ATTRIBUTE_DIRECTORY);
}

} // namespace

// ---------------------------------------------------------------------------
// EngineProvider
// ---------------------------------------------------------------------------

std::vector<Candidate> TextService::EngineProvider::QueryStrokes(
    const StrokeCode& code, size_t max_results) {
    return engine_.QueryStrokes(code, max_results);
}

std::vector<Candidate> TextService::EngineProvider::QueryPredictions(
    const std::wstring& context_suffix, size_t max_results) {
    return engine_.QueryPredictions(context_suffix, max_results);
}

std::wstring TextService::EngineProvider::RecordCommit(
    const std::wstring& committed_text,
    const StrokeCode& used_stroke_code,
    bool enable_learning) {
    return engine_.RecordCommit(committed_text, used_stroke_code, enable_learning);
}

void TextService::EngineProvider::ClearContext() noexcept {
    engine_.ClearContext();
}

const std::wstring& TextService::EngineProvider::CurrentContext() const noexcept {
    return engine_.CurrentContext();
}

// ---------------------------------------------------------------------------
// TextService lifecycle
// ---------------------------------------------------------------------------

TextService::TextService() noexcept
    : engine_provider_(engine_),
      key_processor_(&engine_provider_) {
    DllAddRef();
}

TextService::~TextService() noexcept {
    Deactivate();
    DllRelease();
}

STDMETHODIMP TextService::QueryInterface(REFIID riid, void** ppvObject) {
    if (!ppvObject) return E_INVALIDARG;
    *ppvObject = nullptr;

    if (IsEqualIID(riid, IID_IUnknown) ||
        IsEqualIID(riid, IID_ITfTextInputProcessor) ||
        IsEqualIID(riid, IID_ITfTextInputProcessorEx)) {
        *ppvObject = static_cast<ITfTextInputProcessorEx*>(this);
    } else if (IsEqualIID(riid, IID_ITfThreadMgrEventSink)) {
        *ppvObject = static_cast<ITfThreadMgrEventSink*>(this);
    } else if (IsEqualIID(riid, IID_ITfKeyEventSink)) {
        *ppvObject = static_cast<ITfKeyEventSink*>(this);
    } else if (IsEqualIID(riid, IID_ITfCompositionSink)) {
        *ppvObject = static_cast<ITfCompositionSink*>(this);
    } else if (IsEqualIID(riid, IID_ITfDisplayAttributeProvider)) {
        *ppvObject = static_cast<ITfDisplayAttributeProvider*>(this);
    } else if (IsEqualIID(riid, IID_ITfFunction) ||
               IsEqualIID(riid, IID_ITfFnConfigure)) {
        *ppvObject = static_cast<ITfFnConfigure*>(this);
    } else {
        return E_NOINTERFACE;
    }

    AddRef();
    return S_OK;
}

STDMETHODIMP_(ULONG) TextService::AddRef() {
    return static_cast<ULONG>(InterlockedIncrement(&ref_count_));
}

STDMETHODIMP_(ULONG) TextService::Release() {
    LONG count = InterlockedDecrement(&ref_count_);
    if (count == 0) {
        delete this;
    }
    return static_cast<ULONG>(count);
}

STDMETHODIMP TextService::Activate(ITfThreadMgr* ptim, TfClientId tid) {
    return ActivateEx(ptim, tid, 0);
}

STDMETHODIMP TextService::ActivateEx(ITfThreadMgr* ptim, TfClientId tid, DWORD dwFlags) {
    if (!ptim) return E_INVALIDARG;

    if (thread_mgr_) {
        Deactivate();
    }

    thread_mgr_ = ptim;
    thread_mgr_->AddRef();
    client_id_ = tid;
    activate_flags_ = dwFlags;

    LazyLoadResources();
    InitDisplayAttributeAtom();
    AdviseSinks();
    UpdatePreservedKeys();

    if (!reload_event_) {
        reload_event_ = CreateEventW(nullptr, FALSE, FALSE, kReloadMutexOrEventName);
    }

    return S_OK;
}

STDMETHODIMP TextService::Deactivate() {
    MaybeSaveUserDict(/*force=*/true);

    RemovePreservedKeys();
    UnadviseSinks();
    DestroyUi();

    SetActiveComposition(nullptr);
    ReleaseTopContext();

    if (reload_event_) {
        CloseHandle(reload_event_);
        reload_event_ = nullptr;
    }

    if (thread_mgr_) {
        thread_mgr_->Release();
        thread_mgr_ = nullptr;
    }

    client_id_ = TF_CLIENTID_NULL;
    activate_flags_ = 0;
    pending_show_candidates_ = false;
    return S_OK;
}

// ---------------------------------------------------------------------------
// Resources & Sinks
// ---------------------------------------------------------------------------

std::wstring TextService::GetModuleDirectory() {
    WCHAR path[MAX_PATH] = {};
    DWORD len = GetModuleFileNameW(g_hinstance, path, MAX_PATH);
    if (len == 0 || len >= MAX_PATH) return L"";
    std::wstring full(path, len);
    size_t slash = full.find_last_of(L"\\/");
    return (slash == std::wstring::npos) ? full : full.substr(0, slash);
}

void TextService::LazyLoadResources() {
    if (resources_loaded_) return;
    resources_loaded_ = true;

    const std::wstring mod_dir = GetModuleDirectory();
    if (!mod_dir.empty()) {
        const std::wstring portable_dir = ConfigManager::ResolvePortableDir(mod_dir);
        config_.SetPortableDir(portable_dir);
        config_.Load();
        key_processor_.SetSettings(config_.Settings());
        key_processor_.SetMode(config_.Settings().default_mode);

        const std::wstring dict_path = ConfigManager::ResolveDictPath(mod_dir);
        if (!dict_path.empty()) {
            engine_.LoadDictionary(dict_path);
        }

        const std::wstring user_dict_path = config_.UserDictPath();
        if (!user_dict_path.empty()) {
            engine_.LoadUserDict(user_dict_path);
        }
    }
    last_user_dict_save_tick_ = GetTickCount64();
}

void TextService::PollConfigReload() {
    if (!reload_event_) return;
    if (WaitForSingleObject(reload_event_, 0) == WAIT_OBJECT_0) {
        if (config_.ReloadIfChanged()) {
            key_processor_.SetSettings(config_.Settings());
            if (ui_created_) {
                candidate_window_.ApplySettings(config_.Settings());
                mode_toast_.ApplySettings(config_.Settings());
            }
            UpdatePreservedKeys();
        }
    }
}

void TextService::MaybeSaveUserDict(bool force) {
    if (!resources_loaded_ || !engine_.IsUserDictDirty()) return;
    const uint64_t now = GetTickCount64();
    if (!force && (now - last_user_dict_save_tick_ < kUserDictSaveDebounceMs)) {
        return;
    }
    const std::wstring path = config_.UserDictPath();
    if (!path.empty()) {
        engine_.SaveUserDict(path);
        last_user_dict_save_tick_ = now;
    }
}

void TextService::AdviseSinks() {
    if (!thread_mgr_) return;

    ITfSource* source = nullptr;
    if (SUCCEEDED(thread_mgr_->QueryInterface(IID_ITfSource, reinterpret_cast<void**>(&source))) && source) {
        source->AdviseSink(IID_ITfThreadMgrEventSink,
                           static_cast<ITfThreadMgrEventSink*>(this),
                           &thread_mgr_event_sink_cookie_);
        source->Release();
    }

    ITfKeystrokeMgr* ks_mgr = nullptr;
    if (SUCCEEDED(thread_mgr_->QueryInterface(IID_ITfKeystrokeMgr, reinterpret_cast<void**>(&ks_mgr))) && ks_mgr) {
        ks_mgr->AdviseKeyEventSink(client_id_, static_cast<ITfKeyEventSink*>(this), TRUE);
        ks_mgr->Release();
    }
}

void TextService::UnadviseSinks() {
    if (!thread_mgr_) return;

    ITfKeystrokeMgr* ks_mgr = nullptr;
    if (SUCCEEDED(thread_mgr_->QueryInterface(IID_ITfKeystrokeMgr, reinterpret_cast<void**>(&ks_mgr))) && ks_mgr) {
        ks_mgr->UnadviseKeyEventSink(client_id_);
        ks_mgr->Release();
    }

    if (thread_mgr_event_sink_cookie_ != TF_INVALID_COOKIE) {
        ITfSource* source = nullptr;
        if (SUCCEEDED(thread_mgr_->QueryInterface(IID_ITfSource, reinterpret_cast<void**>(&source))) && source) {
            source->UnadviseSink(thread_mgr_event_sink_cookie_);
            source->Release();
        }
        thread_mgr_event_sink_cookie_ = TF_INVALID_COOKIE;
    }
}

void TextService::UpdatePreservedKeys() {
    if (!thread_mgr_) return;
    const bool want_ctrl_space = (config_.Settings().keys.toggle_key == ToggleKey::CtrlSpace);
    if (want_ctrl_space == preserved_key_registered_) return;

    ITfKeystrokeMgr* ks_mgr = nullptr;
    if (FAILED(thread_mgr_->QueryInterface(IID_ITfKeystrokeMgr, reinterpret_cast<void**>(&ks_mgr))) || !ks_mgr) {
        return;
    }

    TF_PRESERVEDKEY pk = {};
    pk.uVKey = VK_SPACE;
    pk.uModifiers = TF_MOD_CONTROL;

    if (want_ctrl_space) {
        if (SUCCEEDED(ks_mgr->PreserveKey(client_id_, kGuidPreservedCtrlSpace, &pk, L"Toggle HKStroke", 15))) {
            preserved_key_registered_ = true;
        }
    } else {
        ks_mgr->UnpreserveKey(kGuidPreservedCtrlSpace, &pk);
        preserved_key_registered_ = false;
    }
    ks_mgr->Release();
}

void TextService::RemovePreservedKeys() {
    if (!thread_mgr_ || !preserved_key_registered_) return;
    ITfKeystrokeMgr* ks_mgr = nullptr;
    if (SUCCEEDED(thread_mgr_->QueryInterface(IID_ITfKeystrokeMgr, reinterpret_cast<void**>(&ks_mgr))) && ks_mgr) {
        TF_PRESERVEDKEY pk = {};
        pk.uVKey = VK_SPACE;
        pk.uModifiers = TF_MOD_CONTROL;
        ks_mgr->UnpreserveKey(kGuidPreservedCtrlSpace, &pk);
        ks_mgr->Release();
    }
    preserved_key_registered_ = false;
}

void TextService::InitDisplayAttributeAtom() {
    ITfCategoryMgr* cat_mgr = nullptr;
    if (SUCCEEDED(CoCreateInstance(CLSID_TF_CategoryMgr, nullptr, CLSCTX_INPROC_SERVER,
                                   IID_ITfCategoryMgr, reinterpret_cast<void**>(&cat_mgr))) &&
        cat_mgr) {
        cat_mgr->RegisterGUID(GUID_HKStrokeIME_DisplayAttr, &display_attr_atom_);
        cat_mgr->Release();
    }
}

void TextService::EnsureUiCreated() {
    if (ui_created_) return;
    // Skip creating floating UI in secure mode / UI-element-only / console contexts.
    if (activate_flags_ & (TF_TMAE_UIELEMENTENABLEDONLY | TF_TMAE_NOACTIVATETIP)) {
        return;
    }
    ui_created_ = true;
    candidate_window_.Create(g_hinstance);
    candidate_window_.ApplySettings(config_.Settings());
    candidate_window_.SetCallbacks(
        [this](size_t idx) { HandleCandidateClick(idx); },
        [this](int delta) { HandleCandidatePage(delta); });
    mode_toast_.Create(g_hinstance);
    mode_toast_.ApplySettings(config_.Settings());
}

void TextService::DestroyUi() {
    if (!ui_created_) return;
    candidate_window_.Hide();
    candidate_window_.Destroy();
    mode_toast_.Hide();
    mode_toast_.Destroy();
    ui_created_ = false;
}

// ---------------------------------------------------------------------------
// Context / Composition helpers
// ---------------------------------------------------------------------------

void TextService::SetActiveComposition(ITfComposition* comp) noexcept {
    if (composition_ == comp) return;
    if (composition_) {
        composition_->Release();
    }
    composition_ = comp;
    if (composition_) {
        composition_->AddRef();
    }
}

ITfContext* TextService::GetTopContext() const {
    if (last_context_) {
        last_context_->AddRef();
        return last_context_;
    }
    if (!thread_mgr_) return nullptr;
    ITfDocumentMgr* doc_mgr = nullptr;
    if (FAILED(thread_mgr_->GetFocus(&doc_mgr)) || !doc_mgr) return nullptr;
    ITfContext* ctx = nullptr;
    doc_mgr->GetTop(&ctx);
    doc_mgr->Release();
    return ctx;
}

void TextService::ReleaseTopContext() {
    if (last_context_) {
        last_context_->Release();
        last_context_ = nullptr;
    }
}

void TextService::SetTopContext(ITfContext* context) {
    if (last_context_ == context) return;
    if (last_context_) {
        last_context_->Release();
    }
    last_context_ = context;
    if (last_context_) {
        last_context_->AddRef();
    }
}

bool TextService::IsValidRect(const RECT& rc) noexcept {
    return (rc.right > rc.left || rc.bottom > rc.top);
}

void TextService::UpdateCaretRect(const RECT& rc, bool show_candidate_if_pending) {
    last_caret_rect_ = rc;
    if (show_candidate_if_pending && pending_show_candidates_ && ui_created_) {
        pending_show_candidates_ = false;
        candidate_window_.ShowAtCaret(rc);
    }
}

void TextService::ShowModeToastAt(const RECT& rc) {
    EnsureUiCreated();
    if (ui_created_ && config_.Settings().show_mode_toast) {
        mode_toast_.ShowMode(key_processor_.Mode(), rc);
    }
}

void TextService::RequestEditSession(ITfContext* context, ITfEditSession* session, DWORD flags) {
    if (!context || !session) return;
    HRESULT session_hr = S_OK;
    context->RequestEditSession(client_id_, session, flags, &session_hr);
}

// ---------------------------------------------------------------------------
// ITfThreadMgrEventSink
// ---------------------------------------------------------------------------

STDMETHODIMP TextService::OnInitDocumentMgr(ITfDocumentMgr*) {
    return S_OK;
}

STDMETHODIMP TextService::OnUninitDocumentMgr(ITfDocumentMgr*) {
    return S_OK;
}

STDMETHODIMP TextService::OnSetFocus(ITfDocumentMgr* pdimFocus, ITfDocumentMgr*) {
    PollConfigReload();
    if (!pdimFocus) {
        ReleaseTopContext();
        KeyAction reset = key_processor_.ResetState(/*clear_context=*/false);
        if (ui_created_) candidate_window_.Hide();
        if (reset.clear_composition) SetActiveComposition(nullptr);
        MaybeSaveUserDict(/*force=*/true);
        return S_OK;
    }

    ITfContext* ctx = nullptr;
    if (SUCCEEDED(pdimFocus->GetTop(&ctx)) && ctx) {
        SetTopContext(ctx);
        ctx->Release();
    }
    return S_OK;
}

STDMETHODIMP TextService::OnPushContext(ITfContext* pic) {
    SetTopContext(pic);
    return S_OK;
}

STDMETHODIMP TextService::OnPopContext(ITfContext*) {
    return S_OK;
}

// ---------------------------------------------------------------------------
// ITfKeyEventSink
// ---------------------------------------------------------------------------

KeyEvent TextService::BuildKeyEvent(WPARAM wParam, LPARAM lParam, bool is_up) const noexcept {
    KeyEvent ev;
    ev.scan_code = static_cast<uint32_t>((lParam >> 16) & 0xFF);
    ev.is_extended = ((lParam & (1LL << 24)) != 0);
    ev.is_up = is_up;
    ev.tick_ms = GetTickCount64();

    UINT vk = static_cast<UINT>(wParam);
    if (vk == VK_SHIFT) {
        UINT mapped = MapVirtualKeyW(ev.scan_code, MAPVK_VSC_TO_VK_EX);
        if (mapped == VK_LSHIFT || mapped == VK_RSHIFT) {
            vk = mapped;
        }
    }
    ev.vk = static_cast<uint32_t>(vk);

    // Synchronous thread-queue modifier snapshot (no GetAsyncKeyState, no polling loop).
    ev.ctrl_down  = (GetKeyState(VK_CONTROL) & 0x8000) != 0;
    ev.alt_down   = ((lParam & (1LL << 29)) != 0) || ((GetKeyState(VK_MENU) & 0x8000) != 0);
    ev.win_down   = ((GetKeyState(VK_LWIN) & 0x8000) != 0) || ((GetKeyState(VK_RWIN) & 0x8000) != 0);
    ev.shift_down = (GetKeyState(VK_SHIFT) & 0x8000) != 0;

    if (!is_up && !ev.ctrl_down && !ev.alt_down && !ev.win_down) {
        ev.ascii_char = TranslateVkToAscii(ev.vk, ev.scan_code, ev.shift_down);
    }
    return ev;
}

void TextService::ApplyKeyAction(ITfContext* context, const KeyAction& action) {
    if (context) {
        SetTopContext(context);
    }

    if (action.mode_toggled) {
        if (ui_created_) {
            candidate_window_.Hide();
        }
        pending_show_candidates_ = false;
        if (config_.Settings().show_mode_toast) {
            if (context) {
                QueryCaretRectEditSession* es = new (std::nothrow)
                    QueryCaretRectEditSession(this, context, /*show_mode_toast_after=*/true);
                if (es) {
                    RequestEditSession(context, es, TF_ES_ASYNCDONTCARE | TF_ES_READ);
                    es->Release();
                }
            } else {
                ShowModeToastAt(last_caret_rect_);
            }
        }
    }

    if (!action.commit_text.empty()) {
        if (context) {
            CommitTextEditSession* es = new (std::nothrow)
                CommitTextEditSession(this, context, action.commit_text, action.clear_composition);
            if (es) {
                RequestEditSession(context, es, TF_ES_ASYNCDONTCARE | TF_ES_READWRITE);
                es->Release();
            }
        }
        MaybeSaveUserDict(/*force=*/false);
    } else if (action.update_composition) {
        if (context) {
            CompositionEditSession* es = new (std::nothrow)
                CompositionEditSession(this, context, action.composition_text, false);
            if (es) {
                RequestEditSession(context, es, TF_ES_ASYNCDONTCARE | TF_ES_READWRITE);
                es->Release();
            }
        }
    } else if (action.clear_composition) {
        if (context) {
            CompositionEditSession* es = new (std::nothrow)
                CompositionEditSession(this, context, L"", true);
            if (es) {
                RequestEditSession(context, es, TF_ES_ASYNCDONTCARE | TF_ES_READWRITE);
                es->Release();
            }
        }
    }

    if (action.candidate_view_changed) {
        EnsureUiCreated();
        if (ui_created_) {
            if (action.view_state.mode == CandidateMode::Hidden ||
                action.view_state.candidates.empty()) {
                pending_show_candidates_ = false;
                candidate_window_.Hide();
            } else {
                candidate_window_.UpdateState(action.view_state);
                if (IsValidRect(last_caret_rect_)) {
                    candidate_window_.ShowAtCaret(last_caret_rect_);
                }
                pending_show_candidates_ = true;
                if (action.commit_text.empty() && !action.update_composition && context) {
                    QueryCaretRectEditSession* es = new (std::nothrow)
                        QueryCaretRectEditSession(this, context, false);
                    if (es) {
                        RequestEditSession(context, es, TF_ES_ASYNCDONTCARE | TF_ES_READ);
                        es->Release();
                    }
                }
            }
        }
    }
}

STDMETHODIMP TextService::OnSetFocus(BOOL fForeground) {
    if (!fForeground) {
        KeyAction reset = key_processor_.ResetState(/*clear_context=*/false);
        if (ui_created_) {
            candidate_window_.Hide();
        }
        pending_show_candidates_ = false;
        if (reset.clear_composition && last_context_) {
            CompositionEditSession* es = new (std::nothrow)
                CompositionEditSession(this, last_context_, L"", true);
            if (es) {
                RequestEditSession(last_context_, es, TF_ES_ASYNCDONTCARE | TF_ES_READWRITE);
                es->Release();
            }
        }
        MaybeSaveUserDict(/*force=*/true);
    } else {
        PollConfigReload();
    }
    return S_OK;
}

STDMETHODIMP TextService::OnTestKeyDown(ITfContext* pic, WPARAM wParam, LPARAM lParam, BOOL* pfEaten) {
    if (!pfEaten) return E_INVALIDARG;
    PollConfigReload();
    KeyEvent ev = BuildKeyEvent(wParam, lParam, /*is_up=*/false);
    const bool was_predicting = (key_processor_.GetCandidateMode() == CandidateMode::Prediction);
    KeyAction action = key_processor_.ProcessKeyDown(ev, /*commit_state=*/false);
    *pfEaten = action.eaten ? TRUE : FALSE;
    // When TSF skips OnKeyDown because *pfEaten == FALSE (e.g., Backspace/Space/Enter/letter
    // dismissing prediction), commit the dismissal right here so the popup hides immediately.
    if (!action.eaten && was_predicting &&
        !ev.ctrl_down && !ev.alt_down && !ev.win_down &&
        ev.vk != VK_SHIFT && ev.vk != VK_LSHIFT && ev.vk != VK_RSHIFT &&
        ev.vk != VK_CONTROL && ev.vk != VK_LCONTROL && ev.vk != VK_RCONTROL &&
        ev.vk != VK_MENU && ev.vk != VK_LMENU && ev.vk != VK_RMENU &&
        ev.vk != VK_LWIN && ev.vk != VK_RWIN) {
        KeyAction dismiss = key_processor_.ProcessKeyDown(ev, /*commit_state=*/true);
        ApplyKeyAction(pic, dismiss);
    }
    return S_OK;
}

STDMETHODIMP TextService::OnKeyDown(ITfContext* pic, WPARAM wParam, LPARAM lParam, BOOL* pfEaten) {
    if (!pfEaten) return E_INVALIDARG;
    PollConfigReload();
    KeyEvent ev = BuildKeyEvent(wParam, lParam, /*is_up=*/false);
    KeyAction action = key_processor_.ProcessKeyDown(ev, /*commit_state=*/true);
    *pfEaten = action.eaten ? TRUE : FALSE;
    ApplyKeyAction(pic, action);
    return S_OK;
}

STDMETHODIMP TextService::OnTestKeyUp(ITfContext* pic, WPARAM wParam, LPARAM lParam, BOOL* pfEaten) {
    if (!pfEaten) return E_INVALIDARG;
    KeyEvent ev = BuildKeyEvent(wParam, lParam, /*is_up=*/true);
    // Process Shift tap-toggle on TestKeyUp because Shift is never eaten (OnKeyUp may not fire).
    KeyAction action = key_processor_.ProcessKeyUp(ev);
    *pfEaten = FALSE;
    if (action.mode_toggled || action.clear_composition || action.candidate_view_changed) {
        ApplyKeyAction(pic, action);
    }
    return S_OK;
}

STDMETHODIMP TextService::OnKeyUp(ITfContext* pic, WPARAM wParam, LPARAM lParam, BOOL* pfEaten) {
    if (!pfEaten) return E_INVALIDARG;
    KeyEvent ev = BuildKeyEvent(wParam, lParam, /*is_up=*/true);
    KeyAction action = key_processor_.ProcessKeyUp(ev);
    *pfEaten = FALSE;
    if (action.mode_toggled || action.clear_composition || action.candidate_view_changed) {
        ApplyKeyAction(pic, action);
    }
    return S_OK;
}

STDMETHODIMP TextService::OnPreservedKey(ITfContext* pic, REFGUID rguid, BOOL* pfEaten) {
    if (!pfEaten) return E_INVALIDARG;
    *pfEaten = FALSE;

    if (IsEqualGUID(rguid, kGuidPreservedCtrlSpace) &&
        config_.Settings().keys.toggle_key == ToggleKey::CtrlSpace) {
        KeyEvent ev;
        ev.vk = VK_SPACE;
        ev.ctrl_down = true;
        ev.tick_ms = GetTickCount64();
        KeyAction action = key_processor_.ProcessKeyDown(ev, /*commit_state=*/true);
        *pfEaten = TRUE;
        ApplyKeyAction(pic, action);
    }
    return S_OK;
}

// ---------------------------------------------------------------------------
// CandidateWindow callbacks
// ---------------------------------------------------------------------------

void TextService::HandleCandidateClick(size_t index_in_page) {
    KeyAction action = key_processor_.SelectCandidateInPage(index_in_page);
    ITfContext* ctx = GetTopContext();
    ApplyKeyAction(ctx, action);
    if (ctx) ctx->Release();
}

void TextService::HandleCandidatePage(int delta) {
    KeyAction action = key_processor_.ChangePage(delta);
    ITfContext* ctx = GetTopContext();
    ApplyKeyAction(ctx, action);
    if (ctx) ctx->Release();
}

// ---------------------------------------------------------------------------
// ITfCompositionSink
// ---------------------------------------------------------------------------

STDMETHODIMP TextService::OnCompositionTerminated(TfEditCookie, ITfComposition*) {
    SetActiveComposition(nullptr);
    key_processor_.ResetState(/*clear_context=*/false);
    pending_show_candidates_ = false;
    if (ui_created_) {
        candidate_window_.Hide();
    }
    return S_OK;
}

// ---------------------------------------------------------------------------
// ITfDisplayAttributeProvider
// ---------------------------------------------------------------------------

STDMETHODIMP TextService::EnumDisplayAttributeInfo(IEnumTfDisplayAttributeInfo** ppEnum) {
    if (!ppEnum) return E_INVALIDARG;
    DisplayAttributeEnum* e = new (std::nothrow) DisplayAttributeEnum();
    if (!e) return E_OUTOFMEMORY;
    *ppEnum = e;
    return S_OK;
}

STDMETHODIMP TextService::GetDisplayAttributeInfo(REFGUID guid, ITfDisplayAttributeInfo** ppInfo) {
    if (!ppInfo) return E_INVALIDARG;
    *ppInfo = nullptr;
    if (IsEqualGUID(guid, GUID_HKStrokeIME_DisplayAttr)) {
        StrokeDisplayAttributeInfo* info = new (std::nothrow) StrokeDisplayAttributeInfo();
        if (!info) return E_OUTOFMEMORY;
        *ppInfo = info;
        return S_OK;
    }
    return E_INVALIDARG;
}

// ---------------------------------------------------------------------------
// ITfFunction / ITfFnConfigure
// ---------------------------------------------------------------------------

STDMETHODIMP TextService::GetDisplayName(BSTR* pbstrName) {
    if (!pbstrName) return E_INVALIDARG;
    *pbstrName = SysAllocString(kImeDisplayName);
    return *pbstrName ? S_OK : E_OUTOFMEMORY;
}

STDMETHODIMP TextService::Show(HWND hwndParent, LANGID, REFGUID) {
    const std::wstring mod_dir = GetModuleDirectory();
    if (mod_dir.empty()) return E_FAIL;

    std::wstring exe_path = mod_dir + L"\\HKStrokeSettings.exe";
    if (!FileExistsW(exe_path)) {
        size_t slash = mod_dir.find_last_of(L"\\/");
        if (slash != std::wstring::npos) {
            std::wstring alt = mod_dir.substr(0, slash) + L"\\HKStrokeSettings.exe";
            if (FileExistsW(alt)) {
                exe_path = std::move(alt);
            }
        }
    }

    if (!FileExistsW(exe_path)) {
        return HRESULT_FROM_WIN32(ERROR_FILE_NOT_FOUND);
    }

    HINSTANCE res = ShellExecuteW(hwndParent, L"open", exe_path.c_str(), nullptr, mod_dir.c_str(), SW_SHOWNORMAL);
    return (reinterpret_cast<INT_PTR>(res) > 32) ? S_OK : E_FAIL;
}

} // namespace hkstroke
