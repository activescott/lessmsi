#include <lessmsi/hash_json.hpp>
#include <lessmsi/msi_db.hpp>
#include <lessmsi/msi_editor.hpp>
#include <lessmsi/msi_extractor.hpp>
#include <lessmsi/msi_inspector.hpp>
#include <lessmsi/msi_installer.hpp>
#include <lessmsi/utf_util.hpp>
#include <lessmsi/version.hpp>

#include <algorithm>
#include <filesystem>
#include <iostream>
#include <string>
#include <vector>

#ifdef _WIN32
#include <windows.h>
#include <shellapi.h>
#endif

namespace {

enum ReturnCode {
    kSuccess = 0,
    kUnexpectedError = -1,
    kInvalidOption = -2,
    kUnrecognizedCommand = -3
};

void show_help(const std::string& error_msg = "") {
    if (!error_msg.empty()) {
        std::cerr << "\nError: " << error_msg << "\n\n";
    }
    std::cout <<
        "LessMSI " LESSMSI_VERSION_STRING " (Native C/C++ Edition)\n"
        "Usage:\n"
        "  lessmsi <command> [options] <msi_name> [<path_to_extract\\>] [file_names...]\n"
        "\n"
        "Extraction Commands:\n"
        "  x            Extracts all or specified files from <msi_name> (MSI, MSM, or MSP).\n"
        "  xo           Extracts preserving directories, overwriting existing files.\n"
        "  xfo          Extracts flat into one folder, overwriting duplicates.\n"
        "  xfr          Extracts flat into one folder, renaming duplicates (_1, _2, ...).\n"
        "  xb           Extracts all Binary & Icon table streams directly to _Binary/ and _Icon/ (#20).\n"
        "\n"
        "Inspection & Auditing Commands:\n"
        "  ls           Lists files in <msi_name> without extracting (supports --json, --layout=msiexec).\n"
        "  l            Lists a single MSI table as CSV or --json (-t <TableName>).\n"
        "  dump-tables  Dumps ALL MSI tables to <out_dir/> as CSV or --json (#45).\n"
        "  reg          Exports the Registry table as a Windows .reg file (#54).\n"
        "  v            Prints the package version (ProductVersion / ModuleSignature.Version) (--json).\n"
        "  s            Prints OLE SummaryInformation metadata (--json).\n"
        "  test         Verifies CAB integrity in memory + SHA-256/MD5/MsiFileHash checks (--json).\n"
        "  audit        Security & CustomAction audit (flags NoImpersonate #2, --extract-scripts <dir>, --json).\n"
        "  diff         Compares two MSI/MSM packages (lessmsi diff a.msi b.msi [--hash] [--json]).\n"
        "  mst          Inspects a standalone .mst transform or embedded transforms in an .msp (--json).\n"
        "\n"
        "Editing & Repacking Commands:\n"
        "  patch-uac    Clears NoImpersonate (0x0800) on CustomActions (#2): patch-uac <in.msi> <out.msi>\n"
        "  set-prop     Edits or adds a Property: set-prop <in.msi> <out.msi> <Name> <Value>\n"
        "  replace-file Replaces a file in embedded CAB or Binary (#110): replace-file <in> <out> <target> <file>\n"
        "  recompress   Recompresses embedded CABs (MSZIP) & compacts CFBF (#151): recompress <in> <out>\n"
        "\n"
        "Direct Installation Commands (Drop-In msiserver Replacement):\n"
        "  install      Directly installs <msi_name> without msiserver (supports --per-user, --portable-install <dir>, --no-custom-actions, --dry-run, KEY=VAL).\n"
        "  uninstall    Directly uninstalls by <{ProductCode}> or <msi_name> using LessMSI install receipt.\n"
        "  installed    Lists all packages installed via LessMSI Direct Installer.\n"
        "\n"
        "Other Commands:\n"
        "  o            Opens <msi_name> in the native Win32 GUI (Windows).\n"
        "  browse       Opens <msi_name> as a virtual folder inside Windows Explorer (Shell Namespace).\n"
        "  h / --help   Shows this help page.\n"
        "  --version    Prints LessMSI version (" LESSMSI_VERSION_STRING ").\n"
        "\n"
        "Extraction Options:\n"
        "  -o, --output <dir>       Explicit output directory (alternative to trailing \\ or /).\n"
        "  --layout=msiexec         Expand standard Windows Installer folders like msiexec /a (#290).\n"
        "  --recursive              Recursively extract embedded .msi / .cab payloads.\n"
        "  --threads <N>            Parallel CAB folder decompression threads (0 = auto).\n"
        "  --batch                  Treat all positional args as MSI files and extract each to <stem>/.\n"
        "  -c, --continue-on-error  Continue extracting remaining files if a file fails (#116).\n"
        "  --ignore-missing-cabs    Skip missing external CAB files instead of failing (#175).\n"
        "  --regex                  Treat [file_names] filters as regular expressions (#186).\n"
        "  -q, --quiet              Suppress per-file progress output.\n"
        "\n"
        "Project: " LESSMSI_HOMEPAGE_URL "\n";
}

int launch_gui(const std::string& msi_file) {
#ifdef _WIN32
    wchar_t self_path[MAX_PATH * 4]{};
    GetModuleFileNameW(nullptr, self_path, MAX_PATH * 4);
    std::filesystem::path dir = std::filesystem::path(self_path).parent_path();
    std::filesystem::path gui_exe = dir / L"lessmsi-gui.exe";
    std::wstring wparams = msi_file.empty() ? L"" : (L"\"" + lessmsi::utf8_to_wstring(msi_file) + L"\"");
    HINSTANCE res = ShellExecuteW(nullptr, L"open", gui_exe.c_str(),
                                  wparams.empty() ? nullptr : wparams.c_str(),
                                  nullptr, SW_SHOWNORMAL);
    if (reinterpret_cast<intptr_t>(res) <= 32) {
        std::cerr << "Error: Could not launch lessmsi-gui.exe (" << lessmsi::utf8_from_fs_path(gui_exe) << ").\n";
        return kUnexpectedError;
    }
    return kSuccess;
#else
    (void)msi_file;
    std::cerr << "GUI ('lessmsi-gui.exe') is only available on Windows. Use CLI commands on Linux/macOS.\n";
    return kInvalidOption;
#endif
}

int browse_shell_namespace(const std::string& msi_file) {
    if (msi_file.empty()) {
        show_help("Usage: lessmsi browse <package.msi>");
        return kInvalidOption;
    }
#ifdef _WIN32
    wchar_t self_path[MAX_PATH * 4]{};
    GetModuleFileNameW(nullptr, self_path, MAX_PATH * 4);
    std::filesystem::path dir = std::filesystem::path(self_path).parent_path();
    std::filesystem::path nse_dll = dir / L"lessmsi-nse.dll";
    std::wstring args = L"\"" + nse_dll.wstring() + L"\",BrowsePackageW \"" + lessmsi::utf8_to_wstring(msi_file) + L"\"";
    HINSTANCE res = ShellExecuteW(nullptr, L"open", L"rundll32.exe", args.c_str(), nullptr, SW_SHOWNORMAL);
    if (reinterpret_cast<intptr_t>(res) <= 32) {
        std::cerr << "Error: Could not launch Explorer Shell Namespace Extension ("
                  << lessmsi::utf8_from_fs_path(nse_dll) << ").\n";
        return kUnexpectedError;
    }
    return kSuccess;
#else
    std::cerr << "Windows Explorer Shell Namespace browsing is only available on Windows. Use 'lessmsi ls <file.msi>' on Linux/macOS.\n";
    return kInvalidOption;
#endif
}

int run_extract(const std::string& cmd, const std::vector<std::string>& rest) {
    lessmsi::ExtractionOptions opts;
    std::string cmd_lower = lessmsi::to_lower_ascii(cmd);
    if (cmd_lower == "xfo") opts.mode = lessmsi::ExtractionMode::OverwriteFlat;
    else if (cmd_lower == "xfr") opts.mode = lessmsi::ExtractionMode::RenameFlat;
    else if (cmd_lower == "xo") opts.mode = lessmsi::ExtractionMode::Overwrite;
    else opts.mode = lessmsi::ExtractionMode::PreserveDirectories;

    bool quiet = false;
    bool batch_mode = false;
    std::string explicit_out_dir;
    std::vector<std::string> positional;

    for (size_t i = 0; i < rest.size(); ++i) {
        const std::string& a = rest[i];
        if (a == "-c" || a == "--continue-on-error") {
            opts.continue_on_error = true;
        } else if (a == "--ignore-missing-cabs") {
            opts.ignore_missing_cabs = true;
        } else if (a == "--regex") {
            opts.filters_are_regex = true;
        } else if (a == "--layout=msiexec" || a == "--msiexec-layout") {
            opts.msiexec_layout = true;
        } else if (a == "--recursive" || a == "-r") {
            opts.recursive = true;
        } else if (a == "--batch") {
            batch_mode = true;
        } else if (a == "-q" || a == "--quiet") {
            quiet = true;
        } else if ((a == "--threads" || a == "-j") && i + 1 < rest.size()) {
            try { opts.num_threads = std::stoi(rest[++i]); } catch (...) {}
        } else if ((a == "-o" || a == "--output") && i + 1 < rest.size()) {
            explicit_out_dir = rest[++i];
        } else {
            positional.push_back(a);
        }
    }

    if (positional.empty()) {
        show_help("Invalid argument. Extract command must at least specify the name of an msi file.");
        return kInvalidOption;
    }

    // Batch multi-MSI extraction mode
    if (batch_mode) {
        int overall_rc = kSuccess;
        for (const auto& msi_file : positional) {
            if (!lessmsi::file_exists_long(msi_file)) {
                std::cerr << "Error: File not found: " << msi_file << "\n";
                overall_rc = kUnexpectedError;
                continue;
            }
            std::error_code ec;
            auto abs_msi = std::filesystem::absolute(lessmsi::fs_path_from_utf8(msi_file), ec);
            std::string out_dir = lessmsi::utf8_from_fs_path(abs_msi.parent_path() / abs_msi.stem());
            if (!quiet) std::cout << "[Batch] Extracting '" << msi_file << "' -> '" << out_dir << "'\n";
            auto res = lessmsi::MsiExtractor::extract_file(lessmsi::utf8_from_fs_path(abs_msi), out_dir, opts);
            if (!res.success) {
                std::cerr << "  Error: " << res.fatal_error << "\n";
                overall_rc = kUnexpectedError;
            } else if (!quiet) {
                std::cout << "  Extracted " << res.files_extracted << " file(s).\n";
            }
        }
        return overall_rc;
    }

    std::string msi_file = positional[0];
    if (!lessmsi::file_exists_long(msi_file)) {
        show_help("Invalid argument. Specified msi file does not exist: " + msi_file);
        return kInvalidOption;
    }

    std::string extract_dir = explicit_out_dir;
    size_t idx = 1;
    if (extract_dir.empty() && idx < positional.size()) {
        const std::string& cand = positional[idx];
        if (!cand.empty() && (cand.back() == '\\' || cand.back() == '/' || cand.back() == '"')) {
            extract_dir = cand;
            while (!extract_dir.empty() && extract_dir.back() == '"') extract_dir.pop_back();
            ++idx;
        }
    }
    while (idx < positional.size()) {
        opts.file_filters.push_back(positional[idx++]);
    }

    std::error_code ec;
    auto abs_msi = std::filesystem::absolute(lessmsi::fs_path_from_utf8(msi_file), ec);
    std::string abs_msi_str = ec ? msi_file : lessmsi::utf8_from_fs_path(abs_msi);

    if (extract_dir.empty()) {
        extract_dir = lessmsi::utf8_from_fs_path(abs_msi.stem());
    }
    auto abs_out = std::filesystem::absolute(lessmsi::fs_path_from_utf8(extract_dir), ec);
    std::string abs_out_str = ec ? extract_dir : lessmsi::utf8_from_fs_path(abs_out);
    while (abs_out_str.size() > 1 && (abs_out_str.back() == '/' || abs_out_str.back() == '\\')) {
        if (abs_out_str.size() == 3 && abs_out_str[1] == ':') break;
        abs_out_str.pop_back();
    }

    if (!quiet) {
        std::cout << "Extracting '" << abs_msi_str << "' to '" << abs_out_str << "'.\n";
        opts.progress_cb = [](const lessmsi::ExtractionProgressInfo& p) {
            if (p.activity == lessmsi::ExtractionActivity::ExtractingFile && !p.current_file.empty()) {
                std::cout << (p.files_extracted + 1) << "/" << std::max(p.total_files, p.files_extracted + 1)
                          << "\t" << p.current_file << "\n";
            }
        };
    }

    auto res = lessmsi::MsiExtractor::extract_file(abs_msi_str, abs_out_str, opts);
    for (const auto& w : res.warnings) {
        std::cerr << "Warning: " << w << "\n";
    }
    if (!res.errors.empty()) {
        std::cerr << "Completed with " << res.errors.size() << " error(s):\n";
        for (const auto& e : res.errors) std::cerr << "  - " << e << "\n";
    }
    if (!res.success) {
        std::cerr << "Error: " << res.fatal_error << "\n";
        return kUnexpectedError;
    }
    if (!quiet && res.nested_extracted > 0) {
        std::cout << "Recursively extracted " << res.nested_extracted << " nested payload file(s).\n";
    }
    return kSuccess;
}

int run_extract_binary(const std::vector<std::string>& rest) {
    bool recursive = false;
    std::vector<std::string> pos;
    for (const auto& a : rest) {
        if (a == "--recursive" || a == "-r") recursive = true;
        else pos.push_back(a);
    }
    if (pos.empty()) {
        show_help("Usage: lessmsi xb <msi_name> [<out_dir>] [--recursive]");
        return kInvalidOption;
    }
    lessmsi::MsiDatabase db;
    std::string err;
    if (!db.open(pos[0], err)) { std::cerr << "Error: " << err << "\n"; return kUnexpectedError; }
    std::string out_dir = (pos.size() >= 2) ? pos[1] : (lessmsi::utf8_from_fs_path(lessmsi::fs_path_from_utf8(pos[0]).stem()) + "_binary");
    auto res = lessmsi::MsiExtractor::extract_binary_and_icons(db, out_dir, recursive);
    if (!res.success) { std::cerr << "Error: " << res.fatal_error << "\n"; return kUnexpectedError; }
    std::cout << "Extracted " << res.files_extracted << " Binary/Icon stream(s) to '" << out_dir << "'";
    if (res.nested_extracted > 0) std::cout << " (+ " << res.nested_extracted << " nested)";
    std::cout << ".\n";
    return kSuccess;
}

int run_list_files(const std::vector<std::string>& rest) {
    bool as_json = false;
    bool msiexec_layout = false;
    std::string msi_file;
    for (const auto& a : rest) {
        if (a == "--json") as_json = true;
        else if (a == "--layout=msiexec" || a == "--msiexec-layout") msiexec_layout = true;
        else if (msi_file.empty()) msi_file = a;
    }
    if (msi_file.empty()) { show_help("Usage: lessmsi ls [--json] [--layout=msiexec] <msi_name>"); return kInvalidOption; }
    lessmsi::MsiDatabase db;
    std::string err;
    if (!db.open(msi_file, err)) { std::cerr << "Error: " << err << "\n"; return kUnexpectedError; }
    std::vector<lessmsi::MsiFileEntry> files;
    if (!lessmsi::MsiExtractor::load_files(db, files, err, msiexec_layout)) {
        std::cerr << "Error: " << err << "\n";
        return kUnexpectedError;
    }
    std::cout << lessmsi::MsiInspector::format_file_list(files, as_json);
    return kSuccess;
}

int run_list(const std::vector<std::string>& rest) {
    std::string table_name;
    std::string msi_file;
    bool as_json = false;
    for (size_t i = 0; i < rest.size(); ++i) {
        const std::string& a = rest[i];
        if (a == "--json") {
            as_json = true;
        } else if ((a == "-t" || a == "--table" || a == "/t") && i + 1 < rest.size()) {
            table_name = rest[++i];
        } else if (a.rfind("-t=", 0) == 0 || a.rfind("-t:", 0) == 0) {
            table_name = a.substr(3);
        } else if (a.rfind("--table=", 0) == 0) {
            table_name = a.substr(8);
        } else if (msi_file.empty()) {
            msi_file = a;
        }
    }
    if (msi_file.empty()) { show_help("You must specify the msi file to list from."); return kInvalidOption; }
    if (table_name.empty()) { show_help("You must specify the table name to list with -t <TableName>."); return kInvalidOption; }

    lessmsi::MsiDatabase db;
    std::string err;
    if (!db.open(msi_file, err)) { std::cerr << "Error: " << err << "\n"; return kUnexpectedError; }
    lessmsi::MsiTable tbl;
    if (!db.read_table(table_name, tbl, err)) { std::cerr << "Error: " << err << "\n"; return kUnexpectedError; }
    std::cout << (as_json ? tbl.to_json() : tbl.to_csv());
    return kSuccess;
}

int run_dump_tables(const std::vector<std::string>& rest) {
    bool as_json = false;
    std::vector<std::string> pos;
    for (const auto& a : rest) {
        if (a == "--json") as_json = true;
        else pos.push_back(a);
    }
    if (pos.size() < 2) {
        show_help("Usage: lessmsi dump-tables [--json] <msi_name> <out_dir>");
        return kInvalidOption;
    }
    lessmsi::MsiDatabase db;
    std::string err;
    if (!db.open(pos[0], err)) { std::cerr << "Error: " << err << "\n"; return kUnexpectedError; }
    int count = 0;
    if (!lessmsi::MsiInspector::dump_all_tables(db, pos[1], as_json, count, err)) {
        std::cerr << "Error: " << err << "\n";
        return kUnexpectedError;
    }
    std::cout << "Dumped " << count << " table(s) to '" << pos[1] << "'.\n";
    return kSuccess;
}

int run_reg_export(const std::vector<std::string>& rest) {
    bool expand = true;
    std::vector<std::string> pos;
    for (const auto& a : rest) {
        if (a == "--no-expand") expand = false;
        else pos.push_back(a);
    }
    if (pos.empty()) { show_help("Usage: lessmsi reg <msi_name> [out.reg] [--no-expand]"); return kInvalidOption; }
    lessmsi::MsiDatabase db;
    std::string err;
    if (!db.open(pos[0], err)) { std::cerr << "Error: " << err << "\n"; return kUnexpectedError; }
    std::string reg = lessmsi::MsiInspector::export_registry_reg(db, expand);
    if (pos.size() >= 2) {
        if (!lessmsi::write_file_long(pos[1], reinterpret_cast<const uint8_t*>(reg.data()), reg.size(), 0, 0, 0, err)) {
            std::cerr << "Error: " << err << "\n";
            return kUnexpectedError;
        }
        std::cout << "Exported Registry table to '" << pos[1] << "'.\n";
    } else {
        std::cout << reg;
    }
    return kSuccess;
}

int run_audit(const std::vector<std::string>& rest) {
    bool as_json = false;
    std::string scripts_dir;
    std::string msi_file;
    for (size_t i = 0; i < rest.size(); ++i) {
        if (rest[i] == "--json") as_json = true;
        else if (rest[i] == "--extract-scripts" && i + 1 < rest.size()) scripts_dir = rest[++i];
        else if (msi_file.empty()) msi_file = rest[i];
    }
    if (msi_file.empty()) { show_help("Usage: lessmsi audit [--json] [--extract-scripts <dir>] <msi_name>"); return kInvalidOption; }
    lessmsi::MsiDatabase db;
    std::string err;
    if (!db.open(msi_file, err)) { std::cerr << "Error: " << err << "\n"; return kUnexpectedError; }
    auto rep = lessmsi::MsiInspector::audit(db, scripts_dir);
    std::cout << (as_json ? rep.to_json() : rep.to_text());
    return kSuccess;
}

int run_diff(const std::vector<std::string>& rest) {
    bool as_json = false;
    bool hash_files = false;
    std::vector<std::string> pos;
    for (const auto& a : rest) {
        if (a == "--json") as_json = true;
        else if (a == "--hash") hash_files = true;
        else pos.push_back(a);
    }
    if (pos.size() < 2) { show_help("Usage: lessmsi diff [--json] [--hash] <a.msi> <b.msi>"); return kInvalidOption; }
    lessmsi::MsiDatabase dba, dbb;
    std::string err;
    if (!dba.open(pos[0], err)) { std::cerr << "Error opening A: " << err << "\n"; return kUnexpectedError; }
    if (!dbb.open(pos[1], err)) { std::cerr << "Error opening B: " << err << "\n"; return kUnexpectedError; }
    auto rep = lessmsi::MsiInspector::diff(dba, dbb, hash_files);
    std::cout << (as_json ? rep.to_json() : rep.to_text());
    return kSuccess;
}

int run_test(const std::vector<std::string>& rest) {
    bool as_json = false;
    int threads = 0;
    std::string msi_file;
    for (size_t i = 0; i < rest.size(); ++i) {
        if (rest[i] == "--json") as_json = true;
        else if ((rest[i] == "--threads" || rest[i] == "-j") && i + 1 < rest.size()) {
            try { threads = std::stoi(rest[++i]); } catch (...) {}
        } else if (msi_file.empty()) {
            msi_file = rest[i];
        }
    }
    if (msi_file.empty()) { show_help("Usage: lessmsi test [--json] [--threads N] <msi_name>"); return kInvalidOption; }
    lessmsi::MsiDatabase db;
    std::string err;
    if (!db.open(msi_file, err)) { std::cerr << "Error: " << err << "\n"; return kUnexpectedError; }
    auto vr = lessmsi::MsiExtractor::verify_integrity(db, threads);
    std::cout << lessmsi::MsiInspector::format_verify_result(vr, as_json);
    return vr.success ? kSuccess : kUnexpectedError;
}

int run_mst(const std::vector<std::string>& rest) {
    bool as_json = false;
    std::string path;
    for (const auto& a : rest) {
        if (a == "--json") as_json = true;
        else if (path.empty()) path = a;
    }
    if (path.empty()) { show_help("Usage: lessmsi mst [--json] <file.mst|patch.msp>"); return kInvalidOption; }
    lessmsi::MsiDatabase db;
    std::string err;
    if (!db.open(path, err)) { std::cerr << "Error: " << err << "\n"; return kUnexpectedError; }
    auto rep = lessmsi::MsiInspector::inspect_transforms(db);
    std::cout << (as_json ? rep.to_json() : rep.to_text());
    return kSuccess;
}

int run_version(const std::vector<std::string>& rest) {
    bool as_json = false;
    std::string msi;
    for (const auto& a : rest) {
        if (a == "--json") as_json = true;
        else if (msi.empty()) msi = a;
    }
    if (msi.empty()) { show_help("You must specify an msi filename."); return kInvalidOption; }
    lessmsi::MsiDatabase db;
    std::string err;
    if (!db.open(msi, err)) { std::cerr << "Error: " << err << "\n"; return kUnexpectedError; }
    std::string ver;
    bool found = db.get_version(ver);
    if (as_json) {
        std::cout << "{\"file\": " << lessmsi::json_quote(msi)
                  << ", \"version\": " << (found ? lessmsi::json_quote(ver) : "null") << "}\n";
    } else {
        std::cout << (found ? ver : "Version not found!") << "\n";
    }
    return kSuccess;
}

int run_summary(const std::vector<std::string>& rest) {
    bool as_json = false;
    std::string msi;
    for (const auto& a : rest) {
        if (a == "--json") as_json = true;
        else if (msi.empty()) msi = a;
    }
    if (msi.empty()) { show_help("You must specify an msi filename."); return kInvalidOption; }
    lessmsi::MsiDatabase db;
    std::string err;
    if (!db.open(msi, err)) { std::cerr << "Error: " << err << "\n"; return kUnexpectedError; }
    lessmsi::SummaryInfo info;
    if (!db.summary_info(info, err)) { std::cerr << "Error: " << err << "\n"; return kUnexpectedError; }
    if (as_json) {
        std::string ver;
        db.get_version(ver);
        std::cout << lessmsi::MsiInspector::format_summary_json(info, ver);
    } else {
        for (const auto& kv : info.all_properties) std::cout << kv.first << ": " << kv.second << "\n";
    }
    return kSuccess;
}

} // namespace

