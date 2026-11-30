#include "titanrefs/refs.hpp"
#include <fstream>
#include <iostream>
#include <string>
#include <vector>

namespace {

std::wstring asciiToWide(const std::string& s) {
    std::wstring out;
    out.reserve(s.size());
    for (unsigned char c : s) {
        out.push_back(static_cast<wchar_t>(c));
    }
    return out;
}

std::string wideToAscii(const std::wstring& s) {
    std::string out;
    out.reserve(s.size());
    for (wchar_t c : s) {
        out.push_back((c >= 0 && c <= 0x7F) ? static_cast<char>(c) : '?');
    }
    return out;
}

} // namespace

void printUsage() {
    std::cout << "TitanReFS Check & Scrubber Utility (v3.12 Clean-Room Edition)\n"
              << "Usage: titanrefs_check <target_image_or_drive> [options]\n\n"
              << "Options:\n"
              << "  --repair, /f            Repair damaged VBR, superblocks, or checkpoints from intact copies\n"
              << "  --mkdir <refs_path>     Create a directory inside the mounted ReFS volume\n"
              << "  --put <src> <refs_path> Write a host file into the mounted ReFS volume\n"
              << "  --cat <refs_path>       Output verified raw bytes from the ReFS volume to stdout\n"
              << "  --ls <refs_path>        List directory entries inside the mounted ReFS volume\n\n"
              << "Inspects ReFS VBR boot sectors, superblocks, checkpoints, and audits\n"
              << "integrity streams against silent bit-rot.\n";
}

