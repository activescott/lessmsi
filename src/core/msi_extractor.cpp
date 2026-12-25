#include <lessmsi/msi_extractor.hpp>
#include <lessmsi/cab_reader.hpp>
#include <lessmsi/utf_util.hpp>

#include <algorithm>
#include <cctype>
#include <filesystem>
#include <map>
#include <regex>
#include <set>
#include <unordered_map>

namespace lessmsi {

namespace {

bool glob_match_ci(const std::string& pattern, const std::string& text) {
    size_t p = 0, t = 0, star = std::string::npos, match = 0;
    while (t < text.size()) {
        if (p < pattern.size() && (pattern[p] == '?' ||
            std::tolower(static_cast<unsigned char>(pattern[p])) ==
            std::tolower(static_cast<unsigned char>(text[t])))) {
            ++p;
            ++t;
        } else if (p < pattern.size() && pattern[p] == '*') {
            star = p++;
            match = t;
        } else if (star != std::string::npos) {
            p = star + 1;
            t = ++match;
        } else {
            return false;
        }
    }
    while (p < pattern.size() && pattern[p] == '*') ++p;
    return p == pattern.size();
}

std::string normalize_slashes(const std::string& s) {
    std::string out = s;
    for (char& c : out) {
        if (c == '\\') c = '/';
    }
    while (!out.empty() && out.front() == '/') out.erase(out.begin());
    return out;
}

std::string join_path_utf8(const std::string& a, const std::string& b) {
    if (a.empty()) return b;
    if (b.empty()) return a;
    char sep =
#ifdef _WIN32
        '\\';
#else
        '/';
#endif
    std::string res = a;
    while (!res.empty() && (res.back() == '/' || res.back() == '\\')) res.pop_back();
    std::string rhs = b;
    while (!rhs.empty() && (rhs.front() == '/' || rhs.front() == '\\')) rhs.erase(rhs.begin());
    for (char& c : rhs) {
        if (c == '/' || c == '\\') c = sep;
    }
    if (res.empty()) return rhs;
    if (rhs.empty()) return res;
    res.push_back(sep);
    res += rhs;
    return res;
}

std::string parent_dir_utf8(const std::string& path) {
    auto p = fs_path_from_utf8(path).parent_path();
    return utf8_from_fs_path(p);
}

bool is_invalid_filename_char(unsigned char c) {
    if (c < 0x20u || c == 0x7Fu) return true;
    switch (c) {
        case '<': case '>': case ':': case '"':
        case '/': case '\\': case '|': case '?': case '*':
            return true;
        default:
            return false;
    }
}

} // namespace

void MsiExtractor::split_msi_filename(const std::string& raw, std::string& short_out, std::string& long_out) {
    // Bounds-safe split fixing #301
    size_t bar = raw.find('|');
    if (bar == std::string::npos) {
        short_out = raw;
        long_out = raw;
    } else {
        short_out = raw.substr(0, bar);
        long_out = (bar + 1 < raw.size()) ? raw.substr(bar + 1) : short_out;
        if (long_out.empty()) long_out = short_out;
    }
}

bool MsiExtractor::validate_path_component(const std::string& comp, std::string& error) {
    if (comp.empty() || comp == ".") return true;
    // Security hardening (#318, #323): refuse path traversal, absolute prefixes, drive letters, control chars
    if (comp == "..") {
        error = "Refused unsafe path segment '..' in MSI.";
        return false;
    }
    if (comp.find('/') != std::string::npos || comp.find('\\') != std::string::npos) {
        error = "Refused path separator in MSI name '" + escape_control_chars(comp) + "'.";
        return false;
    }
    if (comp.size() >= 2 && comp[1] == ':' && std::isalpha(static_cast<unsigned char>(comp[0]))) {
        error = "Refused drive-letter prefix in MSI name '" + escape_control_chars(comp) + "'.";
        return false;
    }
    for (unsigned char c : comp) {
        if (c < 0x20u || c == 0x7Fu) {
            error = "Refused control character in MSI name '" + escape_control_chars(comp) + "'.";
            return false;
        }
    }
    return true;
}

std::string MsiExtractor::sanitize_binary_stream_name(const std::string& name) {
    std::string out = name;
    for (char& c : out) {
        if (is_invalid_filename_char(static_cast<unsigned char>(c))) {
            c = '_';
        }
    }
    if (out.empty() || out == "." || out == "..") out = "stream.bin";
    return out;
}

bool MsiExtractor::load_directories(const MsiDatabase& db,
                                    std::vector<MsiDirectoryEntry>& dirs,
                                    std::string& error) {
    dirs.clear();
    if (!db.table_exists("Directory")) {
        return true;
    }

    MsiTable table;
    if (!db.read_table("Directory", table, error)) {
        return false;
    }
    int col_dir = table.column_index("Directory");
    int col_parent = table.column_index("Directory_Parent");
    int col_default = table.column_index("DefaultDir");
    if (col_dir < 0 || col_default < 0) {
        error = "Directory table missing required columns.";
        return false;
    }

    std::unordered_map<std::string, int> by_id;
    for (const auto& row : table.rows) {
        MsiDirectoryEntry d;
        d.id = row[col_dir].as_string();
        d.parent_id = (col_parent >= 0) ? row[col_parent].as_string() : "";
        d.default_dir = row[col_default].as_string();

        if (!d.default_dir.empty()) {
            // DefaultDir format: [targetShort|targetLong][:sourceShort|sourceLong]
            // Match exact LessMSI parsing order (split '|' first, then ':')
            std::string sh, lg;
            split_msi_filename(d.default_dir, sh, lg);
            size_t colon_s = sh.find(':');
            d.short_name = (colon_s != std::string::npos) ? sh.substr(0, colon_s) : sh;

            size_t colon_l = lg.find(':');
            if (colon_l != std::string::npos) {
                d.target_name = lg.substr(0, colon_l);
                d.source_name = lg.substr(colon_l + 1);
            } else {
                d.target_name = lg;
                d.source_name = lg;
            }
            // Also handle targetShort:sourceShort|sourceLong edge case where '|' was after ':'
            if (d.target_name.empty()) d.target_name = d.short_name;
        }
        if (by_id.find(d.id) == by_id.end()) {
            by_id[d.id] = static_cast<int>(dirs.size());
            dirs.push_back(std::move(d));
        }
    }

    // Synthesize any parent directory IDs referenced by rows but missing from Directory table (PR #88)
    size_t orig_count = dirs.size();
    for (size_t i = 0; i < orig_count; ++i) {
        std::string pid = dirs[i].parent_id;
        if (!pid.empty() && by_id.find(pid) == by_id.end()) {
            MsiDirectoryEntry synth;
            synth.id = pid;
            synth.parent_id = "";
            synth.target_name = pid;
            synth.source_name = pid;
            by_id[pid] = static_cast<int>(dirs.size());
            dirs.push_back(std::move(synth));
        }
    }

    // Wire parent indices
    for (size_t i = 0; i < dirs.size(); ++i) {
        auto& d = dirs[i];
        if (d.parent_id.empty() || d.parent_id == d.id) {
            d.parent_index = -1;
        } else {
            auto it = by_id.find(d.parent_id);
            d.parent_index = (it != by_id.end()) ? it->second : -1;
        }
    }

    // Validate all directories for parent cycles right away (#321, #330)
    for (size_t i = 0; i < dirs.size(); ++i) {
        std::string tmp;
        if (!resolve_directory_path(dirs, static_cast<int>(i), tmp, error)) {
            return false;
        }
    }

    return true;
}

bool MsiExtractor::resolve_directory_path(const std::vector<MsiDirectoryEntry>& dirs,
                                          int dir_index,
                                          std::string& rel_path_out,
                                          std::string& error) {
    rel_path_out.clear();
    if (dir_index < 0 || static_cast<size_t>(dir_index) >= dirs.size()) {
        return true;
    }

    std::vector<std::string> segments;
    std::vector<bool> visited(dirs.size(), false);
    int cur = dir_index;

    while (cur >= 0) {
        if (visited[static_cast<size_t>(cur)]) {
            error = "Directory '" + escape_control_chars(dirs[static_cast<size_t>(cur)].id) +
                    "' is its own ancestor (cycle detected in Directory table).";
            return false;
        }
        visited[static_cast<size_t>(cur)] = true;
        const auto& d = dirs[static_cast<size_t>(cur)];
        if (!d.target_name.empty() && d.target_name != ".") {
            if (!validate_path_component(d.target_name, error)) {
                return false;
            }
            segments.push_back(d.target_name);
        }
        cur = d.parent_index;
    }

    std::reverse(segments.begin(), segments.end());
    for (size_t i = 0; i < segments.size(); ++i) {
        if (i > 0) rel_path_out.push_back('/');
        rel_path_out += segments[i];
    }
    return true;
}

bool MsiExtractor::load_files(const MsiDatabase& db,
                              std::vector<MsiFileEntry>& files_out,
                              std::string& error) {
    files_out.clear();
    if (!db.table_exists("File")) {
        return true;
    }

    std::vector<MsiDirectoryEntry> dirs;
    if (!load_directories(db, dirs, error)) {
        return false;
    }
    std::unordered_map<std::string, int> dir_map;
    for (size_t i = 0; i < dirs.size(); ++i) {
        dir_map[dirs[i].id] = static_cast<int>(i);
    }

    // Component -> Directory_ map
    std::unordered_map<std::string, std::string> comp_dir;
    if (db.table_exists("Component")) {
        MsiTable comp_tbl;
        if (!db.read_table("Component", comp_tbl, error)) return false;
        int c_comp = comp_tbl.column_index("Component");
        int c_dir = comp_tbl.column_index("Directory_");
        if (c_comp >= 0 && c_dir >= 0) {
            for (const auto& row : comp_tbl.rows) {
                comp_dir[row[c_comp].as_string()] = row[c_dir].as_string();
            }
        }
    }

    MsiTable file_tbl;
    if (!db.read_table("File", file_tbl, error)) return false;

    int c_file = file_tbl.column_index("File");
    int c_comp = file_tbl.column_index("Component_");
    int c_name = file_tbl.column_index("FileName");
    int c_size = file_tbl.column_index("FileSize");
    int c_ver  = file_tbl.column_index("Version");
    int c_attr = file_tbl.column_index("Attributes");
    int c_seq  = file_tbl.column_index("Sequence");

    if (c_file < 0 || c_name < 0) {
        error = "File table missing required File/FileName columns.";
        return false;
    }

    files_out.reserve(file_tbl.rows.size());
    for (const auto& row : file_tbl.rows) {
        MsiFileEntry fe;
        fe.file_key = row[c_file].as_string();
        fe.component = (c_comp >= 0) ? row[c_comp].as_string() : "";
        split_msi_filename(row[c_name].as_string(), fe.short_name, fe.long_name);
        fe.file_size = (c_size >= 0) ? row[c_size].as_int() : 0;
        fe.version = (c_ver >= 0) ? row[c_ver].as_string() : "";
        fe.attributes = (c_attr >= 0) ? row[c_attr].as_int() : 0;
        fe.sequence = (c_seq >= 0) ? row[c_seq].as_int() : 0;

        if (!validate_path_component(fe.long_name, error)) {
            return false;
        }

        auto cit = comp_dir.find(fe.component);
        if (cit != comp_dir.end()) {
            auto dit = dir_map.find(cit->second);
            if (dit != dir_map.end()) {
                if (!resolve_directory_path(dirs, dit->second, fe.relative_dir, error)) {
                    return false;
                }
            }
        }
        files_out.push_back(std::move(fe));
    }
    return true;
}

bool MsiExtractor::matches_filter(const MsiFileEntry& file, const std::string& pattern, bool use_regex) {
    if (pattern.empty()) return true;

    std::string full_rel = file.relative_dir.empty()
                               ? file.long_name
                               : (file.relative_dir + "/" + file.long_name);
    std::string norm_rel = normalize_slashes(full_rel);

    bool pat_is_regex = use_regex;
    std::string rx_pat = pattern;
    if (rx_pat.size() > 3 && rx_pat.compare(0, 3, "re:") == 0) {
        pat_is_regex = true;
        rx_pat = rx_pat.substr(3);
    }

    if (pat_is_regex) {
        try {
            std::regex rx(rx_pat, std::regex::ECMAScript | std::regex::icase);
            return std::regex_search(file.long_name, rx) || std::regex_search(norm_rel, rx);
        } catch (...) {
            return false;
        }
    }

    std::string norm_pat = normalize_slashes(pattern);

    bool has_wildcard = (norm_pat.find('*') != std::string::npos || norm_pat.find('?') != std::string::npos);
    bool has_slash = (norm_pat.find('/') != std::string::npos);

    if (has_wildcard) {
        if (has_slash) {
            return glob_match_ci(norm_pat, norm_rel);
        }
        return glob_match_ci(norm_pat, file.long_name) || glob_match_ci(norm_pat, file.file_key);
    }

    if (has_slash) {
        // Match full relative path or suffix path (#130)
        return iequals_ascii(norm_rel, norm_pat) || ends_with_ci(norm_rel, "/" + norm_pat);
    }

    return iequals_ascii(file.long_name, norm_pat) ||
           iequals_ascii(file.short_name, norm_pat) ||
           iequals_ascii(file.file_key, norm_pat);
}

ExtractionResult MsiExtractor::extract(const MsiDatabase& db,
                                       const std::string& output_dir,
                                       const ExtractionOptions& options) {
    ExtractionResult result;
    bool ignore_all_errors = options.continue_on_error;

    auto report_progress = [&](ExtractionActivity act, const std::string& fname, int done, int total) {
        if (options.progress_cb) {
            ExtractionProgressInfo info;
            info.activity = act;
            info.current_file = fname;
            // Clamp to prevent GUI ProgressBar out-of-range crash (#209, #119)
            info.total_files = std::max(total, done);
            info.files_extracted = std::min(done, info.total_files);
            options.progress_cb(info);
        }
    };

    auto handle_file_error = [&](const std::string& fname, const std::string& msg) -> bool {
        result.errors.push_back(fname + ": " + msg);
        if (ignore_all_errors) return true;
        if (options.error_cb) {
            ErrorAction act = options.error_cb(fname, msg);
            if (act == ErrorAction::IgnoreAll) {
                ignore_all_errors = true;
                return true;
            }
            if (act == ErrorAction::Continue) return true;
        }
        result.fatal_error = msg;
        return false;
    };

    std::string err;
    if (!create_directories_long(output_dir, err)) {
        result.fatal_error = err;
        report_progress(ExtractionActivity::Complete, "", 0, 0);
        return result;
    }

    // 1. Load file table and validate directory graph (catches cycles #321/#330 immediately!)
    std::vector<MsiFileEntry> all_files;
    if (!load_files(db, all_files, err)) {
        result.fatal_error = err;
        report_progress(ExtractionActivity::Complete, "", 0, 0);
        return result;
    }

    // Filter files if requested
    bool extract_all = options.file_filters.empty();
    std::vector<MsiFileEntry> selected_files;
    if (extract_all) {
        selected_files = all_files;
    } else {
        for (const auto& f : all_files) {
            for (const auto& pat : options.file_filters) {
                if (matches_filter(f, pat, options.filters_are_regex)) {
                    selected_files.push_back(f);
                    break;
                }
            }
        }
    }

    report_progress(ExtractionActivity::Initializing, "", 0, static_cast<int>(selected_files.size()));

    // Build lookup maps: exact File.File key (case-sensitive per issue #28) + lowercase fallback (#195/#194)
    std::unordered_map<std::string, const MsiFileEntry*> exact_map;
    std::unordered_map<std::string, const MsiFileEntry*> ci_map;
    for (const auto& f : selected_files) {
        exact_map.emplace(f.file_key, &f);
        ci_map.emplace(to_lower_ascii(f.file_key), &f);
    }

    auto find_msi_entry = [&](const std::string& cab_filename) -> const MsiFileEntry* {
        auto it = exact_map.find(cab_filename);
        if (it != exact_map.end()) return it->second;
        auto it2 = ci_map.find(to_lower_ascii(cab_filename));
        if (it2 != ci_map.end()) return it2->second;
        return nullptr;
    };

    // 2. Discover CAB volumes (Media table -> embedded streams or external files; fallback to _Streams for .msm/.msp)
    std::vector<CabVolumeInput> raw_volumes;
    std::set<std::string> seen_cab_names_ci;
    bool has_empty_media_cab = false;

    auto add_embedded_stream_cab = [&](const std::string& stream_name) -> bool {
        std::string key = to_lower_ascii(stream_name);
        if (seen_cab_names_ci.count(key)) return true;
        std::vector<uint8_t> bytes;
        std::string serr;
        if (!db.read_raw_stream(stream_name, bytes, serr)) {
            return false;
        }
        if (CabArchive::has_folders(bytes.data(), bytes.size())) {
            seen_cab_names_ci.insert(key);
            raw_volumes.push_back({stream_name, std::move(bytes)});
        }
        return true;
    };

    if (db.table_exists("Media")) {
        MsiTable media_tbl;
        if (db.read_table("Media", media_tbl, err)) {
            int col_cab = media_tbl.column_index("Cabinet");
            if (col_cab >= 0) {
                for (const auto& row : media_tbl.rows) {
                    std::string cab_name = row[col_cab].as_string();
                    if (cab_name.empty()) {
                        has_empty_media_cab = true;
                        continue;
                    }
                    if (cab_name[0] == '#') {
                        std::string sname = cab_name.substr(1);
                        if (!add_embedded_stream_cab(sname)) {
                            // Fallback: scan all OLE streams for MSCF magic (issue #78 WiX installers)
                            for (const auto* strm : db.storage().list_user_streams()) {
                                std::vector<uint8_t> sb;
                                std::string se;
                                if (db.storage().read_stream(*strm, sb, se) &&
                                    CabArchive::has_folders(sb.data(), sb.size())) {
                                    std::string k = to_lower_ascii(strm->decoded_name);
                                    if (!seen_cab_names_ci.count(k)) {
                                        seen_cab_names_ci.insert(k);
                                        raw_volumes.push_back({strm->decoded_name, std::move(sb)});
                                    }
                                }
                            }
                        }
                    } else {
                        // External CAB file alongside the MSI (read directly in-place: fixes #122, #303, #324!)
                        std::string key = to_lower_ascii(cab_name);
                        if (seen_cab_names_ci.count(key)) continue;
                        std::string msi_dir = parent_dir_utf8(db.path());
                        std::string ext_cab = join_path_utf8(msi_dir, cab_name);
                        if (!file_exists_long(ext_cab)) {
                            std::string msg = "External cabinet file '" + cab_name +
                                              "' was not found in '" + msi_dir + "'.";
                            if (options.ignore_missing_cabs) {
                                result.warnings.push_back(msg + " (ignored via --ignore-missing-cabs)");
                                continue;
                            } else {
                                result.fatal_error = msg;
                                report_progress(ExtractionActivity::Complete, "", 0, 0);
                                return result;
                            }
                        }
                        std::vector<uint8_t> bytes;
                        std::string rerr;
                        if (!read_entire_file_long(ext_cab, bytes, rerr)) {
                            if (options.ignore_missing_cabs) {
                                result.warnings.push_back(rerr);
                                continue;
                            }
                            result.fatal_error = rerr;
                            report_progress(ExtractionActivity::Complete, "", 0, 0);
                            return result;
                        }
                        if (CabArchive::has_folders(bytes.data(), bytes.size())) {
                            seen_cab_names_ci.insert(key);
                            raw_volumes.push_back({cab_name, std::move(bytes)});
                        }
                    }
                }
            }
        }
    }

    // Merge Module (.msm) & Patch (.msp) fallback: scan OLE streams for MergeModule.CABinet / *.cab / MSCF magic (#216)
    if (raw_volumes.empty()) {
        for (const auto* strm : db.storage().list_all_streams()) {
            if (strm->is_table) continue;
            bool likely_cab = iequals_ascii(strm->decoded_name, "MergeModule.CABinet") ||
                              ends_with_ci(strm->decoded_name, ".cab");
            std::vector<uint8_t> sb;
            std::string se;
            if (!db.storage().read_stream(*strm, sb, se)) continue;
            if ((likely_cab || (sb.size() >= 36 && sb[0] == 'M' && sb[1] == 'S' && sb[2] == 'C' && sb[3] == 'F')) &&
                CabArchive::has_folders(sb.data(), sb.size())) {
                std::string k = to_lower_ascii(strm->decoded_name) + "#" + std::to_string(strm->id);
                if (!seen_cab_names_ci.count(k)) {
                    seen_cab_names_ci.insert(k);
                    raw_volumes.push_back({strm->decoded_name, std::move(sb)});
                }
            }
        }
    }

    // 3. Group multi-volume CAB chains (PrevCabinet / NextCabinet) so spanning files extract intact (#187, VBRuntime)
    std::vector<CabHeaderInfo> headers(raw_volumes.size());
    for (size_t i = 0; i < raw_volumes.size(); ++i) {
        CabArchive::peek_header(raw_volumes[i].data.data(), raw_volumes[i].data.size(), headers[i]);
    }

    auto find_vol_by_name = [&](const std::string& name) -> int {
        for (size_t i = 0; i < raw_volumes.size(); ++i) {
            if (iequals_ascii(raw_volumes[i].name, name)) return static_cast<int>(i);
        }
        return -1;
    };

    auto find_prev_vol = [&](size_t idx) -> int {
        if (!(headers[idx].flags & 0x0001u)) return -1;
        if (!headers[idx].prev_cabinet.empty()) {
            int p = find_vol_by_name(headers[idx].prev_cabinet);
            if (p >= 0) return p;
        }
        // Fallback: match by CAB set_id and cab_index - 1 (handles renamed embedded streams like VBRuntime.msi!)
        if (headers[idx].cab_index > 0) {
            for (size_t i = 0; i < raw_volumes.size(); ++i) {
                if (i != idx && headers[i].set_id == headers[idx].set_id &&
                    headers[i].cab_index + 1 == headers[idx].cab_index) {
                    return static_cast<int>(i);
                }
            }
        }
        return -1;
    };

    auto find_next_vol = [&](size_t idx) -> int {
        if (!(headers[idx].flags & 0x0002u)) return -1;
        if (!headers[idx].next_cabinet.empty()) {
            int n = find_vol_by_name(headers[idx].next_cabinet);
            if (n >= 0) return n;
        }
        // Fallback: match by CAB set_id and cab_index + 1
        for (size_t i = 0; i < raw_volumes.size(); ++i) {
            if (i != idx && headers[i].set_id == headers[idx].set_id &&
                headers[i].cab_index == headers[idx].cab_index + 1) {
                return static_cast<int>(i);
            }
        }
        return -1;
    };

    std::vector<bool> used_vol(raw_volumes.size(), false);
    std::vector<CabArchive> archives;
    for (size_t i = 0; i < raw_volumes.size(); ++i) {
        if (used_vol[i]) continue;
        // Walk backwards to the start of a multi-volume chain if possible
        size_t head = i;
        while (true) {
            int p = find_prev_vol(head);
            if (p < 0 || used_vol[static_cast<size_t>(p)]) break;
            head = static_cast<size_t>(p);
        }
        std::vector<const CabVolumeInput*> chain;
        size_t cur = head;
        while (!used_vol[cur]) {
            used_vol[cur] = true;
            chain.push_back(&raw_volumes[cur]);
            int nxt = find_next_vol(cur);
            if (nxt >= 0 && !used_vol[static_cast<size_t>(nxt)]) {
                cur = static_cast<size_t>(nxt);
                continue;
            }
            break;
        }
        CabArchive arch;
        std::string aerr;
        if (arch.open_volumes(chain, aerr)) {
            archives.push_back(std::move(arch));
        } else {
            result.warnings.push_back("Skipping unreadable cabinet '" + chain[0]->name + "': " + aerr);
        }
    }

    // 4. Compute accurate total count across matched CAB files (#119, #209)
    int matched_total = 0;
    for (const auto& arch : archives) {
        for (const auto& fe : arch.files()) {
            if (find_msi_entry(fe.filename) != nullptr) {
                ++matched_total;
            }
        }
    }
    // For .msp patches that have no File table, extract all files from embedded patch CABs directly!
    bool patch_raw_cab_mode = (all_files.empty() && !archives.empty() &&
                               (db.table_exists("MsiPatchMetadata") || db.table_exists("MsiPatchSequence")));
    if (patch_raw_cab_mode) {
        matched_total = 0;
        for (const auto& arch : archives) {
            matched_total += static_cast<int>(arch.files().size());
        }
    }
    result.total_expected = matched_total;

    // Track destination paths & flat rename counts
    std::unordered_map<std::string, int> flat_counts;
    std::set<std::string> extracted_file_keys;

    auto compute_dest_path = [&](const std::string& rel_dir, const std::string& filename) -> std::string {
        if (options.mode == ExtractionMode::OverwriteFlat || options.mode == ExtractionMode::RenameFlat) {
            std::string target_name = filename;
            if (options.mode == ExtractionMode::RenameFlat) {
                std::string k = to_lower_ascii(filename);
                int cnt = flat_counts[k]++;
                if (cnt > 0) {
                    auto dot = filename.rfind('.');
                    if (dot != std::string::npos) {
                        target_name = filename.substr(0, dot) + "_" + std::to_string(cnt) + filename.substr(dot);
                    } else {
                        target_name = filename + "_" + std::to_string(cnt);
                    }
                }
            }
            return join_path_utf8(output_dir, target_name);
        }

        std::string dir_full = rel_dir.empty() ? output_dir : join_path_utf8(output_dir, rel_dir);
        std::string dest = join_path_utf8(dir_full, filename);
        if (options.mode == ExtractionMode::PreserveDirectories && file_exists_long(dest)) {
            int dup = 0;
            std::string cand;
            do {
                cand = dest + ".duplicate" + std::to_string(++dup);
            } while (file_exists_long(cand));
            dest = cand;
        }
        return dest;
    };

    // 5. Extract matched files from CAB archives
    for (const auto& arch : archives) {
        std::string cerr;
        bool ok = arch.extract_files(
            [&](const CabFileEntry& ce) -> bool {
                if (patch_raw_cab_mode) return true;
                return find_msi_entry(ce.filename) != nullptr;
            },
            [&](const CabFileEntry& ce, const uint8_t* data, size_t size) -> bool {
                std::string rel_dir;
                std::string out_name;
                if (patch_raw_cab_mode) {
                    out_name = sanitize_binary_stream_name(ce.filename);
                } else {
                    const MsiFileEntry* entry = find_msi_entry(ce.filename);
                    if (!entry) return true;
                    rel_dir = entry->relative_dir;
                    out_name = entry->long_name;
                    extracted_file_keys.insert(entry->file_key);
                }

                report_progress(ExtractionActivity::ExtractingFile, out_name,
                                result.files_extracted, result.total_expected);

                std::string dest = compute_dest_path(rel_dir, out_name);
                std::string dir_to_make = parent_dir_utf8(dest);
                std::string werr;
                if (!create_directories_long(dir_to_make, werr)) {
                    return handle_file_error(out_name, werr);
                }
                if (!write_file_long(dest, data, size, ce.dos_date, ce.dos_time, ce.attribs, werr)) {
                    return handle_file_error(out_name, werr);
                }
                result.files_extracted++;
                return true;
            },
            cerr);

        if (!ok) {
            if (!result.fatal_error.empty()) {
                report_progress(ExtractionActivity::Complete, "", result.files_extracted, result.total_expected);
                return result;
            }
            if (!handle_file_error("cabinet", cerr)) {
                report_progress(ExtractionActivity::Complete, "", result.files_extracted, result.total_expected);
                return result;
            }
        }
    }

    // 6. Uncompressed / loose-file MSI support (#195, #194):
    // Some MSIs (e.g., MIDI-OX / administrative installs) store loose uncompressed files next to the MSI!
    if ((has_empty_media_cab || archives.empty()) && !selected_files.empty() && !db.path().empty()) {
        std::string msi_dir = parent_dir_utf8(db.path());
        for (const auto& f : selected_files) {
            if (extracted_file_keys.count(f.file_key)) continue;
            // Try candidate loose paths relative to MSI directory
            std::vector<std::string> candidates;
            if (!f.relative_dir.empty()) {
                candidates.push_back(join_path_utf8(join_path_utf8(msi_dir, f.relative_dir), f.long_name));
                // Strip leading SourceDir/ if present
                std::string stripped = f.relative_dir;
                if (stripped.rfind("SourceDir/", 0) == 0) {
                    stripped = stripped.substr(10);
                    candidates.push_back(join_path_utf8(join_path_utf8(msi_dir, stripped), f.long_name));
                }
            }
            candidates.push_back(join_path_utf8(msi_dir, f.long_name));
            candidates.push_back(join_path_utf8(msi_dir, f.short_name));

            for (const auto& cand : candidates) {
                if (file_exists_long(cand)) {
                    std::vector<uint8_t> bytes;
                    std::string rerr;
                    if (read_entire_file_long(cand, bytes, rerr)) {
                        report_progress(ExtractionActivity::ExtractingFile, f.long_name,
                                        result.files_extracted, std::max(result.total_expected, result.files_extracted + 1));
                        std::string dest = compute_dest_path(f.relative_dir, f.long_name);
                        std::string werr;
                        if (create_directories_long(parent_dir_utf8(dest), werr) &&
                            write_file_long(dest, bytes.data(), bytes.size(), 0, 0, 0, werr)) {
                            result.files_extracted++;
                            extracted_file_keys.insert(f.file_key);
                        } else if (!handle_file_error(f.long_name, werr)) {
                            report_progress(ExtractionActivity::Complete, "", result.files_extracted, result.total_expected);
                            return result;
                        }
                    }
                    break;
                }
            }
        }
    }

    // 7. Stub / Wrapper MSI fallback to Binary table (#314 Firefox, #300 Thunderbird, #138 Edge, #106 PlayStationNow)
    if (extract_all && result.files_extracted == 0 && db.table_exists("Binary")) {
        MsiTable bin_tbl;
        std::string berr;
        if (db.read_table("Binary", bin_tbl, berr)) {
            int col_name = bin_tbl.column_index("Name");
            if (col_name >= 0 && !bin_tbl.rows.empty()) {
                result.used_binary_fallback = true;
                int total_bins = static_cast<int>(bin_tbl.rows.size());
                result.total_expected = total_bins;
                std::string bin_dir = join_path_utf8(output_dir, "_Binary");
                for (const auto& row : bin_tbl.rows) {
                    std::string sname = row[col_name].as_string();
                    if (sname.empty()) continue;
                    std::vector<uint8_t> sdata;
                    std::string serr;
                    if (!db.read_table_stream("Binary", sname, sdata, serr)) continue;

                    std::string safe_name = sanitize_binary_stream_name(sname);
                    report_progress(ExtractionActivity::ExtractingFile, safe_name,
                                    result.files_extracted, total_bins);
                    std::string dest = (options.mode == ExtractionMode::OverwriteFlat ||
                                        options.mode == ExtractionMode::RenameFlat)
                                           ? compute_dest_path("", safe_name)
                                           : join_path_utf8(bin_dir, safe_name);
                    std::string werr;
                    if (!create_directories_long(parent_dir_utf8(dest), werr) ||
                        !write_file_long(dest, sdata.data(), sdata.size(), 0, 0, 0, werr)) {
                        if (!handle_file_error(safe_name, werr)) {
                            report_progress(ExtractionActivity::Complete, "", result.files_extracted, total_bins);
                            return result;
                        }
                        continue;
                    }
                    result.files_extracted++;
                }
            }
        }
    }

    result.success = result.fatal_error.empty();
    report_progress(ExtractionActivity::Complete, "", result.files_extracted,
                    std::max(result.total_expected, result.files_extracted));
    return result;
}

ExtractionResult MsiExtractor::extract_file(const std::string& msi_path,
                                            const std::string& output_dir,
                                            const ExtractionOptions& options) {
    MsiDatabase db;
    std::string err;
    if (!db.open(msi_path, err)) {
        ExtractionResult res;
        res.fatal_error = err;
        return res;
    }
    return extract(db, output_dir, options);
}

} // namespace lessmsi
