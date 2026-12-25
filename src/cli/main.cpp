#include <lessmsi/msi_db.hpp>
#include <lessmsi/msi_extractor.hpp>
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
        "Commands:\n"
        "  x    Extracts all or specified files from <msi_name> (MSI, MSM, or MSP).\n"
        "  xo   Extracts files preserving directories, overwriting existing files.\n"
        "  xfo  Extracts files flat into one folder, overwriting duplicates.\n"
        "  xfr  Extracts files flat into one folder, renaming duplicates (_1, _2, ...).\n"
        "  l    Lists the contents of the specified table as CSV to stdout.\n"
        "       Specify table with -t <TableName> (e.g. lessmsi l -t Property foo.msi).\n"
        "  v    Prints the package version (ProductVersion / ModuleSignature.Version).\n"
        "  s    Prints OLE SummaryInformation metadata for <msi_name>.\n"
        "  o    Opens <msi_name> in the GUI (Windows).\n"
        "  h    Shows this help page.\n"
        "\n"
        "Extraction Options:\n"
        "  -o, --output <dir>       Explicit output directory (alternative to trailing \\ or /).\n"
        "  -c, --continue-on-error  Continue extracting remaining files if a file fails (#116).\n"
        "  --ignore-missing-cabs    Skip missing external CAB files instead of failing (#175).\n"
        "  --regex                  Treat [file_names] filters as regular expressions (#186).\n"
        "                           (Glob wildcards * and ? and relative paths #130 work automatically.)\n"
        "  -q, --quiet              Suppress per-file progress output.\n"
        "  --version                Print LessMSI version (" LESSMSI_VERSION_STRING ").\n"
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
    std::cerr << "GUI ('lessmsi-gui.exe') is only available on Windows. Use CLI commands (x, l, v, s, h) on Linux.\n";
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
        } else if (a == "-q" || a == "--quiet") {
            quiet = true;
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

    // Resolve absolute MSI path and default output dir (matching LessMSI CLI convention)
    std::error_code ec;
    auto abs_msi = std::filesystem::absolute(lessmsi::fs_path_from_utf8(msi_file), ec);
    std::string abs_msi_str = ec ? msi_file : lessmsi::utf8_from_fs_path(abs_msi);

    if (extract_dir.empty()) {
        extract_dir = lessmsi::utf8_from_fs_path(abs_msi.stem());
    }
    auto abs_out = std::filesystem::absolute(lessmsi::fs_path_from_utf8(extract_dir), ec);
    std::string abs_out_str = ec ? extract_dir : lessmsi::utf8_from_fs_path(abs_out);
    while (abs_out_str.size() > 1 && (abs_out_str.back() == '/' || abs_out_str.back() == '\\')) {
        // Keep drive root "C:\" intact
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
        for (const auto& e : res.errors) {
            std::cerr << "  - " << e << "\n";
        }
    }
    if (!res.success) {
        std::cerr << "Error: " << res.fatal_error << "\n";
        return kUnexpectedError;
    }
    return kSuccess;
}

int run_list(const std::vector<std::string>& rest) {
    std::string table_name;
    std::string msi_file;
    for (size_t i = 0; i < rest.size(); ++i) {
        const std::string& a = rest[i];
        if ((a == "-t" || a == "--table" || a == "/t") && i + 1 < rest.size()) {
            table_name = rest[++i];
        } else if (a.rfind("-t=", 0) == 0 || a.rfind("-t:", 0) == 0) {
            table_name = a.substr(3);
        } else if (a.rfind("--table=", 0) == 0) {
            table_name = a.substr(8);
        } else if (msi_file.empty()) {
            msi_file = a;
        }
    }
    if (msi_file.empty()) {
        show_help("You must specify the msi file to list from.");
        return kInvalidOption;
    }
    if (table_name.empty()) {
        show_help("You must specify the table name to list with -t <TableName>.");
        return kInvalidOption;
    }

    lessmsi::MsiDatabase db;
    std::string err;
    if (!db.open(msi_file, err)) {
        std::cerr << "Error: " << err << "\n";
        return kUnexpectedError;
    }
    lessmsi::MsiTable tbl;
    if (!db.read_table(table_name, tbl, err)) {
        std::cerr << "Error: " << err << "\n";
        return kUnexpectedError;
    }
    std::cout << tbl.to_csv();
    return kSuccess;
}

int run_version(const std::vector<std::string>& rest) {
    if (rest.empty()) {
        show_help("You must specify an msi filename.");
        return kInvalidOption;
    }
    lessmsi::MsiDatabase db;
    std::string err;
    if (!db.open(rest[0], err)) {
        std::cerr << "Error: " << err << "\n";
        return kUnexpectedError;
    }
    std::string ver;
    if (db.get_version(ver)) {
        std::cout << ver << "\n";
    } else {
        std::cout << "Version not found!\n";
    }
    return kSuccess;
}

int run_summary(const std::vector<std::string>& rest) {
    if (rest.empty()) {
        show_help("You must specify an msi filename.");
        return kInvalidOption;
    }
    lessmsi::MsiDatabase db;
    std::string err;
    if (!db.open(rest[0], err)) {
        std::cerr << "Error: " << err << "\n";
        return kUnexpectedError;
    }
    lessmsi::SummaryInfo info;
    if (!db.summary_info(info, err)) {
        std::cerr << "Error: " << err << "\n";
        return kUnexpectedError;
    }
    for (const auto& kv : info.all_properties) {
        std::cout << kv.first << ": " << kv.second << "\n";
    }
    return kSuccess;
}

} // namespace

int main(int argc, char** argv) {
    std::vector<std::string> args;
#ifdef _WIN32
    SetConsoleOutputCP(CP_UTF8);
    int wargc = 0;
    LPWSTR* wargv = CommandLineToArgvW(GetCommandLineW(), &wargc);
    if (wargv) {
        for (int i = 1; i < wargc; ++i) {
            args.push_back(lessmsi::wstring_to_utf8(wargv[i]));
        }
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
    if (cmd == "l") {
        return run_list(rest);
    }
    if (cmd == "v") {
        return run_version(rest);
    }
    if (cmd == "s") {
        return run_summary(rest);
    }
    if (cmd == "o") {
        return launch_gui(rest.empty() ? "" : rest[0]);
    }

    show_help("Unrecognized command: " + cmd);
    return kUnrecognizedCommand;
}