int main(int argc, char** argv) {
    std::vector<std::string> args;
#ifdef _WIN32
    SetConsoleOutputCP(CP_UTF8);
    SetConsoleCP(CP_UTF8);
    int wargc = 0;
    LPWSTR* wargv = CommandLineToArgvW(GetCommandLineW(), &wargc);
    if (wargv) {
        for (int i = 1; i < wargc; ++i) args.push_back(lessmsi::wstring_to_utf8(wargv[i]));
        LocalFree(wargv);
    } else {
        for (int i = 1; i < argc; ++i) args.emplace_back(argv[i]);
    }
#else
    for (int i = 1; i < argc; ++i) args.emplace_back(argv[i]);
#endif

    if (args.empty()) {
#ifdef _WIN32
        return launch_gui("");
#else
        show_help();
        return kSuccess;
#endif
    }

    std::string cmd = args[0];
    std::vector<std::string> rest(args.begin() + 1, args.end());

    if (cmd == "--version" || cmd == "-V") {
        std::cout << "lessmsi " LESSMSI_VERSION_STRING "\n";
        return kSuccess;
    }
    if (cmd == "h" || cmd == "-h" || cmd == "--help" || cmd == "/?" || cmd == "/h") {
        show_help();
        return kSuccess;
    }
    if (cmd == "x" || cmd == "xo" || cmd == "xfo" || cmd == "xfr" || cmd == "/x") {
        return run_extract(cmd, rest);
    }
    if (cmd == "xb")          return run_extract_binary(rest);
    if (cmd == "ls")          return run_list_files(rest);
    if (cmd == "l")           return run_list(rest);
    if (cmd == "dump-tables") return run_dump_tables(rest);
    if (cmd == "reg")         return run_reg_export(rest);
    if (cmd == "audit")       return run_audit(rest);
    if (cmd == "diff")        return run_diff(rest);
    if (cmd == "test")        return run_test(rest);
    if (cmd == "mst")         return run_mst(rest);
    if (cmd == "v")           return run_version(rest);
    if (cmd == "s")           return run_summary(rest);
    if (cmd == "o")           return launch_gui(rest.empty() ? "" : rest[0]);
    if (cmd == "browse")      return browse_shell_namespace(rest.empty() ? "" : rest[0]);
    if (cmd == "installed") {
        std::string rdir;
        for (size_t i = 0; i < rest.size(); ++i) {
            if (rest[i] == "--receipt-dir" && i + 1 < rest.size()) rdir = rest[++i];
        }
        auto list = lessmsi::MsiDirectInstaller::list_installed(rdir);
        for (const auto& r : list) {
            std::cout << r.product_code << "\t" << r.product_name << "\t" << r.product_version << "\t" << r.install_dir << "\n";
        }
        return kSuccess;
    }
    if (cmd == "install" || cmd == "uninstall") {
        lessmsi::InstallOptions opts;
        std::string target;
        for (size_t i = 0; i < rest.size(); ++i) {
            const auto& a = rest[i];
            if (a == "--per-user" || a == "--no-admin") opts.per_user = true;
            else if (a == "--no-custom-actions") opts.run_custom_actions = false;
            else if (a == "--dry-run") opts.dry_run = true;
            else if (a == "-q" || a == "--quiet") opts.quiet = true;
            else if (a == "--portable-install" && i + 1 < rest.size()) { opts.portable_install = true; opts.portable_root = rest[++i]; }
            else if (a == "--receipt-dir" && i + 1 < rest.size()) opts.receipt_dir_override = rest[++i];
            else if (a == "--log" && i + 1 < rest.size()) opts.log_file = rest[++i];
            else if (a.find('=') != std::string::npos) {
                auto eq = a.find('=');
                opts.properties[a.substr(0, eq)] = a.substr(eq + 1);
            } else if (target.empty()) {
                target = a;
            }
        }
        if (target.empty()) { show_help("Usage: lessmsi " + cmd + " <package.msi | {ProductCode}> [options]"); return kInvalidOption; }
        if (!opts.quiet) opts.log_cb = [](const std::string& l) { std::cout << l << "\n"; };
        if (cmd == "install") {
            auto r = lessmsi::MsiDirectInstaller::install(target, opts);
            if (!r.success) { std::cerr << "Install error (" << r.msi_exit_code << "): " << r.fatal_error << "\n"; return r.msi_exit_code; }
            return kSuccess;
        } else {
            auto r = lessmsi::MsiDirectInstaller::uninstall(target, opts);
            if (!r.success) { std::cerr << "Uninstall error (" << r.msi_exit_code << "): " << r.fatal_error << "\n"; return r.msi_exit_code; }
            return kSuccess;
        }
    }

    if (cmd == "patch-uac") {
        if (rest.size() < 2) { show_help("Usage: lessmsi patch-uac <in.msi> <out.msi>"); return kInvalidOption; }
        int patched = 0; std::string err;
        if (!lessmsi::MsiEditor::patch_no_impersonate(rest[0], rest[1], patched, err)) {
            std::cerr << "Error: " << err << "\n"; return kUnexpectedError;
        }
        std::cout << "Patched " << patched << " CustomAction row(s) -> '" << rest[1] << "'.\n";
        return kSuccess;
    }
    if (cmd == "set-prop") {
        if (rest.size() < 4) { show_help("Usage: lessmsi set-prop <in.msi> <out.msi> <Name> <Value>"); return kInvalidOption; }
        std::string err;
        if (!lessmsi::MsiEditor::set_property(rest[0], rest[1], rest[2], rest[3], err)) {
            std::cerr << "Error: " << err << "\n"; return kUnexpectedError;
        }
        std::cout << "Set Property '" << rest[2] << "' = '" << rest[3] << "' -> '" << rest[1] << "'.\n";
        return kSuccess;
    }
    if (cmd == "replace-file") {
        if (rest.size() < 4) { show_help("Usage: lessmsi replace-file <in.msi> <out.msi> <target_file> <replacement_path>"); return kInvalidOption; }
        std::string err;
        if (!lessmsi::MsiEditor::replace_file(rest[0], rest[1], rest[2], rest[3], err)) {
            std::cerr << "Error: " << err << "\n"; return kUnexpectedError;
        }
        std::cout << "Replaced '" << rest[2] << "' -> '" << rest[1] << "'.\n";
        return kSuccess;
    }
    if (cmd == "recompress") {
        if (rest.size() < 2) { show_help("Usage: lessmsi recompress <in.msi> <out.msi>"); return kInvalidOption; }
        uint64_t old_sz = 0, new_sz = 0; std::string err;
        if (!lessmsi::MsiEditor::recompress(rest[0], rest[1], old_sz, new_sz, err)) {
            std::cerr << "Error: " << err << "\n"; return kUnexpectedError;
        }
        std::cout << "Recompressed '" << rest[0] << "' (" << old_sz << " -> " << new_sz << " bytes) -> '" << rest[1] << "'.\n";
        return kSuccess;
    }

    show_help("Unrecognized command: " + cmd);
    return kUnrecognizedCommand;
}
