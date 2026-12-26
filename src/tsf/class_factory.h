#pragma once

#include <unknwn.h>

namespace hkstroke {

class ClassFactory final : public IClassFactory {
public:
    ClassFactory() noexcept;
    ~ClassFactory() noexcept;

    ClassFactory(const ClassFactory&) = delete;
    ClassFactory& operator=(const ClassFactory&) = delete;

    // IUnknown
    STDMETHODIMP QueryInterface(REFIID riid, void** ppvObject) override;
    STDMETHODIMP_(ULONG) AddRef() override;
    STDMETHODIMP_(ULONG) Release() override;

    // IClassFactory
    STDMETHODIMP CreateInstance(IUnknown* pUnkOuter, REFIID riid, void** ppvObject) override;
    STDMETHODIMP LockServer(BOOL fLock) override;

private:
    LONG ref_count_ = 1;
};

} // namespace hkstroke
