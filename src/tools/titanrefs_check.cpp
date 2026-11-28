#include "titanrefs/refs.hpp"
#include <iostream>
#include <string>
#include <vector>

void printUsage() {
    std::cout << "TitanReFS Check & Scrubber Utility (v3.12 Clean-Room Edition)\n"
              << "Usage: titanrefs_check <target_image_or_drive>\n\n"
              << "Inspects ReFS VBR boot sectors, superblocks, checkpoints, and audits\n"
              << "integrity streams against silent bit-rot.\n";
}

int main(int argc, char* argv[]) {
    if (argc < 2) {
        printUsage();
        return 1;
    }

    std::string target = argv[1];
    std::cout << "[*] Inspecting device: " << target << "\n";

    auto dev = std::make_shared<titanrefs::FileBlockDevice>("RefSDev", target, 4096);
    if (!dev->isOnline()) {
        std::cerr << "[-] Error: Failed to open target block device: " << target << "\n";
        return 1;
    }

    titanrefs::RefsFileSystem fs;
    auto status = fs.mount(dev);
    if (!titanrefs::IsSuccess(status)) {
        std::cerr << "[-] Mount failed: " << titanrefs::StatusToString(status) << "\n";
        return 1;
    }

    titanrefs::REFS_VOLUME_DATA_BUFFER info{};
    fs.getVolumeInformation(info);

    std::cout << "[+] ReFS Volume Mounted Successfully:\n"
              << "    Serial Number:  0x" << std::hex << info.volumeSerialNumber << std::dec << "\n"
              << "    Total Sectors:  " << info.numberSectors << "\n"
              << "    Total Clusters: " << info.totalClusters << "\n"
              << "    Free Clusters:  " << info.freeClusters << "\n"
              << "    Cluster Size:   " << info.bytesPerCluster << " bytes\n"
              << "    Version:        ReFS " << info.majorVersion << "." << info.minorVersion << "\n";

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
