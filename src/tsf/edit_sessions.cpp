#include "edit_sessions.h"
#include "text_service.h"

namespace hkstroke {

namespace {

bool GetRangeScreenRect(TfEditCookie ec, ITfContext* context, ITfRange* range, RECT& out_rect) {
    out_rect = {};
    if (!context || !range) return false;

    ITfContextView* view = nullptr;
    if (FAILED(context->GetActiveView(&view)) || !view) {
        return false;
    }

    BOOL clipped = FALSE;
    HRESULT hr = view->GetTextExt(ec, range, &out_rect, &clipped);
    view->Release();
    if (FAILED(hr)) {
        return false;
    }
    return (out_rect.right >= out_rect.left && out_rect.bottom >= out_rect.top);
}

bool GetSelectionCaretRect(TfEditCookie ec, ITfContext* context, RECT& out_rect) {
    out_rect = {};
    TF_SELECTION sel = {};
    ULONG fetched = 0;
    if (FAILED(context->GetSelection(ec, TF_DEFAULT_SELECTION, 1, &sel, &fetched)) ||
        fetched == 0 || !sel.range) {
        return false;
    }
    bool ok = GetRangeScreenRect(ec, context, sel.range, out_rect);
    sel.range->Release();
    return ok;
}

void ApplyDisplayAttribute(TfEditCookie ec,
                           ITfContext* context,
                           ITfRange* range,
                           TfGuidAtom attr_atom) {
    if (!context || !range || attr_atom == TF_INVALID_GUIDATOM) return;

    ITfProperty* prop = nullptr;
    if (SUCCEEDED(context->GetProperty(tsf_guids::kPropAttribute, &prop)) && prop) {
        VARIANT var;
        VariantInit(&var);
        var.vt = VT_I4;
        var.lVal = static_cast<LONG>(attr_atom);
        prop->SetValue(ec, range, &var);
        prop->Release();
    }
}

void CollapseCaretToEnd(TfEditCookie ec, ITfContext* context, ITfRange* range) {
    if (!context || !range) return;
    ITfRange* end_clone = nullptr;
    if (SUCCEEDED(range->Clone(&end_clone)) && end_clone) {
        end_clone->Collapse(ec, TF_ANCHOR_END);
        TF_SELECTION sel = {};
        sel.range = end_clone;
        sel.style.ase = TF_AE_NONE;
        sel.style.fInterimChar = FALSE;
        context->SetSelection(ec, 1, &sel);
        end_clone->Release();
    }
}

} // namespace

// ---------------------------------------------------------------------------
// EditSessionBase
// ---------------------------------------------------------------------------

EditSessionBase::EditSessionBase(TextService* service, ITfContext* context) noexcept
    : service_(service), context_(context) {
    if (service_) service_->AddRef();
    if (context_) context_->AddRef();
}

EditSessionBase::~EditSessionBase() noexcept {
    if (context_) {
        context_->Release();
        context_ = nullptr;
    }
    if (service_) {
        service_->Release();
        service_ = nullptr;
    }
}

STDMETHODIMP EditSessionBase::QueryInterface(REFIID riid, void** ppvObject) {
    if (!ppvObject) return E_INVALIDARG;
    *ppvObject = nullptr;
    if (IsEqualIID(riid, IID_IUnknown) || IsEqualIID(riid, IID_ITfEditSession)) {
        *ppvObject = static_cast<ITfEditSession*>(this);
        AddRef();
        return S_OK;
    }
    return E_NOINTERFACE;
}

STDMETHODIMP_(ULONG) EditSessionBase::AddRef() {
    return static_cast<ULONG>(InterlockedIncrement(&ref_count_));
}

STDMETHODIMP_(ULONG) EditSessionBase::Release() {
    LONG count = InterlockedDecrement(&ref_count_);
    if (count == 0) {
        delete this;
    }
    return static_cast<ULONG>(count);
}

// ---------------------------------------------------------------------------
// CompositionEditSession
// ---------------------------------------------------------------------------

CompositionEditSession::CompositionEditSession(TextService* service,
                                               ITfContext* context,
                                               std::wstring composition_text,
                                               bool end_composition) noexcept
    : EditSessionBase(service, context),
      composition_text_(std::move(composition_text)),
      end_composition_(end_composition) {}

STDMETHODIMP CompositionEditSession::DoEditSession(TfEditCookie ec) {
    if (!service_ || !context_) return E_FAIL;

    ITfComposition* comp = service_->GetActiveComposition();

    if (end_composition_) {
        if (comp) {
            ITfRange* range = nullptr;
            if (SUCCEEDED(comp->GetRange(&range)) && range) {
                range->SetText(ec, 0, L"", 0);
                CollapseCaretToEnd(ec, context_, range);
                range->Release();
            }
            comp->EndComposition(ec);
            service_->SetActiveComposition(nullptr);
        }
        return S_OK;
    }

    ITfRange* comp_range = nullptr;

    if (!comp) {
        ITfInsertAtSelection* insert_at_sel = nullptr;
        if (FAILED(context_->QueryInterface(IID_ITfInsertAtSelection,
                                            reinterpret_cast<void**>(&insert_at_sel))) ||
            !insert_at_sel) {
            return E_NOINTERFACE;
        }

        ITfRange* inserted = nullptr;
        HRESULT hr = insert_at_sel->InsertTextAtSelection(
            ec, TF_IAS_QUERYONLY, nullptr, 0, &inserted);
        insert_at_sel->Release();
        if (FAILED(hr) || !inserted) {
            return hr;
        }

        ITfContextComposition* ctx_comp = nullptr;
        hr = context_->QueryInterface(IID_ITfContextComposition,
                                      reinterpret_cast<void**>(&ctx_comp));
        if (SUCCEEDED(hr) && ctx_comp) {
            ITfComposition* new_comp = nullptr;
            hr = ctx_comp->StartComposition(
                ec, inserted, static_cast<ITfCompositionSink*>(service_), &new_comp);
            ctx_comp->Release();
            if (SUCCEEDED(hr) && new_comp) {
                service_->SetActiveComposition(new_comp);
                comp = new_comp;
                new_comp->Release(); // TextService holds its own AddRef.
            }
        }
        inserted->Release();
        if (!comp) {
            return FAILED(hr) ? hr : E_FAIL;
        }
    }

    if (FAILED(comp->GetRange(&comp_range)) || !comp_range) {
        return E_FAIL;
    }

    HRESULT hr = comp_range->SetText(
        ec, 0, composition_text_.c_str(), static_cast<LONG>(composition_text_.size()));
    if (SUCCEEDED(hr)) {
        ApplyDisplayAttribute(ec, context_, comp_range, service_->GetDisplayAttrAtom());
        CollapseCaretToEnd(ec, context_, comp_range);

        RECT rc = {};
        if (GetRangeScreenRect(ec, context_, comp_range, rc)) {
            service_->UpdateCaretRect(rc, /*show_candidate_if_pending=*/true);
        }
    }

    comp_range->Release();
    return hr;
}

// ---------------------------------------------------------------------------
// CommitTextEditSession
// ---------------------------------------------------------------------------

CommitTextEditSession::CommitTextEditSession(TextService* service,
                                             ITfContext* context,
                                             std::wstring text_to_commit,
                                             bool clear_composition_first) noexcept
    : EditSessionBase(service, context),
      text_to_commit_(std::move(text_to_commit)),
      clear_composition_first_(clear_composition_first) {}

STDMETHODIMP CommitTextEditSession::DoEditSession(TfEditCookie ec) {
    if (!service_ || !context_) return E_FAIL;

    ITfComposition* comp = service_->GetActiveComposition();
    HRESULT hr = S_OK;
    RECT caret_rc = {};
    bool have_rect = false;

    if (comp) {
        ITfRange* range = nullptr;
        if (SUCCEEDED(comp->GetRange(&range)) && range) {
            hr = range->SetText(
                ec, 0, text_to_commit_.c_str(), static_cast<LONG>(text_to_commit_.size()));
            if (SUCCEEDED(hr)) {
                // Remove composition display attribute before committing final text.
                ITfProperty* prop = nullptr;
                if (SUCCEEDED(context_->GetProperty(tsf_guids::kPropAttribute, &prop)) && prop) {
                    prop->Clear(ec, range);
                    prop->Release();
                }
                CollapseCaretToEnd(ec, context_, range);
                have_rect = GetSelectionCaretRect(ec, context_, caret_rc);
                if (!have_rect) {
                    have_rect = GetRangeScreenRect(ec, context_, range, caret_rc);
                }
            }
            range->Release();
        }
        comp->EndComposition(ec);
        service_->SetActiveComposition(nullptr);
    } else if (!text_to_commit_.empty() || clear_composition_first_) {
        if (!text_to_commit_.empty()) {
            ITfInsertAtSelection* insert_at_sel = nullptr;
            if (SUCCEEDED(context_->QueryInterface(IID_ITfInsertAtSelection,
                                                   reinterpret_cast<void**>(&insert_at_sel))) &&
                insert_at_sel) {
                ITfRange* inserted = nullptr;
                hr = insert_at_sel->InsertTextAtSelection(
                    ec, 0, text_to_commit_.c_str(),
                    static_cast<LONG>(text_to_commit_.size()), &inserted);
                insert_at_sel->Release();
                if (SUCCEEDED(hr) && inserted) {
                    CollapseCaretToEnd(ec, context_, inserted);
                    have_rect = GetSelectionCaretRect(ec, context_, caret_rc);
                    if (!have_rect) {
                        have_rect = GetRangeScreenRect(ec, context_, inserted, caret_rc);
                    }
                    inserted->Release();
                }
            }
        }
    }

    if (have_rect) {
        service_->UpdateCaretRect(caret_rc, /*show_candidate_if_pending=*/true);
    }
    return hr;
}

// ---------------------------------------------------------------------------
// QueryCaretRectEditSession
// ---------------------------------------------------------------------------

QueryCaretRectEditSession::QueryCaretRectEditSession(TextService* service,
                                                     ITfContext* context,
                                                     bool show_mode_toast_after) noexcept
    : EditSessionBase(service, context),
      show_mode_toast_after_(show_mode_toast_after) {}

STDMETHODIMP QueryCaretRectEditSession::DoEditSession(TfEditCookie ec) {
    if (!service_ || !context_) return E_FAIL;

    RECT rc = {};
    if (GetSelectionCaretRect(ec, context_, rc)) {
        service_->UpdateCaretRect(rc, /*show_candidate_if_pending=*/!show_mode_toast_after_);
        if (show_mode_toast_after_) {
            service_->ShowModeToastAt(rc);
        }
    } else if (show_mode_toast_after_) {
        service_->ShowModeToastAt(service_->LastCaretRect());
    }
    return S_OK;
}

} // namespace hkstroke