int main(int argc, char* argv[]) {
    if (argc < 2) {
        printUsage();
        return 1;
    }

    std::string target;
    bool doRepair = false;
    std::string mkdirPath;
    std::string putSrc;
    std::string putDst;
    std::string catPath;
    std::string lsPath;

    for (int i = 1; i < argc; ++i) {
        std::string arg = argv[i];
        if (arg == "--repair" || arg == "/f" || arg == "-r") {
            doRepair = true;
        } else if (arg == "--mkdir" && i + 1 < argc) {
            mkdirPath = argv[++i];
        } else if (arg == "--put" && i + 2 < argc) {
            putSrc = argv[++i];
            putDst = argv[++i];
        } else if (arg == "--cat" && i + 1 < argc) {
            catPath = argv[++i];
        } else if (arg == "--ls" && i + 1 < argc) {
            lsPath = argv[++i];
        } else if (target.empty()) {
            target = arg;
        }
    }

    if (target.empty()) {
        printUsage();
        return 1;
    }

    auto dev = std::make_shared<titanrefs::FileBlockDevice>("RefSDev", target, 4096);
    if (!dev->isOnline()) {
        std::cerr << "[-] Error: Failed to open target block device: " << target << "\n";
        return 1;
    }

    titanrefs::RefsFileSystem fs;
    auto status = fs.mount(dev);
    if (!titanrefs::IsSuccess(status)) {
        if (doRepair) {
            titanrefs::RefsScrubReport repReport{};
            auto repSt = fs.repair(dev, repReport);
            if (!titanrefs::IsSuccess(repSt)) {
                std::cerr << "[-] Mount & repair failed: " << titanrefs::StatusToString(repSt) << "\n";
                return 1;
            }
            status = fs.mount(dev);
        }
        if (!titanrefs::IsSuccess(status)) {
            std::cerr << "[-] Mount failed: " << titanrefs::StatusToString(status) << "\n";
            return 1;
        }
    }

    if (!mkdirPath.empty()) {
        auto st = fs.createDirectory(asciiToWide(mkdirPath));
        fs.unmount();
        if (!titanrefs::IsSuccess(st)) {
            std::cerr << "[-] mkdir failed (" << mkdirPath << "): " << titanrefs::StatusToString(st) << "\n";
            return 1;
        }
        std::cout << "[+] Created ReFS directory: " << mkdirPath << "\n";
        return 0;
    }

    if (!putSrc.empty() && !putDst.empty()) {
        std::ifstream ifs(putSrc, std::ios::binary);
        if (!ifs) {
            std::cerr << "[-] Failed to open host file: " << putSrc << "\n";
            fs.unmount();
            return 1;
        }
        std::vector<uint8_t> bytes((std::istreambuf_iterator<char>(ifs)), std::istreambuf_iterator<char>());
        size_t written = 0;
        auto st = fs.writeFile(asciiToWide(putDst), 0, bytes, written);
        fs.unmount();
        if (!titanrefs::IsSuccess(st) || written != bytes.size()) {
            std::cerr << "[-] writeFile failed (" << putDst << "): " << titanrefs::StatusToString(st) << "\n";
            return 1;
        }
        std::cout << "[+] Wrote " << written << " bytes to ReFS path: " << putDst << "\n";
        return 0;
    }

    if (!catPath.empty()) {
        titanrefs::RefsFileRecord rec{};
        if (!fs.getFileRecord(asciiToWide(catPath), rec)) {
            std::cerr << "[-] File not found: " << catPath << "\n";
            fs.unmount();
            return 1;
        }
        std::vector<uint8_t> out(static_cast<size_t>(rec.size), 0);
        size_t bytesRead = 0;
        auto st = fs.readFile(asciiToWide(catPath), 0, out, bytesRead);
        fs.unmount();
        if (!titanrefs::IsSuccess(st) || bytesRead != out.size()) {
            std::cerr << "[-] readFile failed (" << catPath << "): " << titanrefs::StatusToString(st) << "\n";
            return 1;
        }
        if (!out.empty()) {
            std::cout.write(reinterpret_cast<const char*>(out.data()), static_cast<std::streamsize>(out.size()));
        }
        return std::cout.good() ? 0 : 1;
    }

    if (!lsPath.empty()) {
        std::vector<titanrefs::RefsFileRecord> entries;
        if (!fs.listDirectory(asciiToWide(lsPath), entries)) {
            std::cerr << "[-] Directory not found: " << lsPath << "\n";
            fs.unmount();
            return 1;
        }
        for (const auto& e : entries) {
            std::cout << (e.isDirectory ? "DIR  " : "FILE ")
                      << e.size << "\t" << wideToAscii(e.fileName) << "\n";
        }
        fs.unmount();
        return 0;
    }

    std::cout << "[*] Inspecting device: " << target << "\n";

    titanrefs::REFS_VOLUME_DATA_BUFFER info{};
    fs.getVolumeInformation(info);

    std::cout << "[+] ReFS Volume Mounted Successfully:\n"
              << "    Serial Number:  0x" << std::hex << info.volumeSerialNumber << std::dec << "\n"
              << "    Total Sectors:  " << info.numberSectors << "\n"
              << "    Total Clusters: " << info.totalClusters << "\n"
              << "    Free Clusters:  " << info.freeClusters << "\n"
              << "    Cluster Size:   " << info.bytesPerCluster << " bytes\n"
              << "    Version:        ReFS " << info.majorVersion << "." << info.minorVersion << "\n";

    if (doRepair) {
        std::cout << "[*] Running automated self-healing metadata repair (--repair)...\n";
        titanrefs::RefsScrubReport repairReport{};
        auto repStatus = fs.repair(repairReport);
        std::cout << "    Primary VBR CRC64:         " << (repairReport.primaryVbrValid ? "VALID" : "CORRUPT") << "\n"
                  << "    Backup VBR CRC64:          " << (repairReport.backupVbrValid ? "VALID" : "CORRUPT") << "\n"
                  << "    Primary Superblock (0x1E): " << (repairReport.primarySuperblockValid ? "VALID" : "CORRUPT") << "\n"
                  << "    Backup Superblock 1:       " << (repairReport.backupSuperblock1Valid ? "VALID" : "CORRUPT") << "\n"
                  << "    Backup Superblock 2:       " << (repairReport.backupSuperblock2Valid ? "VALID" : "CORRUPT") << "\n"
                  << "    Primary Checkpoint (0x1F): " << (repairReport.primaryCheckpointValid ? "VALID" : "CORRUPT") << "\n"
                  << "    Secondary Checkpoint:      " << (repairReport.secondaryCheckpointValid ? "VALID" : "CORRUPT") << "\n"
                  << "    Total Errors Remaining:    " << repairReport.totalErrors << "\n";
        fs.unmount();
        if (!titanrefs::IsSuccess(repStatus) || repairReport.totalErrors != 0) {
            std::cerr << "[-] Repair failed or uncorrectable errors remain (" << titanrefs::StatusToString(repStatus) << ").\n";
            return 2;
        }
        std::cout << "[+] Self-Healing Repair Complete: Volume restored and 100% CRC64 verified!\n";
        return 0;
    }

    std::cout << "[*] Running full on-disk CRC64 metadata & data cluster scrubber...\n";
    titanrefs::RefsScrubReport report{};
    auto scrubStatus = fs.scrub(report);
    std::cout << "    Primary VBR CRC64:         " << (report.primaryVbrValid ? "VALID" : "CORRUPT") << "\n"
              << "    Backup VBR CRC64:          " << (report.backupVbrValid ? "VALID" : "CORRUPT") << "\n"
              << "    Primary Superblock (0x1E): " << (report.primarySuperblockValid ? "VALID" : "CORRUPT") << "\n"
              << "    Backup Superblock 1:       " << (report.backupSuperblock1Valid ? "VALID" : "CORRUPT") << "\n"
              << "    Backup Superblock 2:       " << (report.backupSuperblock2Valid ? "VALID" : "CORRUPT") << "\n"
              << "    Primary Checkpoint (0x1F): " << (report.primaryCheckpointValid ? "VALID" : "CORRUPT") << "\n"
              << "    Secondary Checkpoint:      " << (report.secondaryCheckpointValid ? "VALID" : "CORRUPT") << "\n"
              << "    Active Checkpoint SeqNo:   " << report.activeCheckpointSeqNo << "\n"
              << "    Metadata Pages Scanned:    " << report.metadataPagesScanned << " (Errors: " << report.metadataErrors << ")\n"
              << "    Data Clusters Scanned:     " << report.dataClustersScanned << " (Errors: " << report.dataErrors << ")\n";

    if (titanrefs::IsSuccess(scrubStatus) && report.totalErrors == 0) {
        std::cout << "[+] Scrub Result: CLEAN. All on-disk metadata pages and data clusters verified with zero bit-rot!\n";
    } else {
        std::cout << "[!] Scrub Result: " << report.totalErrors << " integrity error(s) detected across "
                  << report.corruptedFiles.size() << " file(s)!\n";
        for (const auto& f : report.corruptedFiles) {
            std::wcout << L"    - " << f << L"\n";
        }
    }

    fs.unmount();
    if (!titanrefs::IsSuccess(scrubStatus) || report.totalErrors != 0) {
        return 2;
    }
    return 0;
}
