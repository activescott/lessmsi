#ifdef _WIN32

#include <lessmsi/nse_core.hpp>
#include <lessmsi/utf_util.hpp>
#include <lessmsi/version.hpp>

#include <windows.h>
#include <olectl.h>
#include <shellapi.h>
#include <shlobj.h>
#include <shlwapi.h>
#include <shobjidl.h>

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

// {8D9E2A64-5B1F-4C77-9E3A-1F4C0B7A2D15}
static const GUID CLSID_LessMsiShellFolder = {
    0x8D9E2A64u, 0x5B1Fu, 0x4C77u, {0x9Eu, 0x3Au, 0x1Fu, 0x4Cu, 0x0Bu, 0x7Au, 0x2Du, 0x15u}
};

// Standard Storage FMTID {B725F130-47EF-101A-A5F1-02608C9EEBAC}
static const GUID kFmtidStorage = {
    0xB725F130u, 0x47EFu, 0x101Au, {0xA5u, 0xF1u, 0x02u, 0x60u, 0x8Cu, 0x9Eu, 0xEBu, 0xACu}
};
static const GUID kFmtidLessMsi = {
    0x4C4D5349u, 0x3230u, 0x4E53u, {0x45u, 0x01u, 0x02u, 0x03u, 0x04u, 0x05u, 0x06u, 0x07u}
};

static HINSTANCE g_hinst = nullptr;
static std::atomic<long> g_dll_refs{0};

namespace {

// ============================================================================
// PIDL helpers
// ============================================================================

LPITEMIDLIST create_child_pidl(const lessmsi::NsePidlItem& item) {
    auto payload = lessmsi::encode_nse_pidl_payload(item);
    size_t cb = 2 + payload.size();
    if (cb > 0xFFFCu) return nullptr;
    auto* pidl = static_cast<LPITEMIDLIST>(CoTaskMemAlloc(cb + 2));
    if (!pidl) return nullptr;
    pidl->mkid.cb = static_cast<USHORT>(cb);
    std::memcpy(pidl->mkid.abID, payload.data(), payload.size());
    auto* term = reinterpret_cast<USHORT*>(reinterpret_cast<uint8_t*>(pidl) + cb);
    *term = 0;
    return pidl;
}

bool decode_child_pidl(PCUITEMID_CHILD pidl, lessmsi::NsePidlItem& out) {
    if (!pidl || pidl->mkid.cb <= 2) return false;
    return lessmsi::decode_nse_pidl_payload(pidl->mkid.abID, pidl->mkid.cb - 2, out);
}

std::string join_rel(const std::string& parent, const std::string& child) {
    if (parent.empty()) return child;
    if (child.empty()) return parent;
    return parent + "/" + child;
}

HRESULT set_strret_wstr(STRRET* sr, const std::wstring& s) {
    if (!sr) return E_INVALIDARG;
    sr->uType = STRRET_WSTR;
    size_t bytes = (s.size() + 1) * sizeof(wchar_t);
    sr->pOleStr = static_cast<LPWSTR>(CoTaskMemAlloc(bytes));
    if (!sr->pOleStr) return E_OUTOFMEMORY;
    std::memcpy(sr->pOleStr, s.c_str(), bytes);
    return S_OK;
}

std::wstring format_size_w(uint64_t sz) {
    wchar_t buf[64]{};
    if (sz < 1024) swprintf(buf, 64, L"%llu B", static_cast<unsigned long long>(sz));
    else if (sz < 1024ULL * 1024ULL) swprintf(buf, 64, L"%.1f KB", static_cast<double>(sz) / 1024.0);
    else swprintf(buf, 64, L"%.2f MB", static_cast<double>(sz) / (1024.0 * 1024.0));
    return buf;
}

std::wstring get_dll_dir() {
    wchar_t buf[MAX_PATH * 4]{};
    GetModuleFileNameW(g_hinst, buf, MAX_PATH * 4);
    return std::filesystem::path(buf).parent_path().wstring();
}

std::wstring get_dll_path() {
    wchar_t buf[MAX_PATH * 4]{};
    GetModuleFileNameW(g_hinst, buf, MAX_PATH * 4);
    return buf;
}

bool has_msi_ext(const std::string& p) {
    return lessmsi::ends_with_ci(p, ".msi") ||
           lessmsi::ends_with_ci(p, ".msm") ||
           lessmsi::ends_with_ci(p, ".msp");
}

// ============================================================================
// Pure COM In-Memory IStream (for drag-and-drop / Ctrl+C copy out of Explorer)
// ============================================================================

class MemoryStream final : public IStream {
public:
    explicit MemoryStream(std::vector<uint8_t> data) : data_(std::move(data)) {
        g_dll_refs.fetch_add(1);
    }
    ~MemoryStream() { g_dll_refs.fetch_sub(1); }

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override {
        if (!ppv) return E_POINTER;
        *ppv = nullptr;
        if (IsEqualIID(riid, IID_IUnknown) || IsEqualIID(riid, IID_ISequentialStream) || IsEqualIID(riid, IID_IStream)) {
            *ppv = static_cast<IStream*>(this);
            AddRef();
            return S_OK;
        }
        return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return static_cast<ULONG>(ref_.fetch_add(1) + 1); }
    ULONG STDMETHODCALLTYPE Release() override {
        ULONG r = static_cast<ULONG>(ref_.fetch_sub(1) - 1);
        if (r == 0) delete this;
        return r;
    }

