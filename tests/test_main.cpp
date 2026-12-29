#include <lessmsi/cab_reader.hpp>
#include <lessmsi/cfbf.hpp>
#include <lessmsi/hash_json.hpp>
#include <lessmsi/lessmsi_c.h>
#include <lessmsi/msi_db.hpp>
#include <lessmsi/msi_editor.hpp>
#include <lessmsi/msi_extractor.hpp>
#include <lessmsi/msi_inspector.hpp>
#include <lessmsi/msi_installer.hpp>
#include <lessmsi/nse_core.hpp>
#include <lessmsi/utf_util.hpp>
#include <lessmsi/version.hpp>

#include <algorithm>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <map>
#include <sstream>
#include <string>
#include <vector>

namespace fs = std::filesystem;

namespace {

int g_passed = 0;
int g_failed = 0;

void check(bool cond, const std::string& label, const std::string& detail = "") {
    if (cond) {
        ++g_passed;
        std::cout << "[PASS] " << label << "\n";
    } else {
        ++g_failed;
        std::cerr << "[FAIL] " << label;
        if (!detail.empty()) std::cerr << " — " << detail;
        std::cerr << "\n";
    }
}

std::string normalize_rel(const std::string& p) {
    std::string out = p;
    for (char& c : out) {
        if (c == '\\') c = '/';
    }
    while (!out.empty() && out.front() == '/') out.erase(out.begin());
    return out;
}

// Parse LessMSI ExpectedOutput CSV: Path,Size,CreationTime,LastWriteTime,Attributes
std::map<std::string, uint64_t> parse_expected_csv(const fs::path& csv_path) {
    std::map<std::string, uint64_t> entries;
    std::ifstream f(csv_path);
    std::string line;
    bool first = true;
    while (std::getline(f, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (first) { first = false; continue; }
        if (line.empty()) continue;

        // Handle quoted path if comma exists inside path
        std::string path_col;
        size_t pos = 0;
        if (line[0] == '"') {
            size_t endq = line.find('"', 1);
            if (endq == std::string::npos) continue;
            path_col = line.substr(1, endq - 1);
            pos = line.find(',', endq);
            if (pos == std::string::npos) continue;
            ++pos;
        } else {
            size_t comma = line.find(',');
            if (comma == std::string::npos) continue;
            path_col = line.substr(0, comma);
            pos = comma + 1;
        }
        size_t comma2 = line.find(',', pos);
        std::string size_str = (comma2 == std::string::npos) ? line.substr(pos) : line.substr(pos, comma2 - pos);
        uint64_t sz = 0;
        try { sz = std::stoull(size_str); } catch (...) {}
        entries[normalize_rel(path_col)] = sz;
    }
    return entries;
}

void remove_tree_force(const fs::path& p) {
    std::error_code ec;
    if (!fs::exists(p, ec)) return;
    for (auto it = fs::recursive_directory_iterator(p, fs::directory_options::skip_permission_denied, ec);
         !ec && it != fs::recursive_directory_iterator(); it.increment(ec)) {
        std::error_code pec;
        fs::permissions(it->path(), fs::perms::owner_all, fs::perm_options::add, pec);
    }
    fs::remove_all(p, ec);
}

std::map<std::string, uint64_t> collect_actual_files(const fs::path& root) {
    std::map<std::string, uint64_t> actual;
    std::error_code ec;
#ifdef _WIN32
    fs::path scan_root(lessmsi::to_win32_long_path(lessmsi::utf8_from_fs_path(root)));
#else
    fs::path scan_root = root;
#endif
    if (!fs::exists(scan_root, ec)) return actual;
    for (auto it = fs::recursive_directory_iterator(scan_root, ec);
         !ec && it != fs::recursive_directory_iterator(); it.increment(ec)) {
        std::error_code fec;
        if (!it->is_regular_file(fec)) continue;
        auto rel = fs::relative(it->path(), scan_root, fec);
        if (fec) continue;
        uint64_t fsz = fs::file_size(it->path(), fec);
        actual[normalize_rel(lessmsi::utf8_from_fs_path(rel))] = fec ? 0 : fsz;
    }
    return actual;
}

bool compare_maps(const std::map<std::string, uint64_t>& expected,
                  const std::map<std::string, uint64_t>& actual,
                  std::string& diff_out) {
    if (expected == actual) return true;
    std::ostringstream oss;
    oss << "expected " << expected.size() << " files, got " << actual.size() << " files.";
    int shown = 0;
    for (const auto& kv : expected) {
        auto it = actual.find(kv.first);
        if (it == actual.end()) {
            if (shown++ < 5) oss << "\n    missing: " << kv.first << " (" << kv.second << " bytes)";
        } else if (it->second != kv.second) {
            if (shown++ < 5) oss << "\n    size mismatch: " << kv.first << " expected=" << kv.second << " actual=" << it->second;
        }
    }
    for (const auto& kv : actual) {
        if (expected.find(kv.first) == expected.end()) {
            if (shown++ < 5) oss << "\n    unexpected: " << kv.first << " (" << kv.second << " bytes)";
        }
    }
    diff_out = oss.str();
    return false;
}

int g_out_seq = 0;

void test_fixture_extract(const fs::path& fixtures, const fs::path& work_root,
                          const std::string& msi_rel, const std::string& csv_rel,
                          const lessmsi::ExtractionOptions& opts = {}) {
    fs::path msi_path = fixtures / "MsiInput" / msi_rel;
    fs::path csv_path = fixtures / "ExpectedOutput" / csv_rel;
    fs::path out_dir = work_root / ("f" + std::to_string(++g_out_seq));
    remove_tree_force(out_dir);

    auto res = lessmsi::MsiExtractor::extract_file(
        lessmsi::utf8_from_fs_path(msi_path),
        lessmsi::utf8_from_fs_path(out_dir),
        opts);
    if (!res.success) {
        check(false, "Extract " + msi_rel + " (" + csv_rel + ")", res.fatal_error);
        return;
    }
    auto expected = parse_expected_csv(csv_path);
    auto actual = collect_actual_files(out_dir);
    std::string diff;
    check(compare_maps(expected, actual, diff), "Extract " + msi_rel + " == " + csv_rel, diff);
    remove_tree_force(out_dir);
}

void test_unit_issue_fixes(const fs::path& fixtures, const fs::path& work_root) {
    // 1. #321 / #330: Directory parent cycle detection
    {
        std::vector<lessmsi::MsiDirectoryEntry> dirs(2);
        dirs[0].id = "DirA"; dirs[0].target_name = "A"; dirs[0].parent_index = 1;
        dirs[1].id = "DirB"; dirs[1].target_name = "B"; dirs[1].parent_index = 0;
        std::string rel, err;
        bool ok = lessmsi::MsiExtractor::resolve_directory_path(dirs, 0, rel, err);
        check(!ok && err.find("its own ancestor") != std::string::npos,
              "Issue #321/#330: Directory parent cycle detected", err);
    }

    // 2. #318 / #323: Path traversal & control-char escaping
    {
        std::string err;
        check(!lessmsi::MsiExtractor::validate_path_component("..", err),
              "Issue #318: Refuse '..' path segment");
        check(!lessmsi::MsiExtractor::validate_path_component("C:evil.dll", err),
              "Issue #318: Refuse drive-letter path segment");
        check(!lessmsi::MsiExtractor::validate_path_component("bad\x07name.dll", err) &&
              err.find("\\x07") != std::string::npos,
              "Issue #323: Escape control characters in refused name", err);
    }

    // 3. #301: Bounds-safe MSI filename splitting
    {
        std::string sh, lg;
        lessmsi::MsiExtractor::split_msi_filename("SHORT~1.DLL|LongFileName.dll", sh, lg);
        check(sh == "SHORT~1.DLL" && lg == "LongFileName.dll", "Issue #301: split normal short|long");
        lessmsi::MsiExtractor::split_msi_filename("TRAILING|", sh, lg);
        check(sh == "TRAILING" && lg == "TRAILING", "Issue #301: split trailing pipe safely");
        lessmsi::MsiExtractor::split_msi_filename("", sh, lg);
        check(sh.empty() && lg.empty(), "Issue #301: split empty filename safely");
    }

    // 4. #316: Codepage 1252 accented filename decoding (e.g. Image-Eye French language file)
    {
        const uint8_t raw[] = {'F', 'r', 'a', 'n', 0xE7, 'a', 'i', 's', '.', 'l', 'a', 'n', 'g'};
        std::string utf8 = lessmsi::codepage_to_utf8(raw, sizeof(raw), 1252);
        check(utf8 == "Fran\xC3\xA7" "ais.lang", "Issue #316: CP1252 French accented filename -> UTF-8", utf8);
    }

    // 5. #186 & #130: Wildcard, relative path, and regex filtering
    {
        lessmsi::MsiFileEntry fe;
        fe.file_key = "key1";
        fe.short_name = "FOO~1.DLL";
        fe.long_name = "MyLibrary.dll";
        fe.relative_dir = "SourceDir/PFiles/en-US";
        check(lessmsi::MsiExtractor::matches_filter(fe, "*.dll", false),
              "Issue #186: Wildcard *.dll filter matches");
        check(lessmsi::MsiExtractor::matches_filter(fe, "en-US/MyLibrary.dll", false),
              "Issue #130: Relative path filter matches");
        check(!lessmsi::MsiExtractor::matches_filter(fe, "fr-FR/MyLibrary.dll", false),
              "Issue #130: Non-matching relative path rejected");
        check(lessmsi::MsiExtractor::matches_filter(fe, "MyLib.*\\.dll$", true),
              "Issue #186: Regex filter matches");
        check(lessmsi::MsiExtractor::matches_filter(fe, "re:en-US/My.*\\.dll", false),
              "Issue #186: Inline re: regex filter matches");
    }

    // 6. #175: --ignore-missing-cabs allows extraction to finish with warning instead of fatal error
    {
        fs::path isolated_dir = work_root / "missing_cab_test";
        std::error_code ec;
        fs::remove_all(isolated_dir, ec);
        fs::create_directories(isolated_dir);
        fs::path msi_copy = isolated_dir / "msi_with_external_cab.msi";
        fs::copy_file(fixtures / "MsiInput" / "msi_with_external_cab.msi", msi_copy, fs::copy_options::overwrite_existing);

        auto fail_res = lessmsi::MsiExtractor::extract_file(
            lessmsi::utf8_from_fs_path(msi_copy),
            lessmsi::utf8_from_fs_path(isolated_dir / "out_fail"));
        check(!fail_res.success && fail_res.fatal_error.find("External cabinet") != std::string::npos,
              "Issue #164: Missing external CAB reports clear error by default");

        lessmsi::ExtractionOptions ign_opts;
        ign_opts.ignore_missing_cabs = true;
        auto ok_res = lessmsi::MsiExtractor::extract_file(
            lessmsi::utf8_from_fs_path(msi_copy),
            lessmsi::utf8_from_fs_path(isolated_dir / "out_ign"),
            ign_opts);
        check(ok_res.success && !ok_res.warnings.empty(),
              "Issue #175: --ignore-missing-cabs succeeds with warning");
    }

    // 7. #122 / #169: External CAB extraction when output dir == MSI source dir (vcredist.msi)
    {
        fs::path same_dir = work_root / "same_dir_vcredist";
        std::error_code ec;
        fs::remove_all(same_dir, ec);
        fs::create_directories(same_dir);
        fs::copy_file(fixtures / "MsiInput" / "vcredist.msi", same_dir / "vcredist.msi");
        fs::copy_file(fixtures / "MsiInput" / "vcredis1.cab", same_dir / "vcredis1.cab");

        auto res = lessmsi::MsiExtractor::extract_file(
            lessmsi::utf8_from_fs_path(same_dir / "vcredist.msi"),
            lessmsi::utf8_from_fs_path(same_dir));
        check(res.success && res.files_extracted > 0,
              "Issue #122/#169: External CAB in same dir as output extracts cleanly", res.fatal_error);
        // Remove copied source msi/cab before checking against expected CSV
        fs::remove(same_dir / "vcredist.msi", ec);
        fs::remove(same_dir / "vcredis1.cab", ec);
        auto expected = parse_expected_csv(fixtures / "ExpectedOutput" / "vcredist.msi.expected.csv");
        auto actual = collect_actual_files(same_dir);
        std::string diff;
        check(compare_maps(expected, actual, diff), "Issue #122/#169: vcredist.msi exact match", diff);
    }

    // 8. #209 / #119: Progress callback invariant (files_extracted <= total_files)
    {
        bool progress_ok = true;
        int cb_calls = 0;
        lessmsi::ExtractionOptions popts;
        popts.progress_cb = [&](const lessmsi::ExtractionProgressInfo& p) {
            ++cb_calls;
            if (p.files_extracted > p.total_files) progress_ok = false;
        };
        auto res = lessmsi::MsiExtractor::extract_file(
            lessmsi::utf8_from_fs_path(fixtures / "MsiInput" / "AppleMobileDeviceSupport64.msi"),
            lessmsi::utf8_from_fs_path(work_root / "progress_check"),
            popts);
        check(res.success && progress_ok && cb_calls > 10,
              "Issue #209/#119: ProgressBar count stays clamped across multi-CAB extraction");
    }

    // 9. #216: Merge module version via ModuleSignature + NUnit ProductVersion + Property CSV
    {
        lessmsi::MsiDatabase msm_db;
        std::string err;
        bool open_ok = msm_db.open(lessmsi::utf8_from_fs_path(fixtures / "MsiInput" / "Microsoft_VC143_CRT_x64.msm"), err);
        std::string msm_ver;
        check(open_ok && !msm_db.table_exists("Media") && msm_db.get_version(msm_ver) && !msm_ver.empty(),
              "Issue #216: Merge module version from ModuleSignature (" + msm_ver + ")", err);

        lessmsi::MsiDatabase nunit_db;
        bool nunit_ok = nunit_db.open(lessmsi::utf8_from_fs_path(fixtures / "MsiInput" / "NUnit-2.5.2.9222.msi"), err);
        std::string nunit_ver;
        check(nunit_ok && nunit_db.get_version(nunit_ver) && nunit_ver == "2.5.2.9222",
              "MSI ProductVersion == 2.5.2.9222", nunit_ver);

        lessmsi::MsiTable prop_tbl;
        bool prop_ok = nunit_db.read_table("Property", prop_tbl, err);
        std::string csv = prop_tbl.to_csv();
        check(prop_ok && csv.find("ProductName,NUnit 2.5.2") != std::string::npos &&
              csv.find("Manufacturer,nunit.org") != std::string::npos,
              "MSI Table CSV listing (Property)");
    }

    // 10. .MSP patch fixtures (msxml5.msp, WPF2_32.msp, SQL2008_AS.msp)
    {
        struct MspCase { const char* file; std::vector<const char*> tables; };
        std::vector<MspCase> cases = {
            {"msxml5.msp", {"MsiPatchMetadata", "MsiPatchSequence"}},
            {"WPF2_32.msp", {"MsiPatchMetadata", "MsiPatchSequence"}},
            {"SQL2008_AS.msp", {"MsiPatchSequence"}}
        };
        for (const auto& c : cases) {
            lessmsi::MsiDatabase db;
            std::string err;
            bool ok = db.open(lessmsi::utf8_from_fs_path(fixtures / "MsiInput" / c.file), err);
            for (const char* t : c.tables) {
                ok = ok && db.table_exists(t);
            }
            auto res = lessmsi::MsiExtractor::extract(db, lessmsi::utf8_from_fs_path(work_root / (std::string("msp_") + c.file)));
            check(ok && res.success && res.files_extracted > 0,
                  std::string("MSP patch inspection & CAB extraction: ") + c.file +
                  " (" + std::to_string(res.files_extracted) + " files)", err + " " + res.fatal_error);
        }
    }

    // 11. Multi-volume spanning CAB + continue-on-error (#116): VBRuntime.msi (disk1.cab + disk2.cab)
    // MSVBVM60.DLL (1,388,544 bytes) spans Disk1.CAB -> Disk2.CAB; OLEPRO32.DLL is in a truncated tail of Disk2.CAB.
    {
        fs::path vbr_dir = work_root / "vbruntime";
        lessmsi::ExtractionOptions opts;
        opts.continue_on_error = true;
        auto res = lessmsi::MsiExtractor::extract_file(
            lessmsi::utf8_from_fs_path(fixtures / "MsiInput" / "VBRuntime.msi"),
            lessmsi::utf8_from_fs_path(vbr_dir), opts);
        fs::path msvb = vbr_dir / "SourceDir" / "MSVBVM60.DLL";
        bool msvb_ok = fs::exists(msvb) && fs::file_size(msvb) == 1388544;
        check(res.success && res.files_extracted >= 9 && msvb_ok,
              "Multi-volume spanning CAB + #116 continue-on-error (VBRuntime.msi: " +
              std::to_string(res.files_extracted) + " files, MSVBVM60.DLL=1388544 bytes)", res.fatal_error);
    }
}

void test_v31_features(const fs::path& fixtures, const fs::path& work_root) {
    // 1. SHA-256 & MD5 known vectors
    {
        const uint8_t abc[] = {'a', 'b', 'c'};
        check(lessmsi::sha256_hex(abc, 3) == "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad",
              "v3.1: SHA-256('abc') matches NIST vector");
        check(lessmsi::md5_hex(abc, 3) == "900150983cd24fb0d6963f7d28e17f72",
              "v3.1: MD5('abc') matches RFC 1321 vector");
    }

    // 2. Registry .reg export (#54) + bulk dump-tables CSV/JSON (#45) + Binary/Icon extract (#20)
    {
        lessmsi::MsiDatabase db;
        std::string err;
        bool ok = db.open(lessmsi::utf8_from_fs_path(fixtures / "MsiInput" / "python-2.7.3.msi"), err);
        std::string reg = lessmsi::MsiInspector::export_registry_reg(db, true);
        check(ok && reg.find("Windows Registry Editor Version 5.00") == 0 &&
              reg.find("[HKEY_") != std::string::npos,
              "v3.1 #54: Export Registry table to .reg (python-2.7.3.msi)");

        int dumped_csv = 0, dumped_json = 0;
        fs::path csv_dir = work_root / "dump_csv";
        fs::path json_dir = work_root / "dump_json";
        bool d1 = lessmsi::MsiInspector::dump_all_tables(db, lessmsi::utf8_from_fs_path(csv_dir), false, dumped_csv, err);
        bool d2 = lessmsi::MsiInspector::dump_all_tables(db, lessmsi::utf8_from_fs_path(json_dir), true, dumped_json, err);
        check(d1 && d2 && dumped_csv > 20 && dumped_json == dumped_csv &&
              fs::exists(csv_dir / "Property.csv") && fs::exists(json_dir / "Property.json"),
              "v3.1 #45/#181: Bulk dump-tables CSV & JSON (" + std::to_string(dumped_csv) + " tables)");
        remove_tree_force(csv_dir);
        remove_tree_force(json_dir);

        lessmsi::MsiDatabase nunit_db;
        nunit_db.open(lessmsi::utf8_from_fs_path(fixtures / "MsiInput" / "NUnit-2.5.2.9222.msi"), err);
        fs::path bin_dir = work_root / "bin_icons";
        auto bres = lessmsi::MsiExtractor::extract_binary_and_icons(nunit_db, lessmsi::utf8_from_fs_path(bin_dir));
        check(bres.success && bres.files_extracted > 0,
              "v3.1 #20: Direct Binary & Icon stream extraction (" + std::to_string(bres.files_extracted) + " streams)");
        remove_tree_force(bin_dir);
    }

    // 3. msiexec /a directory layout (#290)
    {
        lessmsi::MsiDatabase db;
        std::string err;
        db.open(lessmsi::utf8_from_fs_path(fixtures / "MsiInput" / "putty-0.68-installer.msi"), err);
        std::vector<lessmsi::MsiFileEntry> files;
        bool ok = lessmsi::MsiExtractor::load_files(db, files, err, true);
        bool has_pf = false;
        bool has_sourcedir = false;
        for (const auto& f : files) {
            if (f.relative_dir.find("Program Files") != std::string::npos) has_pf = true;
            if (f.relative_dir.find("SourceDir") != std::string::npos) has_sourcedir = true;
        }
        check(ok && !files.empty() && has_pf && !has_sourcedir,
              "v3.1 #290: msiexec /a layout expands Program Files and removes SourceDir");
    }

    // 4. Security & CustomAction Audit (#2) + Diff + Verify Integrity + Parallel Threads + Transform (.msp/.mst)
    {
        lessmsi::MsiDatabase db_py, db_putty;
        std::string err;
        db_py.open(lessmsi::utf8_from_fs_path(fixtures / "MsiInput" / "python-2.7.3.msi"), err);
        db_putty.open(lessmsi::utf8_from_fs_path(fixtures / "MsiInput" / "putty-0.68-installer.msi"), err);

        auto audit_rep = lessmsi::MsiInspector::audit(db_py);
        std::string audit_json = audit_rep.to_json();
        check(audit_rep.directory_graph_valid && audit_rep.custom_action_count > 0 &&
              audit_json.find("\"custom_actions\"") != std::string::npos,
              "v3.1 #2: Security & CustomAction audit (" + std::to_string(audit_rep.custom_action_count) + " actions)");

        auto diff_rep = lessmsi::MsiInspector::diff(db_putty, db_py, false);
        check(!diff_rep.files.empty() && !diff_rep.properties.empty() &&
              diff_rep.to_json().find("\"files\"") != std::string::npos,
              "v3.1: MSI Diff detects file & property differences");

        auto vr = lessmsi::MsiExtractor::verify_integrity(db_putty, 2);
        check(vr.success && vr.files_checked == 10 && vr.files_failed == 0 && !vr.files[0].sha256.empty(),
              "v3.1: In-memory integrity verification + SHA-256 (putty: " + std::to_string(vr.files_checked) + " files)");

        // Multi-threaded parallel folder decompression on AppleMobileDeviceSupport64.msi
        fs::path mt_dir = work_root / "mt_extract";
        lessmsi::ExtractionOptions mtopts;
        mtopts.mode = lessmsi::ExtractionMode::Overwrite;
        mtopts.num_threads = 4;
        auto mt_res = lessmsi::MsiExtractor::extract_file(
            lessmsi::utf8_from_fs_path(fixtures / "MsiInput" / "AppleMobileDeviceSupport64.msi"),
            lessmsi::utf8_from_fs_path(mt_dir), mtopts);
        check(mt_res.success && mt_res.files_extracted >= 360,
              "v3.1: Multi-threaded (4 threads) streaming CAB extraction (" + std::to_string(mt_res.files_extracted) + " files)");
        remove_tree_force(mt_dir);

        // Transform inspection on .msp patch
        lessmsi::MsiDatabase db_msp;
        db_msp.open(lessmsi::utf8_from_fs_path(fixtures / "MsiInput" / "msxml5.msp"), err);
        auto mst_rep = lessmsi::MsiInspector::inspect_transforms(db_msp);
        check(!mst_rep.transforms.empty() && mst_rep.to_json().find("\"transforms\"") != std::string::npos,
              "v3.1: MSP/MST transform inspection (" + std::to_string(mst_rep.transforms.size()) + " transforms)");
    }

    // 5. Pure C++ MSZIP CAB Writer round-trip
    {
        std::vector<lessmsi::CabWriteFile> wfiles(2);
        wfiles[0].filename = "hello.txt";
        std::string payload0 = "Hello LessMSI 3.1.0! ";
        for (int i = 0; i < 6; ++i) payload0 += payload0; // repetitive text to exercise LZ77 matches
        wfiles[0].data.assign(payload0.begin(), payload0.end());

        wfiles[1].filename = "binary.bin";
        wfiles[1].data.resize(40000); // > 32768 bytes => spans 2 CFDATA blocks!
        for (size_t i = 0; i < wfiles[1].data.size(); ++i) {
            wfiles[1].data[i] = static_cast<uint8_t>((i * 37 + (i >> 5)) & 0xFF);
        }

        std::vector<uint8_t> cab_bytes;
        std::string err;
        bool built = lessmsi::MsiEditor::build_cab(wfiles, true, cab_bytes, err);
        lessmsi::CabVolumeInput vol{"test.cab", cab_bytes};
        lessmsi::CabArchive arch;
        bool opened = built && arch.open_volumes({&vol}, err);
        std::map<std::string, std::vector<uint8_t>> decoded;
        bool extracted = opened && arch.extract_files(
            [](const lessmsi::CabFileEntry&) { return true; },
            [&](const lessmsi::CabFileEntry& ce, const uint8_t* p, size_t sz) {
                decoded[ce.filename].assign(p, p + sz);
                return true;
            }, err, 1);
        check(extracted && decoded["hello.txt"] == wfiles[0].data && decoded["binary.bin"] == wfiles[1].data,
              "v3.1: Pure C++ MSZIP CAB writer round-trip (LZ77 + multi-block)", err);
    }

    // 6. MSI Editing & Repacking round-trips: set-prop, patch-uac (#2), replace-file (#110), recompress (#151)
    {
        std::string putty_in = lessmsi::utf8_from_fs_path(fixtures / "MsiInput" / "putty-0.68-installer.msi");
        std::string py_in    = lessmsi::utf8_from_fs_path(fixtures / "MsiInput" / "python-2.7.3.msi");
        std::string err;

        // set-prop
        std::string prop_out = lessmsi::utf8_from_fs_path(work_root / "putty_prop.msi");
        bool sp_ok = lessmsi::MsiEditor::set_property(putty_in, prop_out, "ProductVersion", "9.9.9", err);
        lessmsi::MsiDatabase db_sp;
        std::string new_ver;
        bool sp_ver = sp_ok && db_sp.open(prop_out, err) && db_sp.get_version(new_ver) && new_ver == "9.9.9";
        check(sp_ver, "v3.1: set-prop round-trip rewrites CFBF & updates ProductVersion to 9.9.9", err);

        // patch-uac (#2)
        std::string uac_out = lessmsi::utf8_from_fs_path(work_root / "py_uac.msi");
        int patched = 0;
        bool uac_ok = lessmsi::MsiEditor::patch_no_impersonate(py_in, uac_out, patched, err);
        lessmsi::MsiDatabase db_uac;
        bool uac_clean = uac_ok && db_uac.open(uac_out, err) &&
                         lessmsi::MsiInspector::audit(db_uac).elevated_action_count == 0;
        check(uac_clean, "v3.1 #2: patch-uac clears NoImpersonate (" + std::to_string(patched) + " actions patched)", err);

        // replace-file (#110)
        std::string rep_src = lessmsi::utf8_from_fs_path(work_root / "new_readme.txt");
        std::string new_txt = "Replaced by LessMSI 3.1.0 Native C/C++ Editor!\n";
        lessmsi::write_file_long(rep_src, reinterpret_cast<const uint8_t*>(new_txt.data()), new_txt.size(), 0, 0, 0, err);
        std::string rep_msi = lessmsi::utf8_from_fs_path(work_root / "putty_replaced.msi");
        bool rep_ok = lessmsi::MsiEditor::replace_file(putty_in, rep_msi, "README.txt", rep_src, err);
        fs::path rep_ext = work_root / "putty_rep_out";
        auto rep_res = lessmsi::MsiExtractor::extract_file(rep_msi, lessmsi::utf8_from_fs_path(rep_ext));
        std::vector<uint8_t> got_readme;
        bool got_ok = rep_ok && rep_res.success &&
                      lessmsi::read_entire_file_long(
                          lessmsi::utf8_from_fs_path(rep_ext / "SourceDir" / "PFiles" / "PuTTY" / "README.txt"),
                          got_readme, err) &&
                      std::string(got_readme.begin(), got_readme.end()) == new_txt;
        check(got_ok, "v3.1 #110: replace-file round-trip replaces README.txt inside embedded CAB", err);
        remove_tree_force(rep_ext);

        // recompress (#151)
        std::string rec_msi = lessmsi::utf8_from_fs_path(work_root / "putty_recomp.msi");
        uint64_t old_sz = 0, new_sz = 0;
        bool rec_ok = lessmsi::MsiEditor::recompress(putty_in, rec_msi, old_sz, new_sz, err);
        lessmsi::MsiDatabase db_rec;
        auto rec_vr = (rec_ok && db_rec.open(rec_msi, err))
                          ? lessmsi::MsiExtractor::verify_integrity(db_rec, 1)
                          : lessmsi::VerifyResult{};
        check(rec_ok && rec_vr.success && rec_vr.files_checked == 10,
              "v3.1 #151: recompress round-trip verified (" + std::to_string(old_sz) + " -> " + std::to_string(new_sz) + " bytes)", err);
    }

    // 7. C ABI Shared/Static Library interface (#69)
    {
        char err_buf[256]{};
        lessmsi_db_t* h = lessmsi_open(
            lessmsi::utf8_from_fs_path(fixtures / "MsiInput" / "NUnit-2.5.2.9222.msi").c_str(),
            err_buf, sizeof(err_buf));
        char* ver = h ? lessmsi_get_package_version_alloc(h) : nullptr;
        char* fjson = h ? lessmsi_list_files_json_alloc(h, 0) : nullptr;
        char* ajson = h ? lessmsi_audit_json_alloc(h) : nullptr;
        bool c_ok = (std::string(lessmsi_version()) == LESSMSI_VERSION_STRING) &&
                    h != nullptr && ver != nullptr && std::string(ver) == "2.5.2.9222" &&
                    fjson != nullptr && std::string(fjson).find("NUnit") != std::string::npos &&
                    ajson != nullptr && std::string(ajson).find("custom_actions") != std::string::npos;
        lessmsi_free_string(ver);
        lessmsi_free_string(fjson);
        lessmsi_free_string(ajson);
        lessmsi_close(h);
        check(c_ok, "v3.1 #69: C ABI (lessmsi_c.h) open, version, JSON files, audit", err_buf);
    }
}

void test_v32_features(const fs::path& fixtures, const fs::path& work_root) {
    // 1. Mojibake regression test: valid UTF-8 with codepage 0 must stay UTF-8 on Windows & POSIX
    {
        const uint8_t utf8_emdash[] = {'P', 'r', 'e', 'f', 's', ' ', 0xE2, 0x80, 0x94, ' ', 'C', 'a', 'f', 0xC3, 0xA9};
        std::string decoded = lessmsi::codepage_to_utf8(utf8_emdash, sizeof(utf8_emdash), 0);
        std::string expected(reinterpret_cast<const char*>(utf8_emdash), sizeof(utf8_emdash));
        check(decoded == expected,
              "v3.2: Codepage-0 valid UTF-8 preserved without CP1252 mojibake");
    }

    // 2. Shell Namespace Extension PIDL binary codec round-trip (including Unicode & corrupt rejection)
    {
        lessmsi::NsePidlItem in;
        in.kind = lessmsi::NseItemKind::MsiFile;
        in.size = 713592;
        in.dos_date = 0x4891;
        in.dos_time = 0x5210;
        in.name = "Fran\xC3\xA7" "ais_putty.exe";
        in.extra_key = "PuTTY_File";

        auto blob = lessmsi::encode_nse_pidl_payload(in);
        lessmsi::NsePidlItem out;
        bool dec_ok = lessmsi::decode_nse_pidl_payload(blob.data(), blob.size(), out);
        bool match = dec_ok && out.kind == in.kind && out.size == in.size &&
                     out.dos_date == in.dos_date && out.dos_time == in.dos_time &&
                     out.name == in.name && out.extra_key == in.extra_key;

        lessmsi::NsePidlItem bad;
        bool rejects_trunc = !lessmsi::decode_nse_pidl_payload(blob.data(), 10, bad);
        check(match && rejects_trunc,
              "v3.2 NSE: Binary PIDL codec round-trip (Unicode + bounds check)");
    }

    // 3. Shell Namespace virtual filesystem browsing, virtual metadata files, and on-demand CAB read
    {
        std::string putty_path = lessmsi::utf8_from_fs_path(fixtures / "MsiInput" / "putty-0.68-installer.msi");
        std::string err;
        auto view = lessmsi::get_cached_nse_package(putty_path, false, err);
        bool opened = (view != nullptr);
        auto root_children = opened ? view->list_children("") : std::vector<lessmsi::NseEntry>{};
        bool has_tables = false, has_streams = false, has_audit = false, has_sourcedir = false;
        for (const auto& c : root_children) {
            if (c.name == "_Tables" && c.kind == lessmsi::NseItemKind::Folder) has_tables = true;
            if (c.name == "_Streams" && c.kind == lessmsi::NseItemKind::Folder) has_streams = true;
            if (c.name == "_Audit.txt" && c.kind == lessmsi::NseItemKind::VirtualFile) has_audit = true;
            if (c.name == "SourceDir" && c.kind == lessmsi::NseItemKind::Folder) has_sourcedir = true;
        }
        check(opened && has_tables && has_streams && has_audit && has_sourcedir,
              "v3.2 NSE: Virtual package root exposes SourceDir, _Tables, _Streams, _Audit.txt", err);

        // On-demand single-file read from CAB (putty.exe = 713592 bytes, MZ header)
        std::vector<uint8_t> exe_bytes;
        bool read_exe = opened && view->read_entry_data("SourceDir/PFiles/PuTTY/putty.exe", exe_bytes, err);
        check(read_exe && exe_bytes.size() == 713592 && exe_bytes[0] == 'M' && exe_bytes[1] == 'Z',
              "v3.2 NSE: On-demand CAB read extracts putty.exe (713592 bytes, MZ header)", err);

        // Virtual table CSV & Audit report generation
        std::vector<uint8_t> prop_csv, audit_txt;
        bool read_tbl = opened && view->read_entry_data("_Tables/Property.csv", prop_csv, err);
        bool read_aud = opened && view->read_entry_data("_Audit.txt", audit_txt, err);
        std::string prop_str(prop_csv.begin(), prop_csv.end());
        std::string aud_str(audit_txt.begin(), audit_txt.end());
        check(read_tbl && prop_str.find("ProductName") != std::string::npos &&
              read_aud && aud_str.find("LessMSI Security") != std::string::npos,
              "v3.2 NSE: Virtual _Tables/Property.csv & _Audit.txt generate on demand", err);

        // Virtual folder subtree extraction (like drag-and-drop out of Windows Explorer)
        fs::path nse_out = work_root / "nse_drop";
        remove_tree_force(nse_out);
        bool drop_ok = opened && view->extract_subtree("SourceDir/PFiles/PuTTY", lessmsi::utf8_from_fs_path(nse_out), err);
        check(drop_ok && fs::exists(nse_out / "PuTTY" / "putty.exe") &&
              fs::file_size(nse_out / "PuTTY" / "putty.exe") == 713592,
              "v3.2 NSE: Virtual folder subtree extraction matches Explorer drag-out", err);
        remove_tree_force(nse_out);
        lessmsi::clear_nse_package_cache();
    }
}

void test_v33_features(const fs::path& fixtures, const fs::path& work_root) {
    // 1. MSI Condition Evaluator
    {
        std::map<std::string, std::string> props = {
            {"VersionNT", "603"},
            {"ALLUSERS", "1"},
            {"ProductName", "PuTTY Release"},
            {"Installed", ""}
        };
        bool c1 = lessmsi::MsiDirectInstaller::evaluate_condition("VersionNT >= 600 AND NOT Installed", props);
        bool c2 = !lessmsi::MsiDirectInstaller::evaluate_condition("Installed OR VersionNT < 500", props);
        bool c3 = lessmsi::MsiDirectInstaller::evaluate_condition("(ProductName ~= \"putty release\") AND (ProductName >< \"Release\")", props);
        bool c4 = lessmsi::MsiDirectInstaller::evaluate_condition("ALLUSERS = 1", props);
        check(c1 && c2 && c3 && c4,
              "v3.3 DirectInstall: MSI Condition evaluator (AND/OR/NOT/numeric/CI/substring/parens)");
    }

    // 2. MSI Formatted String Expansion
    {
        std::map<std::string, std::string> props = {{"ProgramFilesFolder", "C:\\Program Files\\"}, {"APP", "PuTTY"}};
        std::map<std::string, std::string> files = {{"PuTTY_File", "C:\\Program Files\\PuTTY\\putty.exe"}};
        std::string s = lessmsi::MsiDirectInstaller::format_string("[ProgramFilesFolder][APP]\\[#PuTTY_File][\\!]", props, files);
        check(s == "C:\\Program Files\\PuTTY\\C:\\Program Files\\PuTTY\\putty.exe!",
              "v3.3 DirectInstall: MSI formatted string expander ([Prop], [#FileKey], [\\x])");
    }

    // 3. Direct Portable Install + Verbose Log + Receipt + Clean Uninstall by ProductCode (PuTTY)
    {
        fs::path inst_root = work_root / "di_putty";
        fs::path rcpt_dir  = work_root / "di_receipts";
        fs::path log_path  = work_root / "di_putty.log";
        remove_tree_force(inst_root);
        remove_tree_force(rcpt_dir);

        lessmsi::InstallOptions opts;
        opts.portable_install = true;
        opts.portable_root = lessmsi::utf8_from_fs_path(inst_root);
        opts.receipt_dir_override = lessmsi::utf8_from_fs_path(rcpt_dir);
        opts.log_file = lessmsi::utf8_from_fs_path(log_path);
        opts.run_custom_actions = false;

        std::string putty_msi = lessmsi::utf8_from_fs_path(fixtures / "MsiInput" / "putty-0.68-installer.msi");
        auto ir = lessmsi::MsiDirectInstaller::install(putty_msi, opts);
        bool log_ok = fs::exists(log_path) && fs::file_size(log_path) > 100;
        auto installed_list = lessmsi::MsiDirectInstaller::list_installed(opts.receipt_dir_override);
        bool found_putty = false;
        for (const auto& r : installed_list) {
            if (r.product_code == ir.product_code) found_putty = true;
        }
        check(ir.success && ir.msi_exit_code == 0 && ir.files_installed == 10 &&
              !ir.product_code.empty() && log_ok && found_putty,
              "v3.3 DirectInstall: Install putty-0.68-installer.msi + receipt + /l*v log (" +
              std::to_string(ir.files_installed) + " files)", ir.fatal_error);

        // Clean uninstall by ProductCode GUID
        auto ur = lessmsi::MsiDirectInstaller::uninstall(ir.product_code, opts);
        auto after_list = lessmsi::MsiDirectInstaller::list_installed(opts.receipt_dir_override);
        check(ur.success && ur.msi_exit_code == 0 && ur.files_removed >= 10 && after_list.empty(),
              "v3.3 DirectInstall: Clean /x {ProductCode} uninstall removed " +
              std::to_string(ur.files_removed) + " files & receipt", ur.fatal_error);

        remove_tree_force(inst_root);
        remove_tree_force(rcpt_dir);
    }

    // 4. Direct Portable Install of Python (with .reg sidecar) + Uninstall by .msi path
    {
        fs::path inst_root = work_root / "di_py";
        fs::path rcpt_dir  = work_root / "di_py_rcpt";
        remove_tree_force(inst_root);
        remove_tree_force(rcpt_dir);

        lessmsi::InstallOptions opts;
        opts.portable_install = true;
        opts.portable_root = lessmsi::utf8_from_fs_path(inst_root);
        opts.receipt_dir_override = lessmsi::utf8_from_fs_path(rcpt_dir);
        opts.run_custom_actions = false;

        std::string py_msi = lessmsi::utf8_from_fs_path(fixtures / "MsiInput" / "python-2.7.3.msi");
        auto ir = lessmsi::MsiDirectInstaller::install(py_msi, opts);
        bool has_reg_sidecar = fs::exists(lessmsi::fs_path_from_utf8(ir.install_dir) / "lessmsi-installed.reg");
        check(ir.success && ir.files_installed > 500 && has_reg_sidecar,
              "v3.3 DirectInstall: Portable install python-2.7.3.msi (" +
              std::to_string(ir.files_installed) + " files + lessmsi-installed.reg)", ir.fatal_error);

        auto ur = lessmsi::MsiDirectInstaller::uninstall(py_msi, opts);
        check(ur.success && ur.files_removed > 500,
              "v3.3 DirectInstall: Uninstall by .msi path removed " + std::to_string(ur.files_removed) + " files", ur.fatal_error);

        remove_tree_force(inst_root);
        remove_tree_force(rcpt_dir);
    }

    // 5. Administrative Extract (msiexec /a equivalent)
    {
        fs::path adm_dir = work_root / "di_admin";
        remove_tree_force(adm_dir);
        std::string putty_msi = lessmsi::utf8_from_fs_path(fixtures / "MsiInput" / "putty-0.68-installer.msi");
        auto ar = lessmsi::MsiDirectInstaller::admin_extract(putty_msi, lessmsi::utf8_from_fs_path(adm_dir));
        check(ar.success && ar.files_installed == 10 && fs::exists(adm_dir / "Program Files" / "PuTTY" / "putty.exe"),
              "v3.3 DirectInstall: Admin extract (/a) expands Program Files/PuTTY/putty.exe", ar.fatal_error);
        remove_tree_force(adm_dir);
    }
}

} // namespace

int main() try {
    std::cout << std::unitbuf;
    std::cerr << std::unitbuf;
    std::cout << "=== LessMSI " LESSMSI_VERSION_STRING " Native C/C++ Test Suite ===\n";
    fs::path fixtures(LESSMSI_TEST_FILES_DIR);
    fs::path work_root = fs::temp_directory_path() / "lm_t";
    remove_tree_force(work_root);
    std::error_code ec;
    fs::create_directories(work_root, ec);

    // Core fixture-backed extraction tests matching exact upstream ExpectedOutput CSVs!
    test_fixture_extract(fixtures, work_root, "NUnit-2.5.2.9222.msi", "NUnit-2.5.2.9222.msi.expected.csv");
    test_fixture_extract(fixtures, work_root, "python-2.7.3.msi", "python-2.7.3.msi.expected.csv");
    test_fixture_extract(fixtures, work_root, "Microsoft_VC143_CRT_x64.msm", "Microsoft_VC143_CRT_x64.msm.expected.csv");
    test_fixture_extract(fixtures, work_root, "msi_with_external_cab.msi", "msi_with_external_cab.msi.expected.csv");
    test_fixture_extract(fixtures, work_root, "putty-0.68-installer.msi", "putty-0.68-installer.msi.expected.csv");
    test_fixture_extract(fixtures, work_root, "X86 Debuggers And Tools-x86_en-us.msi", "X86 Debuggers And Tools-x86_en-us.msi.expected.csv");
    test_fixture_extract(fixtures, work_root, "IviNetSharedComponents32_Fx20_1.3.0.msi", "IviNetSharedComponents32_Fx20_1.3.0.msi.expected.csv");
    test_fixture_extract(fixtures, work_root, "Path With Spaces/spaces example.msi", "Path With Spaces/spaces example.msi.expected.csv");

    // Selective extraction test (using #130 relative path disambiguation for NUnitTests.config)
    {
        lessmsi::ExtractionOptions opts;
        opts.file_filters = {"SampleSuiteExtensionTests.cs", "testOutputOptions.jpg", "net-2.0/NUnitTests.config"};
        test_fixture_extract(fixtures, work_root, "ExtractOnlySomeFiles.msi", "ExtractOnlySomeFiles.msi.expected.csv", opts);
    }

    // Overwrite mode (xo) on AppleMobileDeviceSupport64.msi (#187)
    {
        lessmsi::ExtractionOptions opts;
        opts.mode = lessmsi::ExtractionMode::Overwrite;
        test_fixture_extract(fixtures, work_root, "AppleMobileDeviceSupport64.msi", "OverwriteExtract1Arg.expected.csv", opts);
    }

    // Flat overwrite (xfo) & flat rename (xfr) on NUnit:
    {
        lessmsi::ExtractionOptions opts;
        opts.mode = lessmsi::ExtractionMode::OverwriteFlat;
        fs::path out_dir = work_root / "xfo";
        remove_tree_force(out_dir);
        auto res = lessmsi::MsiExtractor::extract_file(
            lessmsi::utf8_from_fs_path(fixtures / "MsiInput" / "NUnit-2.5.2.9222.msi"),
            lessmsi::utf8_from_fs_path(out_dir), opts);
        auto exp = parse_expected_csv(fixtures / "ExpectedOutput" / "FlatOverwriteExtract1Arg.expected.csv");
        auto act = collect_actual_files(out_dir);
        bool keys_match = (exp.size() == act.size());
        for (const auto& kv : exp) {
            if (act.find(kv.first) == act.end()) keys_match = false;
        }
        check(res.success && keys_match,
              "Extract NUnit-2.5.2.9222.msi (xfo flat overwrite: " + std::to_string(act.size()) + " unique files)");
        remove_tree_force(out_dir);
    }
    {
        lessmsi::ExtractionOptions opts;
        opts.mode = lessmsi::ExtractionMode::RenameFlat;
        fs::path out_dir = work_root / "xfr";
        remove_tree_force(out_dir);
        auto res = lessmsi::MsiExtractor::extract_file(
            lessmsi::utf8_from_fs_path(fixtures / "MsiInput" / "NUnit-2.5.2.9222.msi"),
            lessmsi::utf8_from_fs_path(out_dir), opts);
        auto exp = parse_expected_csv(fixtures / "ExpectedOutput" / "FlatRenameExtract1Arg.expected.csv");
        auto act = collect_actual_files(out_dir);
        std::vector<uint64_t> exp_sizes, act_sizes;
        bool keys_match = (exp.size() == act.size());
        for (const auto& kv : exp) {
            exp_sizes.push_back(kv.second);
            if (act.find(kv.first) == act.end()) keys_match = false;
        }
        for (const auto& kv : act) act_sizes.push_back(kv.second);
        std::sort(exp_sizes.begin(), exp_sizes.end());
        std::sort(act_sizes.begin(), act_sizes.end());
        check(res.success && keys_match && exp_sizes == act_sizes,
              "Extract NUnit-2.5.2.9222.msi (xfr flat rename: " + std::to_string(act.size()) + " files, exact size multiset)");
        remove_tree_force(out_dir);
    }

    // Unit & regression tests for upstream GitHub issues
    test_unit_issue_fixes(fixtures, work_root);

    // Full v3.1.0, v3.2.0 & v3.3.0 feature suites
    test_v31_features(fixtures, work_root);
    test_v32_features(fixtures, work_root);
    test_v33_features(fixtures, work_root);

    remove_tree_force(work_root);

    std::cout << "\nSummary: " << g_passed << " passed, " << g_failed << " failed.\n";
    return (g_failed == 0) ? 0 : 1;
} catch (const std::exception& ex) {
    std::cerr << "\n[FATAL EXCEPTION] " << ex.what() << "\n";
    return 2;
}
