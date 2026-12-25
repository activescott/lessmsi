#include <lessmsi/nse_core.hpp>
#include <lessmsi/cab_reader.hpp>
#include <lessmsi/msi_inspector.hpp>
#include <lessmsi/utf_util.hpp>

#include <algorithm>
#include <cstring>
#include <filesystem>
#include <list>
#include <mutex>
#include <set>
#include <unordered_map>

namespace lessmsi {

namespace {

constexpr uint32_t kNsePidlMagic = 0x49534D4Cu; // "LMSI"
constexpr uint8_t  kNsePidlVer   = 1;

void wr16(std::vector<uint8_t>& b, uint16_t v) {
    b.push_back(static_cast<uint8_t>(v & 0xFFu));
    b.push_back(static_cast<uint8_t>((v >> 8) & 0xFFu));
}

void wr32(std::vector<uint8_t>& b, uint32_t v) {
    b.push_back(static_cast<uint8_t>(v & 0xFFu));
    b.push_back(static_cast<uint8_t>((v >> 8) & 0xFFu));
    b.push_back(static_cast<uint8_t>((v >> 16) & 0xFFu));
    b.push_back(static_cast<uint8_t>((v >> 24) & 0xFFu));
}

void wr64(std::vector<uint8_t>& b, uint64_t v) {
    wr32(b, static_cast<uint32_t>(v & 0xFFFFFFFFu));
    wr32(b, static_cast<uint32_t>(v >> 32));
}

uint16_t rd16(const uint8_t* p) {
    return static_cast<uint16_t>(p[0] | (static_cast<uint16_t>(p[1]) << 8));
}

uint32_t rd32(const uint8_t* p) {
    return static_cast<uint32_t>(p[0]) | (static_cast<uint32_t>(p[1]) << 8) |
           (static_cast<uint32_t>(p[2]) << 16) | (static_cast<uint32_t>(p[3]) << 24);
}

uint64_t rd64(const uint8_t* p) {
    return static_cast<uint64_t>(rd32(p)) | (static_cast<uint64_t>(rd32(p + 4)) << 32);
}

std::string normalize_rel(const std::string& p) {
    std::string out;
    out.reserve(p.size());
    bool prev_slash = false;
    for (char c : p) {
        char ch = (c == '\\') ? '/' : c;
        if (ch == '/') {
            if (out.empty() || prev_slash) continue;
            prev_slash = true;
            out.push_back('/');
        } else {
            prev_slash = false;
            out.push_back(ch);
        }
    }
    while (!out.empty() && out.back() == '/') out.pop_back();
    return out;
}

std::string parent_of_rel(const std::string& p) {
    auto pos = p.rfind('/');
    return (pos == std::string::npos) ? "" : p.substr(0, pos);
}

std::string basename_of_rel(const std::string& p) {
    auto pos = p.rfind('/');
    return (pos == std::string::npos) ? p : p.substr(pos + 1);
}

std::string sanitize_stream_filename(const std::string& s) {
    std::string out;
    out.reserve(s.size());
    for (unsigned char c : s) {
        if (c < 0x20u || c == '/' || c == '\\' || c == ':' || c == '*' ||
            c == '?' || c == '"' || c == '<' || c == '>' || c == '|') {
            out.push_back('_');
        } else {
            out.push_back(static_cast<char>(c));
        }
    }
    return out.empty() ? "stream.bin" : out;
}

} // namespace

std::vector<uint8_t> encode_nse_pidl_payload(const NsePidlItem& item) {
    std::u16string wname = utf8_to_utf16(item.name);
    std::u16string wkey  = utf8_to_utf16(item.extra_key);

    std::vector<uint8_t> buf;
    buf.reserve(24 + (wname.size() + wkey.size()) * 2);
    wr32(buf, kNsePidlMagic);
    buf.push_back(kNsePidlVer);
    buf.push_back(static_cast<uint8_t>(item.kind));
    wr16(buf, item.dos_date);
    wr16(buf, item.dos_time);
    wr16(buf, static_cast<uint16_t>(wname.size()));
    wr16(buf, static_cast<uint16_t>(wkey.size()));
    wr16(buf, 0); // reserved alignment padding
    wr64(buf, item.size);
    for (char16_t ch : wname) wr16(buf, static_cast<uint16_t>(ch));
    for (char16_t ch : wkey)  wr16(buf, static_cast<uint16_t>(ch));
    return buf;
}

bool decode_nse_pidl_payload(const uint8_t* payload, size_t payload_len, NsePidlItem& out) {
    if (!payload || payload_len < 24) return false;
    if (rd32(payload) != kNsePidlMagic) return false;
    if (payload[4] != kNsePidlVer) return false;

    uint8_t raw_kind = payload[5];
    if (raw_kind > static_cast<uint8_t>(NseItemKind::VirtualFile)) return false;

    out.kind     = static_cast<NseItemKind>(raw_kind);
    out.dos_date = rd16(payload + 6);
    out.dos_time = rd16(payload + 8);
    uint16_t nlen = rd16(payload + 10);
    uint16_t klen = rd16(payload + 12);
    out.size     = rd64(payload + 16);

    size_t needed = 24 + (static_cast<size_t>(nlen) + static_cast<size_t>(klen)) * 2;
    if (needed > payload_len) return false;

    std::u16string wname(nlen, 0);
    std::u16string wkey(klen, 0);
    const uint8_t* p = payload + 24;
    for (uint16_t i = 0; i < nlen; ++i) {
        wname[i] = static_cast<char16_t>(rd16(p));
        p += 2;
    }
    for (uint16_t i = 0; i < klen; ++i) {
        wkey[i] = static_cast<char16_t>(rd16(p));
        p += 2;
    }
    out.name = utf16_to_utf8(wname);
    out.extra_key = utf16_to_utf8(wkey);
    return true;
}

bool NsePackageView::open(const std::string& package_path, bool msiexec_layout, std::string& error) {
    package_path_ = package_path;
    msiexec_layout_ = msiexec_layout;
    db_ = std::make_unique<MsiDatabase>();
    if (!db_->open(package_path, error)) {
        db_.reset();
        return false;
    }
    std::string ferr;
    if (!MsiExtractor::load_files(*db_, files_, ferr, msiexec_layout_)) {
        // Still allow browsing tables/streams even if Directory table has an error (e.g. cycle)
        files_.clear();
    }
    build_virtual_index();
    return true;
}

void NsePackageView::build_virtual_index() {
    all_entries_.clear();
    all_folders_.clear();
    std::set<std::string> folder_set;

    auto add_ancestors = [&](const std::string& dir) {
        std::string norm = normalize_rel(dir);
        while (!norm.empty()) {
            if (!folder_set.insert(norm).second) break;
            norm = parent_of_rel(norm);
        }
    };

    // 1. Regular MSI File entries
    std::unordered_map<std::string, int> dup_names;
    for (const auto& f : files_) {
        std::string dir = normalize_rel(f.relative_dir);
        add_ancestors(dir);

        std::string rel = dir.empty() ? f.long_name : (dir + "/" + f.long_name);
        std::string ci_key = to_lower_ascii(rel);
        int dup_idx = dup_names[ci_key]++;
        std::string disp_name = f.long_name;
        if (dup_idx > 0) {
            // Disambiguate colliding MSI file paths inside the virtual Explorer folder
            disp_name = f.long_name + " (" + f.file_key + ")";
            rel = dir.empty() ? disp_name : (dir + "/" + disp_name);
        }

        NseEntry e;
        e.kind = NseItemKind::MsiFile;
        e.name = disp_name;
        e.rel_path = rel;
        e.file_key = f.file_key;
        e.component = f.component;
        e.version = f.version;
        e.size = f.file_size > 0 ? static_cast<uint64_t>(f.file_size) : 0;
        all_entries_.push_back(std::move(e));
    }

    // 2. Virtual _Tables/ folder (every MSI table browsable as <Table>.csv)
    auto tnames = db_->table_names();
    if (!tnames.empty()) {
        add_ancestors("_Tables");
        for (const auto& tn : tnames) {
            NseEntry e;
            e.kind = NseItemKind::VirtualFile;
            e.name = tn + ".csv";
            e.rel_path = "_Tables/" + e.name;
            e.file_key = "table:" + tn;
            e.component = "MSI Table";
            all_entries_.push_back(std::move(e));
        }
    }

    // 3. Virtual _Streams/ folder (all non-table OLE streams)
    auto streams = db_->storage().list_user_streams();
    if (!streams.empty()) {
        add_ancestors("_Streams");
        std::unordered_map<std::string, int> sdups;
        for (const auto* st : streams) {
            std::string safe = sanitize_stream_filename(st->decoded_name);
            int idx = sdups[to_lower_ascii(safe)]++;
            if (idx > 0) safe += "_" + std::to_string(idx);
            NseEntry e;
            e.kind = NseItemKind::VirtualFile;
            e.name = safe;
            e.rel_path = "_Streams/" + safe;
            e.file_key = "stream:" + st->decoded_name;
            e.component = "OLE Stream";
            e.size = st->size;
            all_entries_.push_back(std::move(e));
        }
    }

    // 4. Virtual _Registry.reg (if Registry table exists)
    if (db_->table_exists("Registry")) {
        NseEntry e;
        e.kind = NseItemKind::VirtualFile;
        e.name = "_Registry.reg";
        e.rel_path = "_Registry.reg";
        e.file_key = "virtual:registry";
        e.component = "Registry Export";
        all_entries_.push_back(std::move(e));
    }

    // 5. Virtual _Audit.txt (security & CustomAction audit report)
    {
        NseEntry e;
        e.kind = NseItemKind::VirtualFile;
        e.name = "_Audit.txt";
        e.rel_path = "_Audit.txt";
        e.file_key = "virtual:audit";
        e.component = "Security Audit";
        all_entries_.push_back(std::move(e));
    }

    all_folders_.assign(folder_set.begin(), folder_set.end());
}

std::vector<NseEntry> NsePackageView::list_children(const std::string& folder_rel_path) const {
    std::string target = normalize_rel(folder_rel_path);
    std::vector<NseEntry> out;

    // Immediate child folders
    for (const auto& f : all_folders_) {
        if (iequals_ascii(parent_of_rel(f), target)) {
            NseEntry dir_e;
            dir_e.kind = NseItemKind::Folder;
            dir_e.name = basename_of_rel(f);
            dir_e.rel_path = f;
            dir_e.component = "Folder";
            out.push_back(std::move(dir_e));
        }
    }

    // Immediate child files
    for (const auto& e : all_entries_) {
        if (iequals_ascii(parent_of_rel(e.rel_path), target)) {
            out.push_back(e);
        }
    }

    // Sort folders first, then files alphabetically
    std::sort(out.begin(), out.end(), [](const NseEntry& a, const NseEntry& b) {
        bool ad = (a.kind == NseItemKind::Folder);
        bool bd = (b.kind == NseItemKind::Folder);
        if (ad != bd) return ad;
        return to_lower_ascii(a.name) < to_lower_ascii(b.name);
    });
    return out;
}

bool NsePackageView::find_entry(const std::string& rel_path, NseEntry& out) const {
    std::string norm = normalize_rel(rel_path);
    if (norm.empty()) {
        out = NseEntry{};
        out.kind = NseItemKind::PackageRoot;
        out.name = basename_of_rel(normalize_rel(package_path_));
        return true;
    }
    for (const auto& f : all_folders_) {
        if (iequals_ascii(f, norm)) {
            out = NseEntry{};
            out.kind = NseItemKind::Folder;
            out.name = basename_of_rel(f);
            out.rel_path = f;
            out.component = "Folder";
            return true;
        }
    }
    for (const auto& e : all_entries_) {
        if (iequals_ascii(e.rel_path, norm)) {
            out = e;
            return true;
        }
    }
    return false;
}

bool NsePackageView::read_entry_data(const std::string& rel_path,
                                     std::vector<uint8_t>& out,
                                     std::string& error) const {
    out.clear();
    if (!db_) {
        error = "Package is not open.";
        return false;
    }
    NseEntry entry;
    if (!find_entry(rel_path, entry)) {
        error = "Virtual entry not found: " + rel_path;
        return false;
    }
    if (entry.kind == NseItemKind::Folder || entry.kind == NseItemKind::PackageRoot) {
        error = "Cannot read raw bytes of a folder.";
        return false;
    }

    // Virtual generated files
    if (entry.kind == NseItemKind::VirtualFile) {
        if (entry.file_key.rfind("table:", 0) == 0) {
            std::string tname = entry.file_key.substr(6);
            MsiTable tbl;
            if (!db_->read_table(tname, tbl, error)) return false;
            std::string csv = tbl.to_csv();
            out.assign(csv.begin(), csv.end());
            return true;
        }
        if (entry.file_key.rfind("stream:", 0) == 0) {
            std::string sname = entry.file_key.substr(7);
            const CfbfEntry* st = db_->storage().find_root_stream_ci(sname);
            if (!st) {
                error = "OLE stream not found: " + sname;
                return false;
            }
            return db_->storage().read_stream(*st, out, error);
        }
        if (entry.file_key == "virtual:registry") {
            std::string reg = MsiInspector::export_registry_reg(*db_, true);
            out.assign(reg.begin(), reg.end());
            return true;
        }
        if (entry.file_key == "virtual:audit") {
            auto rep = MsiInspector::audit(*db_);
            std::string txt = rep.to_text();
            out.assign(txt.begin(), txt.end());
            return true;
        }
        error = "Unknown virtual file key: " + entry.file_key;
        return false;
    }

    // Regular MSI File: extract just this single File key from embedded/external CABs in memory!
    std::string target_key = entry.file_key;

    // Collect CAB volumes (embedded first, then external alongside MSI)
    std::vector<CabVolumeInput> raw_vols;
    std::set<std::string> seen;

    auto try_add_embedded = [&](const std::string& cname) {
        const CfbfEntry* st = db_->storage().find_root_stream_ci(cname);
        if (!st) return;
        std::string lk = to_lower_ascii(st->decoded_name);
        if (!seen.insert(lk).second) return;
        std::vector<uint8_t> bytes;
        std::string e;
        if (db_->storage().read_stream(*st, bytes, e) && CabArchive::has_folders(bytes.data(), bytes.size())) {
            raw_vols.push_back({st->decoded_name, std::move(bytes)});
        }
    };

    if (db_->table_exists("Media")) {
        MsiTable media;
        std::string merr;
        if (db_->read_table("Media", media, merr)) {
            int col_cab = media.column_index("Cabinet");
            if (col_cab >= 0) {
                for (const auto& row : media.rows) {
                    std::string cab = row[col_cab].as_string();
                    while (!cab.empty() && static_cast<unsigned char>(cab.front()) <= 0x20u) cab.erase(cab.begin());
                    while (!cab.empty() && static_cast<unsigned char>(cab.back()) <= 0x20u) cab.pop_back();
                    if (cab.empty()) continue;
                    if (cab[0] == '#') {
                        try_add_embedded(cab.substr(1));
                    } else {
                        auto msi_dir = fs_path_from_utf8(package_path_).parent_path();
                        std::string full = utf8_from_fs_path(msi_dir / fs_path_from_utf8(cab));
                        std::string lk = to_lower_ascii(cab);
                        if (seen.insert(lk).second && file_exists_long(full)) {
                            std::vector<uint8_t> bytes;
                            std::string rerr;
                            if (read_entire_file_long(full, bytes, rerr) &&
                                CabArchive::has_folders(bytes.data(), bytes.size())) {
                                raw_vols.push_back({cab, std::move(bytes)});
                            }
                        }
                    }
                }
            }
        }
    }

    if (raw_vols.empty()) {
        for (const auto* st : db_->storage().list_all_streams()) {
            if (st->is_table) continue;
            std::vector<uint8_t> bytes;
            std::string e;
            if (db_->storage().read_stream(*st, bytes, e) &&
                CabArchive::has_folders(bytes.data(), bytes.size())) {
                raw_vols.push_back({st->decoded_name, std::move(bytes)});
            }
        }
    }

    // Group multi-volume CABs and extract matching file_key in memory
    std::vector<CabHeaderInfo> hdrs(raw_vols.size());
    for (size_t i = 0; i < raw_vols.size(); ++i) {
        CabArchive::peek_header(raw_vols[i].data.data(), raw_vols[i].data.size(), hdrs[i]);
    }
    std::vector<bool> used(raw_vols.size(), false);
    bool found = false;

    for (size_t i = 0; i < raw_vols.size() && !found; ++i) {
        if (used[i]) continue;
        std::vector<const CabVolumeInput*> chain;
        size_t cur = i;
        while (!used[cur]) {
            used[cur] = true;
            chain.push_back(&raw_vols[cur]);
            int next_idx = -1;
            if (hdrs[cur].flags & 0x0002u) {
                for (size_t j = 0; j < raw_vols.size(); ++j) {
                    if (!used[j] &&
                        ((!hdrs[cur].next_cabinet.empty() && iequals_ascii(raw_vols[j].name, hdrs[cur].next_cabinet)) ||
                         (hdrs[j].set_id == hdrs[cur].set_id && hdrs[j].cab_index == hdrs[cur].cab_index + 1))) {
                        next_idx = static_cast<int>(j);
                        break;
                    }
                }
            }
            if (next_idx < 0) break;
            cur = static_cast<size_t>(next_idx);
        }

        CabArchive arch;
        std::string aerr;
        if (!arch.open_volumes(chain, aerr)) continue;
        std::string xerr;
        arch.extract_files(
            [&](const CabFileEntry& ce) { return iequals_ascii(ce.filename, target_key); },
            [&](const CabFileEntry&, const uint8_t* ptr, size_t len) {
                out.assign(ptr, ptr + len);
                found = true;
                return false; // stop early once found
            },
            xerr, 1);
    }

    if (found) return true;

    // Fallback: loose uncompressed file next to the MSI
    auto msi_dir = fs_path_from_utf8(package_path_).parent_path();
    for (const auto& f : files_) {
        if (iequals_ascii(f.file_key, target_key)) {
            std::vector<std::string> cands;
            if (!f.relative_dir.empty()) {
                cands.push_back(utf8_from_fs_path(msi_dir / fs_path_from_utf8(f.relative_dir) / fs_path_from_utf8(f.long_name)));
            }
            cands.push_back(utf8_from_fs_path(msi_dir / fs_path_from_utf8(f.long_name)));
            for (const auto& cand : cands) {
                if (file_exists_long(cand)) {
                    return read_entire_file_long(cand, out, error);
                }
            }
        }
    }

    error = "File '" + entry.name + "' (key '" + target_key + "') could not be read from package cabinets.";
    return false;
}

bool NsePackageView::extract_subtree(const std::string& rel_path,
                                     const std::string& dest_dir,
                                     std::string& error) const {
    NseEntry e;
    if (!find_entry(rel_path, e)) {
        error = "Entry not found: " + rel_path;
        return false;
    }
    if (e.kind == NseItemKind::MsiFile || e.kind == NseItemKind::VirtualFile) {
        std::vector<uint8_t> data;
        if (!read_entry_data(rel_path, data, error)) return false;
        if (!create_directories_long(dest_dir, error)) return false;
        std::string target = utf8_from_fs_path(fs_path_from_utf8(dest_dir) / fs_path_from_utf8(e.name));
        return write_file_long(target, data.data(), data.size(), e.dos_date, e.dos_time, 0, error);
    }
    // Folder or PackageRoot: recursively extract children
    std::string sub_dest = (e.kind == NseItemKind::PackageRoot)
                               ? dest_dir
                               : utf8_from_fs_path(fs_path_from_utf8(dest_dir) / fs_path_from_utf8(e.name));
    if (!create_directories_long(sub_dest, error)) return false;
    for (const auto& child : list_children(e.rel_path)) {
        if (!extract_subtree(child.rel_path, sub_dest, error)) return false;
    }
    return true;
}

namespace {

struct CacheEntry {
    std::string key;
    uintmax_t file_size = 0;
    std::filesystem::file_time_type mtime{};
    std::shared_ptr<NsePackageView> view;
};

std::mutex g_cache_mtx;
std::list<CacheEntry> g_cache;
constexpr size_t kMaxCachedPackages = 6;

} // namespace

std::shared_ptr<NsePackageView> get_cached_nse_package(const std::string& package_path,
                                                       bool msiexec_layout,
                                                       std::string& error) {
    std::error_code ec;
    auto p = fs_path_from_utf8(package_path);
    auto fsize = std::filesystem::file_size(p, ec);
    auto mtime = std::filesystem::last_write_time(p, ec);
    std::string key = to_lower_ascii(package_path) + (msiexec_layout ? "|m" : "|d");

    {
        std::lock_guard<std::mutex> lk(g_cache_mtx);
        for (auto it = g_cache.begin(); it != g_cache.end(); ++it) {
            if (it->key == key && it->file_size == fsize && it->mtime == mtime) {
                auto view = it->view;
                g_cache.splice(g_cache.begin(), g_cache, it);
                return view;
            }
        }
    }

    auto view = std::make_shared<NsePackageView>();
    if (!view->open(package_path, msiexec_layout, error)) {
        return nullptr;
    }

    std::lock_guard<std::mutex> lk(g_cache_mtx);
    g_cache.remove_if([&](const CacheEntry& ce) { return ce.key == key; });
    g_cache.push_front({key, fsize, mtime, view});
    while (g_cache.size() > kMaxCachedPackages) g_cache.pop_back();
    return view;
}

void clear_nse_package_cache() {
    std::lock_guard<std::mutex> lk(g_cache_mtx);
    g_cache.clear();
}

} // namespace lessmsi