    HRESULT STDMETHODCALLTYPE Read(void* pv, ULONG cb, ULONG* pcbRead) override {
        if (!pv) return STG_E_INVALIDPOINTER;
        size_t avail = (pos_ < data_.size()) ? (data_.size() - pos_) : 0;
        ULONG to_copy = static_cast<ULONG>(std::min<size_t>(cb, avail));
        if (to_copy > 0) {
            std::memcpy(pv, data_.data() + pos_, to_copy);
            pos_ += to_copy;
        }
        if (pcbRead) *pcbRead = to_copy;
        return (to_copy < cb) ? S_FALSE : S_OK;
    }
    HRESULT STDMETHODCALLTYPE Write(const void*, ULONG, ULONG*) override { return STG_E_ACCESSDENIED; }
    HRESULT STDMETHODCALLTYPE Seek(LARGE_INTEGER dlibMove, DWORD dwOrigin, ULARGE_INTEGER* plibNewPosition) override {
        int64_t base = 0;
        if (dwOrigin == STREAM_SEEK_SET) base = 0;
        else if (dwOrigin == STREAM_SEEK_CUR) base = static_cast<int64_t>(pos_);
        else if (dwOrigin == STREAM_SEEK_END) base = static_cast<int64_t>(data_.size());
        else return STG_E_INVALIDFUNCTION;
        int64_t target = base + dlibMove.QuadPart;
        if (target < 0) return STG_E_INVALIDFUNCTION;
        pos_ = static_cast<size_t>(target);
        if (plibNewPosition) plibNewPosition->QuadPart = pos_;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE SetSize(ULARGE_INTEGER) override { return STG_E_ACCESSDENIED; }
    HRESULT STDMETHODCALLTYPE CopyTo(IStream* pstm, ULARGE_INTEGER cb, ULARGE_INTEGER* pcbRead, ULARGE_INTEGER* pcbWritten) override {
        if (!pstm) return STG_E_INVALIDPOINTER;
        size_t avail = (pos_ < data_.size()) ? (data_.size() - pos_) : 0;
        size_t n = static_cast<size_t>(std::min<uint64_t>(cb.QuadPart, avail));
        ULONG written = 0;
        HRESULT hr = (n > 0) ? pstm->Write(data_.data() + pos_, static_cast<ULONG>(n), &written) : S_OK;
        pos_ += n;
        if (pcbRead) pcbRead->QuadPart = n;
        if (pcbWritten) pcbWritten->QuadPart = written;
        return hr;
    }
    HRESULT STDMETHODCALLTYPE Commit(DWORD) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE Revert() override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE LockRegion(ULARGE_INTEGER, ULARGE_INTEGER, DWORD) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE UnlockRegion(ULARGE_INTEGER, ULARGE_INTEGER, DWORD) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE Stat(STATSTG* pstatstg, DWORD) override {
        if (!pstatstg) return STG_E_INVALIDPOINTER;
        std::memset(pstatstg, 0, sizeof(STATSTG));
        pstatstg->type = STGTY_STREAM;
        pstatstg->cbSize.QuadPart = data_.size();
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE Clone(IStream** ppstm) override {
        if (!ppstm) return STG_E_INVALIDPOINTER;
        auto* c = new MemoryStream(data_);
        c->pos_ = pos_;
        *ppstm = c;
        return S_OK;
    }

private:
    std::atomic<long> ref_{1};
    std::vector<uint8_t> data_;
    size_t pos_ = 0;
};

// ============================================================================
// IEnumIDList
// ============================================================================

class LessMsiEnumIDList final : public IEnumIDList {
public:
    explicit LessMsiEnumIDList(std::vector<LPITEMIDLIST> items) : items_(std::move(items)) {
        g_dll_refs.fetch_add(1);
    }
    ~LessMsiEnumIDList() {
        for (auto* p : items_) CoTaskMemFree(p);
        g_dll_refs.fetch_sub(1);
    }

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override {
        if (!ppv) return E_POINTER;
        *ppv = nullptr;
        if (IsEqualIID(riid, IID_IUnknown) || IsEqualIID(riid, IID_IEnumIDList)) {
            *ppv = static_cast<IEnumIDList*>(this);
            AddRef();
            return S_OK;
        }
        return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return static_cast<ULONG>(ref_.fetch_add(1) + 1); }
    ULONG STDMETHODCALLTYPE Release() override {
        ULONG r = static_cast<ULONG>(ref_.fetch_sub(1) - 1);
        if (r == 0) delete this;
        return r;
    }

    HRESULT STDMETHODCALLTYPE Next(ULONG celt, PITEMID_CHILD* rgelt, ULONG* pceltFetched) override {
        if (!rgelt) return E_POINTER;
        ULONG fetched = 0;
        while (fetched < celt && pos_ < items_.size()) {
            rgelt[fetched] = ILCloneFirst(items_[pos_]);
            if (!rgelt[fetched]) return E_OUTOFMEMORY;
            ++fetched;
            ++pos_;
        }
        if (pceltFetched) *pceltFetched = fetched;
        return (fetched == celt) ? S_OK : S_FALSE;
    }
    HRESULT STDMETHODCALLTYPE Skip(ULONG celt) override {
        pos_ = std::min(items_.size(), pos_ + static_cast<size_t>(celt));
        return (pos_ < items_.size()) ? S_OK : S_FALSE;
    }
    HRESULT STDMETHODCALLTYPE Reset() override { pos_ = 0; return S_OK; }
    HRESULT STDMETHODCALLTYPE Clone(IEnumIDList** ppenum) override {
        if (!ppenum) return E_POINTER;
        std::vector<LPITEMIDLIST> copy;
        copy.reserve(items_.size());
        for (auto* p : items_) copy.push_back(ILCloneFirst(p));
        auto* cl = new LessMsiEnumIDList(std::move(copy));
        cl->pos_ = pos_;
        *ppenum = cl;
        return S_OK;
    }

private:
    std::atomic<long> ref_{1};
    std::vector<LPITEMIDLIST> items_;
    size_t pos_ = 0;
};

// ============================================================================
// IExtractIconW (uses Windows Shell system icons for folders and file types)
// ============================================================================

class LessMsiExtractIcon final : public IExtractIconW {
public:
    LessMsiExtractIcon(bool is_folder, std::wstring name) : is_folder_(is_folder), name_(std::move(name)) {
        g_dll_refs.fetch_add(1);
    }
    ~LessMsiExtractIcon() { g_dll_refs.fetch_sub(1); }

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override {
        if (!ppv) return E_POINTER;
        *ppv = nullptr;
        if (IsEqualIID(riid, IID_IUnknown) || IsEqualIID(riid, IID_IExtractIconW)) {
            *ppv = static_cast<IExtractIconW*>(this);
            AddRef();
            return S_OK;
        }
        return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return static_cast<ULONG>(ref_.fetch_add(1) + 1); }
    ULONG STDMETHODCALLTYPE Release() override {
        ULONG r = static_cast<ULONG>(ref_.fetch_sub(1) - 1);
        if (r == 0) delete this;
        return r;
    }

    HRESULT STDMETHODCALLTYPE GetIconLocation(UINT, PWSTR pszIconFile, UINT cchMax, int* piIndex, UINT* pwFlags) override {
        if (!pszIconFile || !piIndex || !pwFlags) return E_POINTER;
        SHFILEINFOW sfi{};
        DWORD attr = is_folder_ ? FILE_ATTRIBUTE_DIRECTORY : FILE_ATTRIBUTE_NORMAL;
        if (SHGetFileInfoW(name_.c_str(), attr, &sfi, sizeof(sfi),
                           SHGFI_USEFILEATTRIBUTES | SHGFI_ICONLOCATION)) {
            wcsncpy(pszIconFile, sfi.szDisplayName, cchMax - 1);
            pszIconFile[cchMax - 1] = L'\0';
            *piIndex = sfi.iIcon;
            *pwFlags = 0;
            return S_OK;
        }
        wcsncpy(pszIconFile, L"shell32.dll", cchMax - 1);
        pszIconFile[cchMax - 1] = L'\0';
        *piIndex = is_folder_ ? 3 : 0;
        *pwFlags = 0;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE Extract(PCWSTR, UINT, HICON*, HICON*, UINT) override {
        return S_FALSE; // Let Explorer extract from returned location
    }

private:
    std::atomic<long> ref_{1};
    bool is_folder_ = false;
    std::wstring name_;
};

// ============================================================================
// IQueryInfo (rich Explorer hover tooltips)
// ============================================================================

class LessMsiQueryInfo final : public IQueryInfo {
public:
    explicit LessMsiQueryInfo(std::wstring tip) : tip_(std::move(tip)) { g_dll_refs.fetch_add(1); }
    ~LessMsiQueryInfo() { g_dll_refs.fetch_sub(1); }

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override {
        if (!ppv) return E_POINTER;
        *ppv = nullptr;
        if (IsEqualIID(riid, IID_IUnknown) || IsEqualIID(riid, IID_IQueryInfo)) {
            *ppv = static_cast<IQueryInfo*>(this);
            AddRef();
            return S_OK;
        }
        return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return static_cast<ULONG>(ref_.fetch_add(1) + 1); }
    ULONG STDMETHODCALLTYPE Release() override {
        ULONG r = static_cast<ULONG>(ref_.fetch_sub(1) - 1);
        if (r == 0) delete this;
        return r;
    }

    HRESULT STDMETHODCALLTYPE GetInfoTip(DWORD, PWSTR* ppwszTip) override {
        if (!ppwszTip) return E_POINTER;
        size_t bytes = (tip_.size() + 1) * sizeof(wchar_t);
        *ppwszTip = static_cast<PWSTR>(CoTaskMemAlloc(bytes));
        if (!*ppwszTip) return E_OUTOFMEMORY;
        std::memcpy(*ppwszTip, tip_.c_str(), bytes);
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetInfoFlags(DWORD* pdwFlags) override {
        if (pdwFlags) *pdwFlags = 0;
        return S_OK;
    }

private:
    std::atomic<long> ref_{1};
    std::wstring tip_;
};

// ============================================================================
// IDataObject (virtual CFSTR_FILEDESCRIPTORW + CFSTR_FILECONTENTS for drag/copy)
// ============================================================================

class LessMsiDataObject final : public IDataObject {
public:
    struct TransferItem {
        std::wstring drop_rel_path; // Backslash-separated path relative to drag root
        std::string pkg_rel_path;   // Forward-slash path inside NsePackageView
        bool is_dir = false;
        uint64_t size = 0;
    };

    LessMsiDataObject(std::shared_ptr<lessmsi::NsePackageView> view, std::vector<TransferItem> items)
        : view_(std::move(view)), items_(std::move(items)) {
        cf_fgd_ = static_cast<CLIPFORMAT>(RegisterClipboardFormatW(CFSTR_FILEDESCRIPTORW));
        cf_fc_  = static_cast<CLIPFORMAT>(RegisterClipboardFormatW(CFSTR_FILECONTENTS));
        cf_eff_ = static_cast<CLIPFORMAT>(RegisterClipboardFormatW(CFSTR_PREFERREDDROPEFFECT));
        g_dll_refs.fetch_add(1);
    }
    ~LessMsiDataObject() { g_dll_refs.fetch_sub(1); }

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override {
        if (!ppv) return E_POINTER;
        *ppv = nullptr;
        if (IsEqualIID(riid, IID_IUnknown) || IsEqualIID(riid, IID_IDataObject)) {
            *ppv = static_cast<IDataObject*>(this);
            AddRef();
            return S_OK;
        }
        return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return static_cast<ULONG>(ref_.fetch_add(1) + 1); }
    ULONG STDMETHODCALLTYPE Release() override {
        ULONG r = static_cast<ULONG>(ref_.fetch_sub(1) - 1);
        if (r == 0) delete this;
        return r;
    }

    HRESULT STDMETHODCALLTYPE GetData(FORMATETC* pfe, STGMEDIUM* pmed) override {
        if (!pfe || !pmed) return E_INVALIDARG;
        std::memset(pmed, 0, sizeof(STGMEDIUM));

        if (pfe->cfFormat == cf_fgd_ && (pfe->tymed & TYMED_HGLOBAL)) {
            size_t total_sz = sizeof(UINT) + items_.size() * sizeof(FILEDESCRIPTORW);
            HGLOBAL hg = GlobalAlloc(GMEM_MOVEABLE | GMEM_ZEROINIT, total_sz);
            if (!hg) return E_OUTOFMEMORY;
            auto* fgd = static_cast<FILEGROUPDESCRIPTORW*>(GlobalLock(hg));
            fgd->cItems = static_cast<UINT>(items_.size());
            for (size_t i = 0; i < items_.size(); ++i) {
                auto& fd = fgd->fgd[i];
                fd.dwFlags = FD_ATTRIBUTES | FD_FILESIZE | FD_PROGRESSUI;
                fd.dwFileAttributes = items_[i].is_dir ? FILE_ATTRIBUTE_DIRECTORY : FILE_ATTRIBUTE_NORMAL;
                fd.nFileSizeLow  = static_cast<DWORD>(items_[i].size & 0xFFFFFFFFu);
                fd.nFileSizeHigh = static_cast<DWORD>(items_[i].size >> 32);
                wcsncpy(fd.cFileName, items_[i].drop_rel_path.c_str(), MAX_PATH - 1);
                fd.cFileName[MAX_PATH - 1] = L'\0';
            }
            GlobalUnlock(hg);
            pmed->tymed = TYMED_HGLOBAL;
            pmed->hGlobal = hg;
            return S_OK;
        }

        if (pfe->cfFormat == cf_fc_ && (pfe->tymed & TYMED_ISTREAM)) {
            if (pfe->lindex < 0 || static_cast<size_t>(pfe->lindex) >= items_.size()) return DV_E_LINDEX;
            const auto& it = items_[static_cast<size_t>(pfe->lindex)];
            std::vector<uint8_t> bytes;
            if (!it.is_dir && view_) {
                std::string err;
                if (!view_->read_entry_data(it.pkg_rel_path, bytes, err)) {
                    return E_FAIL;
                }
            }
            pmed->tymed = TYMED_ISTREAM;
            pmed->pstm = new MemoryStream(std::move(bytes));
            return S_OK;
        }

        if (pfe->cfFormat == cf_eff_ && (pfe->tymed & TYMED_HGLOBAL)) {
            HGLOBAL hg = GlobalAlloc(GMEM_MOVEABLE, sizeof(DWORD));
            if (!hg) return E_OUTOFMEMORY;
            *static_cast<DWORD*>(GlobalLock(hg)) = DROPEFFECT_COPY;
            GlobalUnlock(hg);
            pmed->tymed = TYMED_HGLOBAL;
            pmed->hGlobal = hg;
            return S_OK;
        }

        return DV_E_FORMATETC;
    }

    HRESULT STDMETHODCALLTYPE GetDataHere(FORMATETC*, STGMEDIUM*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE QueryGetData(FORMATETC* pfe) override {
        if (!pfe) return E_INVALIDARG;
        if (pfe->cfFormat == cf_fgd_ && (pfe->tymed & TYMED_HGLOBAL)) return S_OK;
        if (pfe->cfFormat == cf_fc_ && (pfe->tymed & TYMED_ISTREAM)) return S_OK;
        if (pfe->cfFormat == cf_eff_ && (pfe->tymed & TYMED_HGLOBAL)) return S_OK;
        return DV_E_FORMATETC;
    }
    HRESULT STDMETHODCALLTYPE GetCanonicalFormatEtc(FORMATETC*, FORMATETC* pOut) override {
        if (pOut) pOut->ptd = nullptr;
        return E_NOTIMPL;
    }
    HRESULT STDMETHODCALLTYPE SetData(FORMATETC*, STGMEDIUM*, BOOL) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE EnumFormatEtc(DWORD dwDirection, IEnumFORMATETC** ppenum) override {
        if (!ppenum) return E_POINTER;
        *ppenum = nullptr;
        if (dwDirection != DATADIR_GET) return E_NOTIMPL;
        FORMATETC fmts[3] = {
            {cf_fgd_, nullptr, DVASPECT_CONTENT, -1, TYMED_HGLOBAL},
            {cf_fc_,  nullptr, DVASPECT_CONTENT, -1, TYMED_ISTREAM},
            {cf_eff_, nullptr, DVASPECT_CONTENT, -1, TYMED_HGLOBAL}
        };
        return SHCreateStdEnumFmtEtc(3, fmts, ppenum);
    }
    HRESULT STDMETHODCALLTYPE DAdvise(FORMATETC*, DWORD, IAdviseSink*, DWORD*) override { return OLE_E_ADVISENOTSUPPORTED; }
    HRESULT STDMETHODCALLTYPE DUnadvise(DWORD) override { return OLE_E_ADVISENOTSUPPORTED; }
    HRESULT STDMETHODCALLTYPE EnumDAdvise(IEnumSTATDATA**) override { return OLE_E_ADVISENOTSUPPORTED; }

private:
    std::atomic<long> ref_{1};
    std::shared_ptr<lessmsi::NsePackageView> view_;
    std::vector<TransferItem> items_;
    CLIPFORMAT cf_fgd_ = 0;
    CLIPFORMAT cf_fc_ = 0;
    CLIPFORMAT cf_eff_ = 0;
};

// ============================================================================
// IContextMenu (Open/Preview, Extract to Folder..., Open in LessMSI GUI)
// ============================================================================

class LessMsiContextMenu final : public IContextMenu {
public:
    LessMsiContextMenu(std::shared_ptr<lessmsi::NsePackageView> view,
                       std::string package_path,
                       std::vector<lessmsi::NseEntry> entries)
        : view_(std::move(view)), package_path_(std::move(package_path)), entries_(std::move(entries)) {
        g_dll_refs.fetch_add(1);
    }
    ~LessMsiContextMenu() { g_dll_refs.fetch_sub(1); }

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override {
        if (!ppv) return E_POINTER;
        *ppv = nullptr;
        if (IsEqualIID(riid, IID_IUnknown) || IsEqualIID(riid, IID_IContextMenu)) {
            *ppv = static_cast<IContextMenu*>(this);
            AddRef();
            return S_OK;
        }
        return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return static_cast<ULONG>(ref_.fetch_add(1) + 1); }
    ULONG STDMETHODCALLTYPE Release() override {
        ULONG r = static_cast<ULONG>(ref_.fetch_sub(1) - 1);
        if (r == 0) delete this;
        return r;
    }

    HRESULT STDMETHODCALLTYPE QueryContextMenu(HMENU hmenu, UINT indexMenu, UINT idCmdFirst, UINT, UINT uFlags) override {
        if (uFlags & CMF_DEFAULTONLY) {
            InsertMenuW(hmenu, indexMenu, MF_BYPOSITION | MF_STRING, idCmdFirst + 0, L"&Open");
            SetMenuDefaultItem(hmenu, idCmdFirst + 0, FALSE);
            return MAKE_HRESULT(SEVERITY_SUCCESS, 0, 1);
        }
        InsertMenuW(hmenu, indexMenu++, MF_BYPOSITION | MF_STRING, idCmdFirst + 0, L"&Open / Preview");
        InsertMenuW(hmenu, indexMenu++, MF_BYPOSITION | MF_STRING, idCmdFirst + 1, L"&Extract Selected to Folder...");
        InsertMenuW(hmenu, indexMenu++, MF_BYPOSITION | MF_STRING, idCmdFirst + 2, L"Open Package in &LessMSI GUI");
        SetMenuDefaultItem(hmenu, idCmdFirst + 0, FALSE);
        return MAKE_HRESULT(SEVERITY_SUCCESS, 0, 3);
    }

    HRESULT STDMETHODCALLTYPE InvokeCommand(CMINVOKECOMMANDINFO* pici) override {
        if (!pici || HIWORD(pici->lpVerb) != 0) return E_INVALIDARG;
        UINT cmd = LOWORD(pici->lpVerb);

        if (cmd == 0 && !entries_.empty() && view_) {
            // Open/Preview first file in temp folder via default Windows app
            const auto& e = entries_[0];
            if (e.kind == lessmsi::NseItemKind::MsiFile || e.kind == lessmsi::NseItemKind::VirtualFile) {
                std::vector<uint8_t> data;
                std::string err;
                if (view_->read_entry_data(e.rel_path, data, err)) {
                    wchar_t tdir[MAX_PATH]{};
                    GetTempPathW(MAX_PATH, tdir);
                    std::wstring sub = std::wstring(tdir) + L"LessMSI_Preview";
                    CreateDirectoryW(sub.c_str(), nullptr);
                    std::wstring outp = sub + L"\\" + lessmsi::utf8_to_wstring(e.name);
                    std::string werr;
                    if (lessmsi::write_file_long(lessmsi::wstring_to_utf8(outp),
                                                 data.data(), data.size(), e.dos_date, e.dos_time, 0, werr)) {
                        ShellExecuteW(pici->hwnd, L"open", outp.c_str(), nullptr, sub.c_str(), SW_SHOWNORMAL);
                    }
                }
            }
            return S_OK;
        }

        if (cmd == 1 && !entries_.empty() && view_) {
            BROWSEINFOW bi{};
            bi.hwndOwner = pici->hwnd;
            bi.lpszTitle = L"Select destination folder for extracted MSI items:";
            bi.ulFlags = BIF_NEWDIALOGSTYLE | BIF_RETURNONLYFSDIRS;
            PIDLIST_ABSOLUTE pidl = SHBrowseForFolderW(&bi);
            if (pidl) {
                wchar_t dest[MAX_PATH * 4]{};
                if (SHGetPathFromIDListW(pidl, dest)) {
                    std::string d8 = lessmsi::wstring_to_utf8(dest);
                    std::string err;
                    for (const auto& e : entries_) {
                        view_->extract_subtree(e.rel_path, d8, err);
                    }
                    ShellExecuteW(pici->hwnd, L"explore", dest, nullptr, nullptr, SW_SHOWNORMAL);
                }
                CoTaskMemFree(pidl);
            }
            return S_OK;
        }

        if (cmd == 2 && !package_path_.empty()) {
            std::wstring gui = get_dll_dir() + L"\\lessmsi-gui.exe";
            std::wstring arg = L"\"" + lessmsi::utf8_to_wstring(package_path_) + L"\"";
            ShellExecuteW(pici->hwnd, L"open", gui.c_str(), arg.c_str(), nullptr, SW_SHOWNORMAL);
            return S_OK;
        }

        return E_INVALIDARG;
    }

    HRESULT STDMETHODCALLTYPE GetCommandString(UINT_PTR idCmd, UINT uType, UINT*, CHAR* pszName, UINT cchMax) override {
        if (uType == GCS_HELPTEXTW && pszName && cchMax > 0) {
            const wchar_t* s = (idCmd == 0) ? L"Preview this file from the MSI package"
                             : (idCmd == 1) ? L"Extract selected MSI items to a folder"
                                            : L"Open this package in LessMSI GUI";
            wcsncpy(reinterpret_cast<wchar_t*>(pszName), s, cchMax - 1);
            reinterpret_cast<wchar_t*>(pszName)[cchMax - 1] = L'\0';
            return S_OK;
        }
        return E_NOTIMPL;
    }

private:
    std::atomic<long> ref_{1};
    std::shared_ptr<lessmsi::NsePackageView> view_;
    std::string package_path_;
    std::vector<lessmsi::NseEntry> entries_;
};

// ============================================================================
// IShellFolder2 + IPersistFolder2 + IPersistFile
// ============================================================================

class LessMsiShellFolder final : public IShellFolder2, public IPersistFolder2, public IPersistFile {
public:
    LessMsiShellFolder() { g_dll_refs.fetch_add(1); }
    LessMsiShellFolder(std::string package_path, std::string rel_folder, std::shared_ptr<lessmsi::NsePackageView> view)
        : package_path_(std::move(package_path)), rel_folder_(std::move(rel_folder)), view_(std::move(view)) {
        g_dll_refs.fetch_add(1);
    }
    ~LessMsiShellFolder() {
        if (pidl_root_) CoTaskMemFree(pidl_root_);
        g_dll_refs.fetch_sub(1);
    }

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override {
        if (!ppv) return E_POINTER;
        *ppv = nullptr;
        if (IsEqualIID(riid, IID_IUnknown) || IsEqualIID(riid, IID_IShellFolder) || IsEqualIID(riid, IID_IShellFolder2)) {
            *ppv = static_cast<IShellFolder2*>(this);
        } else if (IsEqualIID(riid, IID_IPersist) || IsEqualIID(riid, IID_IPersistFolder) || IsEqualIID(riid, IID_IPersistFolder2)) {
            *ppv = static_cast<IPersistFolder2*>(this);
        } else if (IsEqualIID(riid, IID_IPersistFile)) {
            *ppv = static_cast<IPersistFile*>(this);
        } else {
            return E_NOINTERFACE;
        }
        AddRef();
        return S_OK;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return static_cast<ULONG>(ref_.fetch_add(1) + 1); }
    ULONG STDMETHODCALLTYPE Release() override {
        ULONG r = static_cast<ULONG>(ref_.fetch_sub(1) - 1);
        if (r == 0) delete this;
        return r;
    }

    // IPersist
    HRESULT STDMETHODCALLTYPE GetClassID(CLSID* pClassID) override {
        if (!pClassID) return E_POINTER;
        *pClassID = CLSID_LessMsiShellFolder;
        return S_OK;
    }

    // IPersistFolder / IPersistFolder2
    HRESULT STDMETHODCALLTYPE Initialize(PCIDLIST_ABSOLUTE pidl) override {
        if (pidl_root_) { CoTaskMemFree(pidl_root_); pidl_root_ = nullptr; }
        if (pidl) pidl_root_ = ILCloneFull(pidl);

        // If initialized directly from a filesystem .msi/.msm/.msp PIDL (default-handler mode), open it!
        if (pidl && package_path_.empty()) {
            wchar_t fspath[MAX_PATH * 4]{};
            if (SHGetPathFromIDListW(pidl, fspath)) {
                std::string p8 = lessmsi::wstring_to_utf8(fspath);
                if (has_msi_ext(p8)) {
                    package_path_ = p8;
                    rel_folder_.clear();
                    ensure_loaded();
                }
            }
        }
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE GetCurFolder(PIDLIST_ABSOLUTE* ppidl) override {
        if (!ppidl) return E_POINTER;
        *ppidl = pidl_root_ ? ILCloneFull(pidl_root_) : nullptr;
        return *ppidl ? S_OK : S_FALSE;
    }

    // IPersistFile (used when Explorer binds directly to a package path)
    HRESULT STDMETHODCALLTYPE IsDirty() override { return S_FALSE; }
    HRESULT STDMETHODCALLTYPE Load(LPCOLESTR pszFileName, DWORD) override {
        if (!pszFileName) return E_INVALIDARG;
        package_path_ = lessmsi::wstring_to_utf8(pszFileName);
        rel_folder_.clear();
        view_.reset();
        return ensure_loaded() ? S_OK : E_FAIL;
    }
    HRESULT STDMETHODCALLTYPE Save(LPCOLESTR, BOOL) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE SaveCompleted(LPCOLESTR) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE GetCurFile(LPOLESTR* ppszFileName) override {
        if (!ppszFileName) return E_POINTER;
        std::wstring w = lessmsi::utf8_to_wstring(package_path_);
        size_t bytes = (w.size() + 1) * sizeof(wchar_t);
        *ppszFileName = static_cast<LPOLESTR>(CoTaskMemAlloc(bytes));
        if (!*ppszFileName) return E_OUTOFMEMORY;
        std::memcpy(*ppszFileName, w.c_str(), bytes);
        return S_OK;
    }

    // IShellFolder
    HRESULT STDMETHODCALLTYPE ParseDisplayName(HWND, IBindCtx*, LPWSTR pszDisplayName,
                                               ULONG* pchEaten, PIDLIST_RELATIVE* ppidl, ULONG* pdwAttributes) override {
        if (!pszDisplayName || !ppidl) return E_INVALIDARG;
        *ppidl = nullptr;
        std::string name8 = lessmsi::wstring_to_utf8(pszDisplayName);

        // If we are the top-level CLSID root (no package bound yet), accept a full .msi/.msm/.msp path!
        if (package_path_.empty()) {
            if (has_msi_ext(name8) && lessmsi::file_exists_long(name8)) {
                lessmsi::NsePidlItem item;
                item.kind = lessmsi::NseItemKind::PackageRoot;
                item.name = name8;
                *ppidl = create_child_pidl(item);
                if (pchEaten) *pchEaten = static_cast<ULONG>(wcslen(pszDisplayName));
                if (pdwAttributes) *pdwAttributes &= (SFGAO_FOLDER | SFGAO_HASSUBFOLDER | SFGAO_BROWSABLE);
                return *ppidl ? S_OK : E_OUTOFMEMORY;
            }
            return E_INVALIDARG;
        }

        if (!ensure_loaded()) return E_FAIL;
        // Split path segments and chain relative PIDLs
        std::string norm = name8;
        std::replace(norm.begin(), norm.end(), '\\', '/');
        std::string cur_rel = rel_folder_;
        PIDLIST_RELATIVE full = nullptr;

        size_t pos = 0;
        while (pos < norm.size()) {
            size_t slash = norm.find('/', pos);
            std::string seg = (slash == std::string::npos) ? norm.substr(pos) : norm.substr(pos, slash - pos);
            pos = (slash == std::string::npos) ? norm.size() : slash + 1;
            if (seg.empty()) continue;

            std::string next_rel = join_rel(cur_rel, seg);
            lessmsi::NseEntry entry;
            if (!view_->find_entry(next_rel, entry)) {
                if (full) CoTaskMemFree(full);
                return HRESULT_FROM_WIN32(ERROR_FILE_NOT_FOUND);
            }
            lessmsi::NsePidlItem item;
            item.kind = entry.kind;
            item.size = entry.size;
            item.dos_date = entry.dos_date;
            item.dos_time = entry.dos_time;
            item.name = entry.name;
            item.extra_key = entry.file_key;
            LPITEMIDLIST seg_pidl = create_child_pidl(item);
            if (!seg_pidl) {
                if (full) CoTaskMemFree(full);
                return E_OUTOFMEMORY;
            }
            PIDLIST_RELATIVE combined = full ? ILCombine(full, seg_pidl) : ILClone(seg_pidl);
            CoTaskMemFree(seg_pidl);
            if (full) CoTaskMemFree(full);
            full = combined;
            cur_rel = next_rel;
        }
        *ppidl = full;
        if (pchEaten) *pchEaten = static_cast<ULONG>(wcslen(pszDisplayName));
        return full ? S_OK : E_INVALIDARG;
    }

    HRESULT STDMETHODCALLTYPE EnumObjects(HWND, SHCONTF grfFlags, IEnumIDList** ppenumIDList) override {
        if (!ppenumIDList) return E_POINTER;
        *ppenumIDList = nullptr;
        std::vector<LPITEMIDLIST> out;

        if (!package_path_.empty() && ensure_loaded()) {
            bool want_folders = (grfFlags & SHCONTF_FOLDERS) != 0;
            bool want_files   = (grfFlags & SHCONTF_NONFOLDERS) != 0;
            for (const auto& e : view_->list_children(rel_folder_)) {
                bool is_dir = (e.kind == lessmsi::NseItemKind::Folder);
                if ((is_dir && !want_folders) || (!is_dir && !want_files)) continue;
                lessmsi::NsePidlItem item;
                item.kind = e.kind;
                item.size = e.size;
                item.dos_date = e.dos_date;
                item.dos_time = e.dos_time;
                item.name = e.name;
                item.extra_key = e.file_key;
                if (LPITEMIDLIST p = create_child_pidl(item)) out.push_back(p);
            }
        }

        *ppenumIDList = new LessMsiEnumIDList(std::move(out));
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE BindToObject(PCUIDLIST_RELATIVE pidl, IBindCtx* pbc, REFIID riid, void** ppv) override {
        if (!pidl || !ppv) return E_INVALIDARG;
        *ppv = nullptr;

        lessmsi::NsePidlItem first;
        if (!decode_child_pidl(pidl, first)) return E_INVALIDARG;

        std::string next_pkg = package_path_;
        std::string next_rel = rel_folder_;
        std::shared_ptr<lessmsi::NsePackageView> next_view = view_;

        if (first.kind == lessmsi::NseItemKind::PackageRoot) {
            next_pkg = first.name;
            next_rel.clear();
            std::string err;
            next_view = lessmsi::get_cached_nse_package(next_pkg, false, err);
            if (!next_view) return E_FAIL;
        } else if (first.kind == lessmsi::NseItemKind::Folder) {
            if (!ensure_loaded()) return E_FAIL;
            next_rel = join_rel(rel_folder_, first.name);
            next_view = view_;
        } else {
            return E_INVALIDARG;
        }

        auto* sub = new LessMsiShellFolder(next_pkg, next_rel, next_view);
        if (pidl_root_) {
            LPITEMIDLIST first_only = ILCloneFirst(pidl);
            if (first_only) {
                PIDLIST_ABSOLUTE child_abs = ILCombine(pidl_root_, first_only);
                if (child_abs) {
                    sub->pidl_root_ = child_abs;
                }
                CoTaskMemFree(first_only);
            }
        }

        PCUIDLIST_RELATIVE rest = ILNext(pidl);
        HRESULT hr = S_OK;
        if (rest && rest->mkid.cb != 0) {
            hr = sub->BindToObject(rest, pbc, riid, ppv);
        } else {
            hr = sub->QueryInterface(riid, ppv);
        }
        sub->Release();
        return hr;
    }

    HRESULT STDMETHODCALLTYPE BindToStorage(PCUIDLIST_RELATIVE pidl, IBindCtx*, REFIID riid, void** ppv) override {
        if (!pidl || !ppv) return E_INVALIDARG;
        *ppv = nullptr;
        if (!IsEqualIID(riid, IID_IStream)) return E_NOINTERFACE;
        lessmsi::NsePidlItem item;
        if (!decode_child_pidl(pidl, item) || !ensure_loaded()) return E_INVALIDARG;
        std::vector<uint8_t> bytes;
        std::string err;
        if (!view_->read_entry_data(join_rel(rel_folder_, item.name), bytes, err)) return E_FAIL;
        *ppv = new MemoryStream(std::move(bytes));
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE CompareIDs(LPARAM lParam, PCUIDLIST_RELATIVE pidl1, PCUIDLIST_RELATIVE pidl2) override {
        lessmsi::NsePidlItem a, b;
        if (!decode_child_pidl(pidl1, a) || !decode_child_pidl(pidl2, b)) return E_INVALIDARG;
        bool ad = (a.kind == lessmsi::NseItemKind::Folder || a.kind == lessmsi::NseItemKind::PackageRoot);
        bool bd = (b.kind == lessmsi::NseItemKind::Folder || b.kind == lessmsi::NseItemKind::PackageRoot);
        if (ad != bd) return MAKE_HRESULT(SEVERITY_SUCCESS, 0, static_cast<USHORT>(ad ? -1 : 1));

        int col = static_cast<int>(lParam & SHCIDS_COLUMNMASK);
        int cmp = 0;
        if (col == 1) { // Size
            cmp = (a.size < b.size) ? -1 : (a.size > b.size) ? 1 : 0;
        }
        if (cmp == 0) {
            std::string la = lessmsi::to_lower_ascii(a.name);
            std::string lb = lessmsi::to_lower_ascii(b.name);
            cmp = (la < lb) ? -1 : (la > lb) ? 1 : 0;
        }
        return MAKE_HRESULT(SEVERITY_SUCCESS, 0, static_cast<USHORT>(cmp));
    }

    HRESULT STDMETHODCALLTYPE CreateViewObject(HWND hwndOwner, REFIID riid, void** ppv) override {
        if (!ppv) return E_POINTER;
        *ppv = nullptr;
        if (IsEqualIID(riid, IID_IShellView)) {
            SFV_CREATE sfv{};
            sfv.cbSize = sizeof(sfv);
            sfv.pshf = static_cast<IShellFolder*>(this);
            sfv.psvOuter = nullptr;
            sfv.psfvcb = nullptr;
            return SHCreateShellFolderView(&sfv, reinterpret_cast<IShellView**>(ppv));
        }
        (void)hwndOwner;
        return E_NOINTERFACE;
    }

    HRESULT STDMETHODCALLTYPE GetAttributesOf(UINT cidl, PCUITEMID_CHILD_ARRAY apidl, SFGAOF* rgfInOut) override {
        if (!rgfInOut) return E_INVALIDARG;
        SFGAOF mask = *rgfInOut;
        SFGAOF common = 0xFFFFFFFFu;
        for (UINT i = 0; i < cidl; ++i) {
            lessmsi::NsePidlItem item;
            if (!decode_child_pidl(apidl[i], item)) continue;
            SFGAOF attr = SFGAO_CANCOPY | SFGAO_HASPROPSHEET;
            if (item.kind == lessmsi::NseItemKind::Folder || item.kind == lessmsi::NseItemKind::PackageRoot) {
                attr |= SFGAO_FOLDER | SFGAO_HASSUBFOLDER | SFGAO_BROWSABLE | SFGAO_STORAGEANCESTOR;
            } else {
                attr |= SFGAO_STREAM;
            }
            common &= attr;
        }
        *rgfInOut = (cidl == 0) ? (mask & (SFGAO_FOLDER | SFGAO_BROWSABLE)) : (mask & common);
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE GetUIObjectOf(HWND, UINT cidl, PCUITEMID_CHILD_ARRAY apidl,
                                            REFIID riid, UINT*, void** ppv) override {
        if (!ppv || cidl == 0 || !apidl) return E_INVALIDARG;
        *ppv = nullptr;

        if (IsEqualIID(riid, IID_IExtractIconW)) {
            lessmsi::NsePidlItem item;
            if (!decode_child_pidl(apidl[0], item)) return E_INVALIDARG;
            bool is_dir = (item.kind == lessmsi::NseItemKind::Folder || item.kind == lessmsi::NseItemKind::PackageRoot);
            *ppv = new LessMsiExtractIcon(is_dir, lessmsi::utf8_to_wstring(item.name));
            return S_OK;
        }

        if (IsEqualIID(riid, IID_IQueryInfo)) {
            lessmsi::NsePidlItem item;
            if (!decode_child_pidl(apidl[0], item)) return E_INVALIDARG;
            std::wstring tip = lessmsi::utf8_to_wstring(item.name);
            if (ensure_loaded()) {
                lessmsi::NseEntry e;
                if (view_->find_entry(join_rel(rel_folder_, item.name), e)) {
                    if (e.kind == lessmsi::NseItemKind::Folder) {
                        tip += L"\nType: MSI Virtual Folder";
                    } else {
                        tip += L"\nSize: " + format_size_w(e.size);
                        if (!e.version.empty()) tip += L"\nVersion: " + lessmsi::utf8_to_wstring(e.version);
                        if (!e.component.empty()) tip += L"\nComponent: " + lessmsi::utf8_to_wstring(e.component);
                        if (!e.file_key.empty()) tip += L"\nKey: " + lessmsi::utf8_to_wstring(e.file_key);
                    }
                }
            }
            *ppv = new LessMsiQueryInfo(std::move(tip));
            return S_OK;
        }

        if (IsEqualIID(riid, IID_IDataObject)) {
            if (!ensure_loaded()) return E_FAIL;
            std::vector<LessMsiDataObject::TransferItem> items;
            auto add_recursive = [&](auto& self, const std::string& pkg_rel, const std::wstring& drop_rel) -> void {
                lessmsi::NseEntry e;
                if (!view_->find_entry(pkg_rel, e)) return;
                if (e.kind == lessmsi::NseItemKind::Folder) {
                    items.push_back({drop_rel, pkg_rel, true, 0});
                    for (const auto& ch : view_->list_children(pkg_rel)) {
                        self(self, ch.rel_path, drop_rel + L"\\" + lessmsi::utf8_to_wstring(ch.name));
                    }
                } else {
                    items.push_back({drop_rel, pkg_rel, false, e.size});
                }
            };
            for (UINT i = 0; i < cidl; ++i) {
                lessmsi::NsePidlItem item;
                if (!decode_child_pidl(apidl[i], item)) continue;
                add_recursive(add_recursive, join_rel(rel_folder_, item.name), lessmsi::utf8_to_wstring(item.name));
            }
            *ppv = new LessMsiDataObject(view_, std::move(items));
            return S_OK;
        }

        if (IsEqualIID(riid, IID_IContextMenu)) {
            std::vector<lessmsi::NseEntry> entries;
            if (ensure_loaded()) {
                for (UINT i = 0; i < cidl; ++i) {
                    lessmsi::NsePidlItem item;
                    if (!decode_child_pidl(apidl[i], item)) continue;
                    lessmsi::NseEntry e;
                    if (view_->find_entry(join_rel(rel_folder_, item.name), e)) entries.push_back(std::move(e));
                }
            }
            *ppv = new LessMsiContextMenu(view_, package_path_, std::move(entries));
            return S_OK;
        }

        return E_NOINTERFACE;
    }

    HRESULT STDMETHODCALLTYPE GetDisplayNameOf(PCUITEMID_CHILD pidl, SHGDNF uFlags, STRRET* pName) override {
        if (!pidl || !pName) return E_INVALIDARG;
        lessmsi::NsePidlItem item;
        if (!decode_child_pidl(pidl, item)) return E_INVALIDARG;

        if (item.kind == lessmsi::NseItemKind::PackageRoot) {
            if (uFlags & SHGDN_FORPARSING) {
                return set_strret_wstr(pName, lessmsi::utf8_to_wstring(item.name));
            }
            auto fn = std::filesystem::path(lessmsi::utf8_to_wstring(item.name)).filename().wstring();
            return set_strret_wstr(pName, fn.empty() ? lessmsi::utf8_to_wstring(item.name) : fn);
        }
        return set_strret_wstr(pName, lessmsi::utf8_to_wstring(item.name));
    }

    HRESULT STDMETHODCALLTYPE SetNameOf(HWND, PCUITEMID_CHILD, LPCWSTR, SHGDNF, PITEMID_CHILD*) override {
        return E_NOTIMPL;
    }

    // IShellFolder2
    HRESULT STDMETHODCALLTYPE GetDefaultSearchGUID(GUID*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE EnumSearches(IEnumExtraSearch**) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE GetDefaultColumn(DWORD, ULONG* pSort, ULONG* pDisplay) override {
        if (pSort) *pSort = 0;
        if (pDisplay) *pDisplay = 0;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetDefaultColumnState(UINT iColumn, SHCOLSTATEF* pcsFlags) override {
        if (!pcsFlags || iColumn >= 5) return E_INVALIDARG;
        *pcsFlags = SHCOLSTATE_ONBYDEFAULT | ((iColumn == 1) ? SHCOLSTATE_TYPE_INT : SHCOLSTATE_TYPE_STR);
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetDetailsEx(PCUITEMID_CHILD pidl, const SHCOLUMNID* pscid, VARIANT* pv) override {
        if (!pidl || !pscid || !pv) return E_INVALIDARG;
        VariantInit(pv);
        UINT col = 0xFFFFu;
        if (IsEqualGUID(pscid->fmtid, kFmtidStorage)) {
            if (pscid->pid == 10) col = 0;      // Name
            else if (pscid->pid == 12) col = 1; // Size
            else if (pscid->pid == 4) col = 2;  // Type
        } else if (IsEqualGUID(pscid->fmtid, kFmtidLessMsi)) {
            if (pscid->pid == 1) col = 3; // Version
            else if (pscid->pid == 2) col = 4; // Component
        }
        if (col == 0xFFFFu) return E_FAIL;

        SHELLDETAILS sd{};
        HRESULT hr = GetDetailsOf(pidl, col, &sd);
        if (FAILED(hr)) return hr;
        if (sd.str.uType == STRRET_WSTR && sd.str.pOleStr) {
            pv->vt = VT_BSTR;
            pv->bstrVal = SysAllocString(sd.str.pOleStr);
            CoTaskMemFree(sd.str.pOleStr);
            return pv->bstrVal ? S_OK : E_OUTOFMEMORY;
        }
        return E_FAIL;
    }

    HRESULT STDMETHODCALLTYPE GetDetailsOf(PCUITEMID_CHILD pidl, UINT iColumn, SHELLDETAILS* psd) override {
        if (!psd || iColumn >= 5) return E_INVALIDARG;
        static const wchar_t* kCols[5] = {L"Name", L"Size", L"Type", L"Version", L"Component"};
        static const int kWidths[5]    = {30, 14, 18, 16, 24};
        psd->fmt = (iColumn == 1) ? LVCFMT_RIGHT : LVCFMT_LEFT;
        psd->cxChar = kWidths[iColumn];
        if (!pidl) {
            return set_strret_wstr(&psd->str, kCols[iColumn]);
        }

        lessmsi::NsePidlItem item;
        if (!decode_child_pidl(pidl, item)) return E_INVALIDARG;

        lessmsi::NseEntry entry;
        bool has_entry = ensure_loaded() && view_->find_entry(join_rel(rel_folder_, item.name), entry);
        bool is_dir = (item.kind == lessmsi::NseItemKind::Folder || item.kind == lessmsi::NseItemKind::PackageRoot);

        switch (iColumn) {
            case 0: return set_strret_wstr(&psd->str, lessmsi::utf8_to_wstring(item.name));
            case 1: return set_strret_wstr(&psd->str, is_dir ? L"" : format_size_w(has_entry ? entry.size : item.size));
            case 2:
                if (is_dir) return set_strret_wstr(&psd->str, L"MSI Folder");
                if (item.kind == lessmsi::NseItemKind::VirtualFile) return set_strret_wstr(&psd->str, L"MSI Metadata");
                return set_strret_wstr(&psd->str, L"MSI File");
            case 3: return set_strret_wstr(&psd->str, has_entry ? lessmsi::utf8_to_wstring(entry.version) : L"");
            case 4: return set_strret_wstr(&psd->str, has_entry ? lessmsi::utf8_to_wstring(entry.component) : L"");
            default: return E_INVALIDARG;
        }
    }

    HRESULT STDMETHODCALLTYPE MapColumnToSCID(UINT iColumn, SHCOLUMNID* pscid) override {
        if (!pscid || iColumn >= 5) return E_INVALIDARG;
        switch (iColumn) {
            case 0: pscid->fmtid = kFmtidStorage; pscid->pid = 10; return S_OK;
            case 1: pscid->fmtid = kFmtidStorage; pscid->pid = 12; return S_OK;
            case 2: pscid->fmtid = kFmtidStorage; pscid->pid = 4;  return S_OK;
            case 3: pscid->fmtid = kFmtidLessMsi; pscid->pid = 1;  return S_OK;
            case 4: pscid->fmtid = kFmtidLessMsi; pscid->pid = 2;  return S_OK;
            default: return E_INVALIDARG;
        }
    }

private:
    bool ensure_loaded() {
        if (view_) return true;
        if (package_path_.empty()) return false;
        std::string err;
        view_ = lessmsi::get_cached_nse_package(package_path_, false, err);
        return view_ != nullptr;
    }

    std::atomic<long> ref_{1};
    PIDLIST_ABSOLUTE pidl_root_ = nullptr;
    std::string package_path_;
    std::string rel_folder_;
    std::shared_ptr<lessmsi::NsePackageView> view_;
};

// ============================================================================
// IClassFactory
// ============================================================================

class LessMsiClassFactory final : public IClassFactory {
public:
    LessMsiClassFactory() { g_dll_refs.fetch_add(1); }
    ~LessMsiClassFactory() { g_dll_refs.fetch_sub(1); }

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override {
        if (!ppv) return E_POINTER;
        *ppv = nullptr;
        if (IsEqualIID(riid, IID_IUnknown) || IsEqualIID(riid, IID_IClassFactory)) {
            *ppv = static_cast<IClassFactory*>(this);
            AddRef();
            return S_OK;
        }
        return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return static_cast<ULONG>(ref_.fetch_add(1) + 1); }
    ULONG STDMETHODCALLTYPE Release() override {
        ULONG r = static_cast<ULONG>(ref_.fetch_sub(1) - 1);
        if (r == 0) delete this;
        return r;
    }
    HRESULT STDMETHODCALLTYPE CreateInstance(IUnknown* pOuter, REFIID riid, void** ppv) override {
        if (pOuter) return CLASS_E_NOAGGREGATION;
        auto* obj = new LessMsiShellFolder();
        HRESULT hr = obj->QueryInterface(riid, ppv);
        obj->Release();
        return hr;
    }
    HRESULT STDMETHODCALLTYPE LockServer(BOOL fLock) override {
        if (fLock) g_dll_refs.fetch_add(1);
        else g_dll_refs.fetch_sub(1);
        return S_OK;
    }

private:
    std::atomic<long> ref_{1};
};

// ============================================================================
// Per-User / Machine Registry Helpers
// ============================================================================

bool set_reg_sz(HKEY root, const std::wstring& subkey, const wchar_t* name, const std::wstring& val) {
    HKEY hk = nullptr;
    if (RegCreateKeyExW(root, subkey.c_str(), 0, nullptr, 0, KEY_WRITE, nullptr, &hk, nullptr) != ERROR_SUCCESS) {
        return false;
    }
    LONG rc = RegSetValueExW(hk, name, 0, REG_SZ,
                             reinterpret_cast<const BYTE*>(val.c_str()),
                             static_cast<DWORD>((val.size() + 1) * sizeof(wchar_t)));
    RegCloseKey(hk);
    return rc == ERROR_SUCCESS;
}

bool set_reg_dw(HKEY root, const std::wstring& subkey, const wchar_t* name, DWORD val) {
    HKEY hk = nullptr;
    if (RegCreateKeyExW(root, subkey.c_str(), 0, nullptr, 0, KEY_WRITE, nullptr, &hk, nullptr) != ERROR_SUCCESS) {
        return false;
    }
    LONG rc = RegSetValueExW(hk, name, 0, REG_DWORD, reinterpret_cast<const BYTE*>(&val), sizeof(val));
    RegCloseKey(hk);
    return rc == ERROR_SUCCESS;
}

HRESULT register_nse_internal(HKEY root, const std::wstring& prefix) {
    const std::wstring clsid = L"{8D9E2A64-5B1F-4C77-9E3A-1F4C0B7A2D15}";
    const std::wstring clsid_key = prefix + L"CLSID\\" + clsid;
    const std::wstring dll_path = get_dll_path();
    const std::wstring icon_path = get_dll_dir() + L"\\lessmsi-gui.exe,0";

    if (!set_reg_sz(root, clsid_key, nullptr, L"LessMSI Virtual Package Folder")) return E_ACCESSDENIED;
    if (!set_reg_sz(root, clsid_key + L"\\InprocServer32", nullptr, dll_path)) return E_ACCESSDENIED;
    set_reg_sz(root, clsid_key + L"\\InprocServer32", L"ThreadingModel", L"Apartment");
    set_reg_sz(root, clsid_key + L"\\DefaultIcon", nullptr, icon_path);
    // SFGAO_FOLDER | SFGAO_HASSUBFOLDER | SFGAO_BROWSABLE | SFGAO_STORAGEANCESTOR | SFGAO_CANCOPY
    set_reg_dw(root, clsid_key + L"\\ShellFolder", L"Attributes",
               SFGAO_FOLDER | SFGAO_HASSUBFOLDER | SFGAO_BROWSABLE | SFGAO_STORAGEANCESTOR | SFGAO_CANCOPY);
    // Browsable Shell Extension category {00021490-0000-0000-C000-000000000046}
    set_reg_sz(root, clsid_key + L"\\Implemented Categories\\{00021490-0000-0000-C000-000000000046}", nullptr, L"");

    // Safe right-click "Browse as Folder (LessMSI)" verb on .msi, .msm, .msp
    std::wstring browse_cmd = L"rundll32.exe \"" + dll_path + L"\",BrowsePackageW \"%1\"";
    const wchar_t* targets[] = {
        L"Msi.Package\\shell\\LessMSIBrowse",
        L"SystemFileAssociations\\.msi\\shell\\LessMSIBrowse",
        L"SystemFileAssociations\\.msm\\shell\\LessMSIBrowse",
        L"SystemFileAssociations\\.msp\\shell\\LessMSIBrowse",
        L".msm\\shell\\LessMSIBrowse",
        L".msp\\shell\\LessMSIBrowse"
    };
    for (const wchar_t* t : targets) {
        std::wstring k = prefix + t;
        set_reg_sz(root, k, nullptr, L"Browse as &Folder (LessMSI)");
        set_reg_sz(root, k, L"Icon", icon_path);
        set_reg_sz(root, k + L"\\command", nullptr, browse_cmd);
    }

    SHChangeNotify(SHCNE_ASSOCCHANGED, SHCNF_IDLIST, nullptr, nullptr);
    return S_OK;
}

HRESULT unregister_nse_internal(HKEY root, const std::wstring& prefix) {
    const std::wstring clsid = L"{8D9E2A64-5B1F-4C77-9E3A-1F4C0B7A2D15}";
    RegDeleteTreeW(root, (prefix + L"CLSID\\" + clsid).c_str());
    const wchar_t* targets[] = {
        L"Msi.Package\\shell\\LessMSIBrowse",
        L"SystemFileAssociations\\.msi\\shell\\LessMSIBrowse",
        L"SystemFileAssociations\\.msm\\shell\\LessMSIBrowse",
        L"SystemFileAssociations\\.msp\\shell\\LessMSIBrowse",
        L".msm\\shell\\LessMSIBrowse",
        L".msp\\shell\\LessMSIBrowse"
    };
    for (const wchar_t* t : targets) {
        RegDeleteTreeW(root, (prefix + t).c_str());
    }
    SHChangeNotify(SHCNE_ASSOCCHANGED, SHCNF_IDLIST, nullptr, nullptr);
    return S_OK;
}

} // namespace

// ============================================================================
// DLL Entry Points & Exported COM / Rundll32 Functions
// ============================================================================

extern "C" BOOL WINAPI DllMain(HINSTANCE hinst, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH) {
        g_hinst = hinst;
        DisableThreadLibraryCalls(hinst);
    }
    return TRUE;
}

extern "C" HRESULT STDAPICALLTYPE DllCanUnloadNow() {
    return (g_dll_refs.load() == 0) ? S_OK : S_FALSE;
}

extern "C" HRESULT STDAPICALLTYPE DllGetClassObject(REFCLSID rclsid, REFIID riid, void** ppv) {
    if (!ppv) return E_POINTER;
    *ppv = nullptr;
    if (!IsEqualCLSID(rclsid, CLSID_LessMsiShellFolder)) return CLASS_E_CLASSNOTAVAILABLE;
    auto* cf = new LessMsiClassFactory();
    HRESULT hr = cf->QueryInterface(riid, ppv);
    cf->Release();
    return hr;
}

extern "C" HRESULT STDAPICALLTYPE DllRegisterServer() {
    // Try per-user HKCU first (works with zero elevation on Windows 10/11); also update HKCR if elevated
    HRESULT hr_user = register_nse_internal(HKEY_CURRENT_USER, L"Software\\Classes\\");
    HRESULT hr_sys  = register_nse_internal(HKEY_CLASSES_ROOT, L"");
    return (SUCCEEDED(hr_user) || SUCCEEDED(hr_sys)) ? S_OK : hr_user;
}

extern "C" HRESULT STDAPICALLTYPE DllUnregisterServer() {
    unregister_nse_internal(HKEY_CURRENT_USER, L"Software\\Classes\\");
    unregister_nse_internal(HKEY_CLASSES_ROOT, L"");
    return S_OK;
}

// Opens an .msi/.msm/.msp directly as a virtual folder inside Windows File Explorer!
// Invocable via: rundll32.exe lessmsi-nse.dll,BrowsePackageW "C:\path\to\file.msi"
extern "C" void CALLBACK BrowsePackageW(HWND hwnd, HINSTANCE, LPWSTR lpszCmdLine, int nCmdShow) {
    if (!lpszCmdLine) return;
    std::wstring path = lpszCmdLine;
    while (!path.empty() && (path.front() == L' ' || path.front() == L'"')) path.erase(path.begin());
    while (!path.empty() && (path.back() == L' ' || path.back() == L'"')) path.pop_back();
    if (path.empty()) return;

    // Ensure our CLSID is registered in HKCU so Explorer can bind immediately even in portable mode!
    register_nse_internal(HKEY_CURRENT_USER, L"Software\\Classes\\");

    HRESULT hr_com = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);

    // Build full PIDL: [::{CLSID_LessMsiShellFolder}] + [PackageRoot(full_path)]
    wchar_t full_buf[MAX_PATH * 4]{};
    DWORD n = GetFullPathNameW(path.c_str(), MAX_PATH * 4, full_buf, nullptr);
    std::wstring abs_path = (n > 0 && n < MAX_PATH * 4) ? std::wstring(full_buf) : path;

    PIDLIST_ABSOLUTE root_pidl = nullptr;
    HRESULT hr = SHParseDisplayName(L"::{8D9E2A64-5B1F-4C77-9E3A-1F4C0B7A2D15}", nullptr, &root_pidl, 0, nullptr);
    if (SUCCEEDED(hr) && root_pidl) {
        lessmsi::NsePidlItem item;
        item.kind = lessmsi::NseItemKind::PackageRoot;
        item.name = lessmsi::wstring_to_utf8(abs_path);
        LPITEMIDLIST pkg_pidl = create_child_pidl(item);
        if (pkg_pidl) {
            PIDLIST_ABSOLUTE full_pidl = ILCombine(root_pidl, pkg_pidl);
            if (full_pidl) {
                SHELLEXECUTEINFOW sei{};
                sei.cbSize = sizeof(sei);
                sei.fMask = SEE_MASK_IDLIST;
                sei.hwnd = hwnd;
                sei.lpVerb = L"open";
                sei.lpIDList = full_pidl;
                sei.nShow = (nCmdShow > 0) ? nCmdShow : SW_SHOWNORMAL;
                ShellExecuteExW(&sei);
                CoTaskMemFree(full_pidl);
            }
            CoTaskMemFree(pkg_pidl);
        }
        CoTaskMemFree(root_pidl);
    }

    if (SUCCEEDED(hr_com)) CoUninitialize();
}

#endif // _WIN32
