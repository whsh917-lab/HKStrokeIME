#pragma once

#include "key_processor.h"
#include "tsf_compat.h"
#include "../config/config_manager.h"
#include "../engine/stroke_engine.h"
#include "../ui/candidate_window.h"

#include <windows.h>
#include <cstdint>

namespace hkstroke {

class TextService final
    : public ITfTextInputProcessorEx,
      public ITfThreadMgrEventSink,
      public ITfKeyEventSink,
      public ITfCompositionSink,
      public ITfDisplayAttributeProvider,
      public ITfFnConfigure {
public:
    TextService() noexcept;
    ~TextService() noexcept;

    TextService(const TextService&) = delete;
    TextService& operator=(const TextService&) = delete;

    // IUnknown
    STDMETHODIMP QueryInterface(REFIID riid, void** ppvObject) override;
    STDMETHODIMP_(ULONG) AddRef() override;
    STDMETHODIMP_(ULONG) Release() override;

    // ITfTextInputProcessor
    STDMETHODIMP Activate(ITfThreadMgr* ptim, TfClientId tid) override;
    STDMETHODIMP Deactivate() override;

    // ITfTextInputProcessorEx
    STDMETHODIMP ActivateEx(ITfThreadMgr* ptim, TfClientId tid, DWORD dwFlags) override;

    // ITfThreadMgrEventSink
    STDMETHODIMP OnInitDocumentMgr(ITfDocumentMgr* pdim) override;
    STDMETHODIMP OnUninitDocumentMgr(ITfDocumentMgr* pdim) override;
    STDMETHODIMP OnSetFocus(ITfDocumentMgr* pdimFocus, ITfDocumentMgr* pdimPrevFocus) override;
    STDMETHODIMP OnPushContext(ITfContext* pic) override;
    STDMETHODIMP OnPopContext(ITfContext* pic) override;

    // ITfKeyEventSink
    STDMETHODIMP OnSetFocus(BOOL fForeground) override;
    STDMETHODIMP OnTestKeyDown(ITfContext* pic, WPARAM wParam, LPARAM lParam, BOOL* pfEaten) override;
    STDMETHODIMP OnKeyDown(ITfContext* pic, WPARAM wParam, LPARAM lParam, BOOL* pfEaten) override;
    STDMETHODIMP OnTestKeyUp(ITfContext* pic, WPARAM wParam, LPARAM lParam, BOOL* pfEaten) override;
    STDMETHODIMP OnKeyUp(ITfContext* pic, WPARAM wParam, LPARAM lParam, BOOL* pfEaten) override;
    STDMETHODIMP OnPreservedKey(ITfContext* pic, REFGUID rguid, BOOL* pfEaten) override;

    // ITfCompositionSink
    STDMETHODIMP OnCompositionTerminated(TfEditCookie ecWrite, ITfComposition* pComposition) override;

    // ITfDisplayAttributeProvider
    STDMETHODIMP EnumDisplayAttributeInfo(IEnumTfDisplayAttributeInfo** ppEnum) override;
    STDMETHODIMP GetDisplayAttributeInfo(REFGUID guid, ITfDisplayAttributeInfo** ppInfo) override;

    // ITfFunction
    STDMETHODIMP GetDisplayName(BSTR* pbstrName) override;

    // ITfFnConfigure
    STDMETHODIMP Show(HWND hwndParent, LANGID langid, REFGUID rguidProfile) override;

    // Helpers called by edit sessions.
    ITfComposition* GetActiveComposition() const noexcept { return composition_; }
    void SetActiveComposition(ITfComposition* comp) noexcept;
    TfGuidAtom GetDisplayAttrAtom() const noexcept { return display_attr_atom_; }
    const RECT& LastCaretRect() const noexcept { return last_caret_rect_; }
    void UpdateCaretRect(const RECT& rc, bool show_candidate_if_pending);
    void ShowModeToastAt(const RECT& rc);

private:
    class EngineProvider final : public IStrokeQueryProvider {
    public:
        explicit EngineProvider(StrokeEngine& engine) noexcept : engine_(engine) {}
        std::vector<Candidate> QueryStrokes(const StrokeCode& code, size_t max_results) override;
        std::vector<Candidate> QueryPredictions(const std::wstring& context_suffix, size_t max_results) override;
        std::wstring RecordCommit(const std::wstring& committed_text,
                                  const StrokeCode& used_stroke_code,
                                  bool enable_learning) override;
        void ClearContext() noexcept override;
        const std::wstring& CurrentContext() const noexcept override;

    private:
        StrokeEngine& engine_;
    };

    void LazyLoadResources();
    void PollConfigReload();
    void MaybeSaveUserDict(bool force);
    void AdviseSinks();
    void UnadviseSinks();
    void UpdatePreservedKeys();
    void RemovePreservedKeys();
    void InitDisplayAttributeAtom();
    void EnsureUiCreated();
    void DestroyUi();
    KeyEvent BuildKeyEvent(WPARAM wParam, LPARAM lParam, bool is_up) const noexcept;
    void ApplyKeyAction(ITfContext* context, const KeyAction& action);
    void RequestEditSession(ITfContext* context, ITfEditSession* session, DWORD flags);
    ITfContext* GetTopContext() const;
    void ReleaseTopContext();
    void SetTopContext(ITfContext* context);
    void HandleCandidateClick(size_t index_in_page);
    void HandleCandidatePage(int delta);
    static std::wstring GetModuleDirectory();
    static bool IsValidRect(const RECT& rc) noexcept;

    LONG ref_count_ = 1;

    ITfThreadMgr*   thread_mgr_ = nullptr;
    TfClientId      client_id_ = TF_CLIENTID_NULL;
    DWORD           activate_flags_ = 0;
    DWORD           thread_mgr_event_sink_cookie_ = TF_INVALID_COOKIE;
    ITfComposition* composition_ = nullptr;
    ITfContext*     last_context_ = nullptr;
    TfGuidAtom      display_attr_atom_ = TF_INVALID_GUIDATOM;
    bool            preserved_key_registered_ = false;
    bool            resources_loaded_ = false;
    bool            ui_created_ = false;
    bool            pending_show_candidates_ = false;

    HANDLE   reload_event_ = nullptr;
    uint64_t last_user_dict_save_tick_ = 0;
    RECT     last_caret_rect_ = {};

    ConfigManager   config_;
    StrokeEngine    engine_;
    EngineProvider  engine_provider_;
    KeyProcessor    key_processor_;
    CandidateWindow candidate_window_;
    ModeToast       mode_toast_;
};

} // namespace hkstroke
