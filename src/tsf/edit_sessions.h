#pragma once

#include "tsf_compat.h"
#include <string>

namespace hkstroke {

class TextService;

class EditSessionBase : public ITfEditSession {
public:
    EditSessionBase(TextService* service, ITfContext* context) noexcept;
    virtual ~EditSessionBase() noexcept;

    EditSessionBase(const EditSessionBase&) = delete;
    EditSessionBase& operator=(const EditSessionBase&) = delete;

    STDMETHODIMP QueryInterface(REFIID riid, void** ppvObject) override;
    STDMETHODIMP_(ULONG) AddRef() override;
    STDMETHODIMP_(ULONG) Release() override;

protected:
    TextService* service_ = nullptr;
    ITfContext*  context_ = nullptr;

private:
    LONG ref_count_ = 1;
};

// Starts, updates, or clears the active TSF composition string and reports the caret screen rect.
class CompositionEditSession final : public EditSessionBase {
public:
    CompositionEditSession(TextService* service,
                           ITfContext* context,
                           std::wstring composition_text,
                           bool end_composition) noexcept;

    STDMETHODIMP DoEditSession(TfEditCookie ec) override;

private:
    std::wstring composition_text_;
    bool         end_composition_ = false;
};

// Commits final text (replacing any active composition or inserting at the selection),
// ends composition, and reports the post-commit caret screen rect for immediate predictions.
class CommitTextEditSession final : public EditSessionBase {
public:
    CommitTextEditSession(TextService* service,
                          ITfContext* context,
                          std::wstring text_to_commit,
                          bool clear_composition_first) noexcept;

    STDMETHODIMP DoEditSession(TfEditCookie ec) override;

private:
    std::wstring text_to_commit_;
    bool         clear_composition_first_ = false;
};

// Read-only edit session that queries the current caret screen rectangle.
class QueryCaretRectEditSession final : public EditSessionBase {
public:
    QueryCaretRectEditSession(TextService* service,
                              ITfContext* context,
                              bool show_mode_toast_after = false) noexcept;

    STDMETHODIMP DoEditSession(TfEditCookie ec) override;

private:
    bool show_mode_toast_after_ = false;
};

} // namespace hkstroke
