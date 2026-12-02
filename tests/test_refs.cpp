#include "titanrefs/refs.hpp"
#include "titanrefs/compression.hpp"
#include "titanrefs/ipc.hpp"
#ifdef _WIN32
#include "titanrefs/winfsp_bridge.hpp"
#endif
#include <iostream>
#include <cassert>
#include <cstdlib>
#include <vector>
#include <string>
#include <cstring>
#include <climits>
#include <filesystem>
#include <functional>

#define ASSERT_TRUE(cond, msg) \
    do { \
        if (!(cond)) { \
            std::cerr << "[FAIL] " << msg << " (" << __FILE__ << ":" << __LINE__ << ")\n"; \
            std::exit(1); \
        } \
    } while (0)

#define ASSERT_FALSE(cond, msg) ASSERT_TRUE(!(cond), msg)

#define ASSERT_EQ(a, b, msg) \
    do { \
        if ((a) != (b)) { \
            std::cerr << "[FAIL] " << msg << " (" << #a << " != " << #b << ") at " << __FILE__ << ":" << __LINE__ << "\n"; \
            std::exit(1); \
        } \
    } while (0)

namespace {

std::string makeTempImagePath(const std::string& stem) {
    auto dir = std::filesystem::temp_directory_path();
    auto full = dir / (stem + ".img");
    std::error_code ec;
    std::filesystem::remove(full, ec);
    return full.string();
}

void removeTempImage(const std::string& p) {
    std::error_code ec;
    std::filesystem::remove(p, ec);
}

} // namespace

void Test_CRC32C_Castagnoli() {
    std::cout << "[*] Running Test_CRC32C_Castagnoli...\n";
    std::vector<uint8_t> zeros(32, 0);
    uint32_t c1 = titanrefs::Crc32c::Compute(zeros);
    ASSERT_TRUE(c1 != 0, "CRC32C of 32 zeros must not be zero");

    const char* str = "123456789";
    uint32_t c2 = titanrefs::Crc32c::Compute(str, std::strlen(str));
    ASSERT_EQ(c2, 0xE3069283u, "Castagnoli CRC32C test vector mismatch");
    std::cout << "    [PASS] Castagnoli CRC32C verified with RFC 3720 test vector (0xE3069283)\n";
}

void Test_ReFS_Format_And_Mount() {
    std::cout << "[*] Running Test_ReFS_Format_And_Mount...\n";
    auto dev = std::make_shared<titanrefs::MemoryBlockDevice>("RamDisk", 16384, 4096); // 64 MiB
    titanrefs::RefsFileSystem fs;

    auto st = fs.format(*dev, 65536, L"TEST_REFS");
    ASSERT_TRUE(titanrefs::IsSuccess(st), "Formatting must succeed");

    titanrefs::REFS_VOLUME_DATA_BUFFER info{};
    st = fs.getVolumeInformation(info);
    ASSERT_TRUE(titanrefs::IsSuccess(st), "Querying volume info must succeed");
    ASSERT_EQ(info.bytesPerSector, 4096u, "Sector size must be 4096");
    ASSERT_EQ(info.bytesPerCluster, 65536u, "Cluster size must be 65536");
    ASSERT_EQ(info.majorVersion, 3, "Major version must be 3");
    ASSERT_TRUE(info.freeClusters > 900 && info.freeClusters < info.totalClusters,
                "Free clusters must reflect real on-disk allocator bitmap");

    fs.unmount();
    ASSERT_TRUE(!fs.isMounted(), "Volume must be unmounted");

    st = fs.mount(dev);
    ASSERT_TRUE(titanrefs::IsSuccess(st), "Re-mounting formatted volume must succeed");
    ASSERT_TRUE(fs.getVolumeLabel() == L"TEST_REFS", "Remounted volume label must persist from disk");
    std::cout << "    [PASS] ReFS volume formatted and remounted successfully\n";
}

void Test_ReFS_File_IO_And_IntegrityStreams() {
    std::cout << "[*] Running Test_ReFS_File_IO_And_IntegrityStreams...\n";
    auto dev = std::make_shared<titanrefs::MemoryBlockDevice>("RamDisk", 16384, 4096);
    titanrefs::RefsFileSystem fs;
    ASSERT_TRUE(titanrefs::IsSuccess(fs.format(*dev, 65536, L"INTEGRITY_TEST")), "format must succeed");

    auto st = fs.createFile(L"\\test_data.bin", titanrefs::FILE_ATTR_ARCHIVE | titanrefs::FILE_ATTR_INTEGRITY_STREAM, 0);
    ASSERT_TRUE(titanrefs::IsSuccess(st), "createFile must succeed");

    std::vector<uint8_t> payload = {0xDE, 0xAD, 0xBE, 0xEF, 0x01, 0x02, 0x03, 0x04};
    size_t written = 0;
    st = fs.writeFile(L"\\test_data.bin", 0, payload, written);
    ASSERT_TRUE(titanrefs::IsSuccess(st), "writeFile must succeed");
    ASSERT_EQ(written, payload.size(), "Written size must match payload size");

    std::vector<uint8_t> readBuf(payload.size());
    size_t bytesRead = 0;
    st = fs.readFile(L"\\test_data.bin", 0, readBuf, bytesRead);
    ASSERT_TRUE(titanrefs::IsSuccess(st), "readFile must succeed");
    ASSERT_EQ(bytesRead, payload.size(), "Read size must match payload size");
    ASSERT_TRUE(std::memcmp(readBuf.data(), payload.data(), payload.size()) == 0, "Data read must match data written");

    // Inject real on-disk bit-rot corruption directly on IBlockDevice
    st = fs.corruptFileData(L"\\test_data.bin", 2);
    ASSERT_TRUE(titanrefs::IsSuccess(st), "corruptFileData must succeed");

    st = fs.readFile(L"\\test_data.bin", 0, readBuf, bytesRead);
    ASSERT_EQ(st, titanrefs::Status::DataChecksumError, "readFile must detect bit-rot and return STATUS_DATA_CHECKSUM_ERROR");

    std::vector<std::wstring> corrupted;
    fs.scrubIntegrityStreams(corrupted);
    ASSERT_EQ(corrupted.size(), 1u, "Scrubber must report exactly 1 corrupted file");
    ASSERT_TRUE(corrupted[0] == L"\\test_data.bin", "Corrupted filename must match");
    std::cout << "    [PASS] Integrity streams and real on-disk bit-rot detection verified\n";
}

void Test_ReFS_Block_Cloning() {
    std::cout << "[*] Running Test_ReFS_Block_Cloning...\n";
    auto dev = std::make_shared<titanrefs::MemoryBlockDevice>("RamDisk", 16384, 4096);
    titanrefs::RefsFileSystem fs;
    ASSERT_TRUE(titanrefs::IsSuccess(fs.format(*dev, 65536, L"CLONE_TEST")), "format must succeed");

    std::vector<uint8_t> sourceData(4096, 0xAA);
    size_t written = 0;
    ASSERT_TRUE(titanrefs::IsSuccess(fs.writeFile(L"\\source_vm.vhdx", 0, sourceData, written)), "write source");

    ASSERT_TRUE(titanrefs::IsSuccess(fs.createFile(L"\\clone_vm.vhdx", titanrefs::FILE_ATTR_ARCHIVE, 0)), "create clone");

    auto st = fs.duplicateExtents(L"\\source_vm.vhdx", 0, L"\\clone_vm.vhdx", 0, 4096);
    ASSERT_TRUE(titanrefs::IsSuccess(st), "duplicateExtents must succeed");

    std::vector<uint8_t> cloneData(4096, 0);
    size_t bytesRead = 0;
    ASSERT_TRUE(titanrefs::IsSuccess(fs.readFile(L"\\clone_vm.vhdx", 0, cloneData, bytesRead)), "read clone");
    ASSERT_EQ(bytesRead, 4096u, "Cloned file must read 4096 bytes");
    ASSERT_TRUE(std::memcmp(cloneData.data(), sourceData.data(), 4096) == 0, "Cloned data must match source data exactly");
    std::cout << "    [PASS] Block Cloning (FSCTL_DUPLICATE_EXTENTS_TO_FILE) verified\n";
}

void Test_ReFS_Directory_Lifecycle() {
    std::cout << "[*] Running Test_ReFS_Directory_Lifecycle...\n";
    auto dev = std::make_shared<titanrefs::MemoryBlockDevice>("RamDisk", 16384, 4096);
    titanrefs::RefsFileSystem fs;
    ASSERT_TRUE(titanrefs::IsSuccess(fs.format(*dev, 65536, L"DIR_TEST")), "format must succeed");

    auto st = fs.createDirectory(L"\\Storage");
    ASSERT_TRUE(titanrefs::IsSuccess(st), "createDirectory must succeed");

    st = fs.createFile(L"\\Storage\\doc.txt", titanrefs::FILE_ATTR_ARCHIVE, 0);
    ASSERT_TRUE(titanrefs::IsSuccess(st), "createFile inside directory must succeed");

    st = fs.removeDirectory(L"\\Storage");
    ASSERT_EQ(st, titanrefs::Status::DirectoryNotEmpty, "removeDirectory on non-empty directory must fail");

    st = fs.removeDirectoryRecursive(L"\\Storage");
    ASSERT_TRUE(titanrefs::IsSuccess(st), "removeDirectoryRecursive must succeed");

    size_t readBytes = 0;
    std::vector<uint8_t> buf(16);
    st = fs.readFile(L"\\Storage\\doc.txt", 0, buf, readBytes);
    ASSERT_EQ(st, titanrefs::Status::NoSuchFile, "File inside deleted directory tree must be gone");
    std::cout << "    [PASS] Directory lifecycle and recursive removal verified\n";
}

void Test_ReFS_Extended_File_Ops() {
    std::cout << "[*] Running Test_ReFS_Extended_File_Ops...\n";
    auto dev = std::make_shared<titanrefs::MemoryBlockDevice>("RamDisk", 16384, 4096);
    titanrefs::RefsFileSystem fs;
    ASSERT_TRUE(titanrefs::IsSuccess(fs.format(*dev, 65536, L"EXT_TEST")), "format must succeed");

    ASSERT_TRUE(titanrefs::IsSuccess(fs.createDirectory(L"\\FolderA")), "create FolderA");
    ASSERT_TRUE(titanrefs::IsSuccess(fs.createFile(L"\\FolderA\\original.txt", titanrefs::FILE_ATTR_ARCHIVE, 128)), "create original.txt");

    std::vector<titanrefs::RefsFileRecord> records;
    ASSERT_TRUE(fs.listDirectory(L"\\FolderA", records), "listDirectory must succeed");
    ASSERT_EQ(records.size(), 1u, "FolderA must have 1 file");

    auto st = fs.renameFile(L"\\FolderA\\original.txt", L"\\FolderA\\renamed.txt", false);
    ASSERT_TRUE(titanrefs::IsSuccess(st), "renameFile must succeed");
    ASSERT_TRUE(fs.fileExists(L"\\FolderA\\renamed.txt"), "renamed.txt must exist");
    ASSERT_FALSE(fs.fileExists(L"\\FolderA\\original.txt"), "original.txt must not exist");

    st = fs.setFileSize(L"\\FolderA\\renamed.txt", 256);
    ASSERT_TRUE(titanrefs::IsSuccess(st), "setFileSize must succeed");
    titanrefs::RefsFileRecord rec;
    ASSERT_TRUE(fs.getFileRecord(L"\\FolderA\\renamed.txt", rec), "getFileRecord must succeed");
    ASSERT_EQ(rec.size, 256u, "file size must be 256");

    st = fs.setFileAttributes(L"\\FolderA\\renamed.txt", titanrefs::FILE_ATTR_READONLY | titanrefs::FILE_ATTR_INTEGRITY_STREAM);
    ASSERT_TRUE(titanrefs::IsSuccess(st), "setFileAttributes must succeed");
    ASSERT_TRUE(fs.getFileRecord(L"\\FolderA\\renamed.txt", rec), "getFileRecord must succeed");
    ASSERT_TRUE(rec.integrityStream, "integrity stream must be enabled");

    std::cout << "    [PASS] Extended operations (list, rename, resize, attributes) verified\n";
}

void Test_Compression_LZ4_And_RLE() {
    std::cout << "[*] Running Test_Compression_LZ4_And_RLE...\n";
    std::vector<uint8_t> zeros(65536, 0);
    std::vector<uint8_t> rleCompressed;
    size_t rleSz = titanrefs::CompressionEngine::CompressRLE(zeros, rleCompressed);
    ASSERT_EQ(rleSz, 9u, "All-zero RLE block must compress to 9 bytes");

    std::vector<uint8_t> rleDecomp(65536, 0xFF);
    bool ok = titanrefs::CompressionEngine::DecompressRLE(rleCompressed, rleDecomp);
    ASSERT_TRUE(ok, "RLE decompression must succeed");
    ASSERT_TRUE(titanrefs::CompressionEngine::IsAllZero(rleDecomp), "Decompressed RLE block must be all zeros");

    std::string sample = "TitanReFS clean-room native ReFS v3.12 filesystem engine for Windows NT! ";
    std::vector<uint8_t> uncompressed;
    for (int i = 0; i < 200; ++i) {
        uncompressed.insert(uncompressed.end(), sample.begin(), sample.end());
    }

    std::vector<uint8_t> lz4Compressed;
    size_t cSz = titanrefs::CompressionEngine::CompressLZ4(uncompressed, lz4Compressed);
    ASSERT_TRUE(cSz > 0 && cSz < uncompressed.size() / 5, "LZ4 compression on repetitive data must achieve >80% reduction");

    std::vector<uint8_t> lz4Decomp(uncompressed.size(), 0);
    ok = titanrefs::CompressionEngine::DecompressLZ4(lz4Compressed, lz4Decomp);
    ASSERT_TRUE(ok, "LZ4 decompression must succeed");
    ASSERT_TRUE(lz4Decomp == uncompressed, "Decompressed data must match original uncompressed data exactly");

    std::cout << "    [PASS] Clean-room LZ4 and RLE compression verified\n";
}

void Test_Hardening_Regressions() {
    std::cout << "[*] Running Test_Hardening_Regressions...\n";

    // 1. LZ4 tiny inputs (< 12 bytes) & crafted invalid back-reference offsets
    for (size_t sz = 0; sz <= 16; ++sz) {
        std::vector<uint8_t> raw;
        raw.reserve(sz);
        for (size_t i = 0; i < sz; ++i) raw.push_back(static_cast<uint8_t>('A' + i));
        std::vector<uint8_t> comp;
        titanrefs::CompressionEngine::CompressLZ4(raw, comp);
        std::vector<uint8_t> decomp(sz, 0xCC);
        ASSERT_TRUE(titanrefs::CompressionEngine::DecompressLZ4(comp, decomp), "LZ4 tiny round-trip must succeed");
        ASSERT_TRUE(decomp == raw, "LZ4 tiny data must match");
    }
    {
        std::vector<uint8_t> badZeroOff = {0x10, 'X', 0x00, 0x00};
        std::vector<uint8_t> out(16, 0);
        ASSERT_FALSE(titanrefs::CompressionEngine::DecompressLZ4(badZeroOff, out), "LZ4 offset==0 must fail");

        std::vector<uint8_t> badBigOff = {0x10, 'X', 0x32, 0x00};
        ASSERT_FALSE(titanrefs::CompressionEngine::DecompressLZ4(badBigOff, out), "LZ4 offset > written must fail");
    }

    // 2. IPC 1 MiB payload cap rejection
    {
        std::string huge(titanrefs::MAX_IPC_PAYLOAD_SIZE + 1, 'Z');
        std::string resp;
        int rc = titanrefs::IpcClient::send(titanrefs::IpcCmdPing, huge, resp, 10);
        ASSERT_EQ(rc, -1, "IPC client must reject >1 MiB payload");
    }

    // 3. ReFS mount() division-by-zero & bad geometry guards
    {
        auto tinyBlockDev = std::make_shared<titanrefs::MemoryBlockDevice>("TinyBlk", 1024, 256);
        titanrefs::RefsFileSystem fsBad;
        ASSERT_EQ(fsBad.mount(tinyBlockDev), titanrefs::Status::InvalidParameter, "mount must reject blockSize < 512");

        auto dev = std::make_shared<titanrefs::MemoryBlockDevice>("ZeroGeom", 16384, 4096);
        titanrefs::RefsFileSystem fs;
        ASSERT_TRUE(titanrefs::IsSuccess(fs.format(*dev, 65536, L"GEOM_TEST")), "format must succeed");
        fs.unmount();

        auto& raw = dev->getRawStorage();
        titanrefs::RefsBootSector boot{};
        std::memcpy(&boot, raw.data(), sizeof(boot));
        boot.sectorsPerCluster = 0;
        std::memcpy(raw.data(), &boot, sizeof(boot));
        ASSERT_EQ(fs.mount(dev), titanrefs::Status::CorruptVolume, "mount must reject sectorsPerCluster == 0");

        boot.sectorsPerCluster = 16;
        boot.bytesPerSector = 0;
        std::memcpy(raw.data(), &boot, sizeof(boot));
        ASSERT_EQ(fs.mount(dev), titanrefs::Status::CorruptVolume, "mount must reject bytesPerSector == 0");
    }

    // 4. Full-page Superblock (0x1E + backups) & Dual Checkpoint CRC64 verification
    {
        auto dev = std::make_shared<titanrefs::MemoryBlockDevice>("CsumDisk", 16384, 4096);
        titanrefs::RefsFileSystem fs;
        ASSERT_TRUE(titanrefs::IsSuccess(fs.format(*dev, 65536, L"CSUM_TEST")), "format must succeed");
        fs.unmount();

        auto& raw = dev->getRawStorage();
        titanrefs::RefsBootSector boot{};
        std::memcpy(&boot, raw.data(), sizeof(boot));
        const uint64_t sb1Off = boot.superblockLba1 * 4096ULL;
        const uint64_t sb2Off = boot.superblockLba2 * 4096ULL;
        const uint64_t sb3Off = boot.superblockLba3 * 4096ULL;

        titanrefs::RefsSuperblock sb{};
        std::memcpy(&sb, raw.data() + sb1Off, sizeof(sb));
        const uint64_t ck1Off = sb.primaryCheckpointLcn * 65536ULL;
        const uint64_t ck2Off = sb.secondaryCheckpointLcn * 65536ULL;

        // Corrupt a byte deep inside BOTH primary and secondary checkpoints (byte 2000 inside 16 KiB page!)
        raw[ck1Off + 2000] ^= 0x55;
        raw[ck2Off + 2000] ^= 0x55;
        ASSERT_EQ(fs.mount(dev), titanrefs::Status::DataChecksumError,
                  "mount must detect corruption deep inside both checkpoints via full-page CRC64");

        // Restore secondary checkpoint -> mount must succeed via secondary fallback
        raw[ck2Off + 2000] ^= 0x55;
        ASSERT_TRUE(titanrefs::IsSuccess(fs.mount(dev)), "mount must recover using intact secondary checkpoint");
        bool pSb = false, bSb = false, pCk = false, bCk = false;
        ASSERT_TRUE(titanrefs::IsSuccess(fs.verifyOnDiskMetadata(pSb, bSb, pCk, bCk)), "verifyOnDiskMetadata must pass with healthy backup");
        ASSERT_TRUE(pSb && bSb && !pCk && bCk, "verifyOnDiskMetadata must report corrupt primary checkpoint and healthy secondary");
        fs.unmount();

        // Corrupt byte 2000 deep inside ALL 3 superblocks (Primary 0x1E + Backup 1 + Backup 2)
        raw[sb1Off + 2000] ^= 0xAA;
        raw[sb2Off + 2000] ^= 0xAA;
        raw[sb3Off + 2000] ^= 0xAA;
        ASSERT_EQ(fs.mount(dev), titanrefs::Status::DataChecksumError,
                  "mount must detect corruption deep inside all superblocks via full-page CRC64");
    }

    // 5. writeFile() & duplicateExtents() integer overflows + overlapping same-file memmove clone
    {
        auto dev = std::make_shared<titanrefs::MemoryBlockDevice>("IoDisk", 16384, 4096);
        titanrefs::RefsFileSystem fs;
        ASSERT_TRUE(titanrefs::IsSuccess(fs.format(*dev, 65536, L"IO_TEST")), "format must succeed");

        std::vector<uint8_t> data = {'A', 'B', 'C', 'D', 'E', 'F', 'G', 'H'};
        size_t written = 0;
        ASSERT_EQ(fs.writeFile(L"\\ovf.bin", UINT64_MAX - 2, data, written), titanrefs::Status::InvalidParameter,
                  "writeFile must reject 64-bit offset+size overflow");

        ASSERT_TRUE(titanrefs::IsSuccess(fs.writeFile(L"\\clone.bin", 0, data, written)), "initial write must succeed");
        ASSERT_EQ(fs.duplicateExtents(L"\\clone.bin", 0, L"\\clone.bin", INT64_MAX - 2, 4),
                  titanrefs::Status::InvalidParameter, "duplicateExtents must reject dstOffset+byteCount overflow");
        ASSERT_EQ(fs.duplicateExtents(L"\\clone.bin", INT64_MAX - 2, L"\\clone.bin", 0, 4),
                  titanrefs::Status::InvalidParameter, "duplicateExtents must reject srcOffset+byteCount overflow");

        ASSERT_TRUE(titanrefs::IsSuccess(fs.duplicateExtents(L"\\clone.bin", 0, L"\\clone.bin", 2, 6)),
                    "overlapping same-file duplicateExtents must succeed");
        std::vector<uint8_t> readBack(8, 0);
        size_t nRead = 0;
        ASSERT_TRUE(titanrefs::IsSuccess(fs.readFile(L"\\clone.bin", 0, readBack, nRead)), "readFile after memmove clone must succeed");
        std::string actual(readBack.begin(), readBack.end());
        ASSERT_EQ(actual, std::string("ABABCDEF"), "overlapping duplicateExtents must preserve exact memmove semantics");
    }

    // 6. Directory renameFile() updating subtree + cycle rejection
    {
        auto dev = std::make_shared<titanrefs::MemoryBlockDevice>("RenDisk", 16384, 4096);
        titanrefs::RefsFileSystem fs;
        ASSERT_TRUE(titanrefs::IsSuccess(fs.format(*dev, 65536, L"REN_TEST")), "format must succeed");

        ASSERT_TRUE(titanrefs::IsSuccess(fs.createDirectory(L"\\DirOld")), "create DirOld");
        ASSERT_TRUE(titanrefs::IsSuccess(fs.createDirectory(L"\\DirOld\\Sub")), "create DirOld\\Sub");
        ASSERT_TRUE(titanrefs::IsSuccess(fs.createFile(L"\\DirOld\\Sub\\leaf.txt", titanrefs::FILE_ATTR_ARCHIVE, 16)), "create leaf.txt");

        ASSERT_EQ(fs.renameFile(L"\\DirOld", L"\\DirOld\\Sub\\Cycle", false), titanrefs::Status::InvalidParameter,
                  "renaming directory into its own subtree must fail");
        ASSERT_TRUE(titanrefs::IsSuccess(fs.renameFile(L"\\DirOld", L"\\DirOld", false)), "self-rename must succeed");

        ASSERT_TRUE(titanrefs::IsSuccess(fs.renameFile(L"\\DirOld", L"\\DirNew", false)), "directory rename must succeed");
        std::vector<titanrefs::RefsFileRecord> topList, subList;
        ASSERT_TRUE(fs.listDirectory(L"\\DirNew", topList), "listDirectory on renamed dir must succeed");
        ASSERT_EQ(topList.size(), 1u, "renamed dir must list 1 child (Sub)");
        ASSERT_TRUE(topList[0].fileName == L"\\DirNew\\Sub", "child path must be updated to \\DirNew\\Sub");

        ASSERT_TRUE(fs.listDirectory(L"\\DirNew\\Sub", subList), "listDirectory on nested renamed dir must succeed");
        ASSERT_EQ(subList.size(), 1u, "nested renamed dir must list 1 child (leaf.txt)");
        ASSERT_TRUE(subList[0].fileName == L"\\DirNew\\Sub\\leaf.txt", "nested child path must be updated");
    }

#ifdef _WIN32
    // 7. WinFsp 2.1 ABI, Security Descriptor, Volume Label Clamping, EOF/Write flags, Long Filename ReadDirectory
    {
        size_t sdSize = 0;
        const unsigned char* sd = titanrefs::WinFspMountSession::getDefaultSecurityDescriptor(sdSize);
        ASSERT_EQ(sdSize, 80u, "Default SD must be 80 bytes");
        ASSERT_EQ(sd[0x10], 0x34u, "OffsetDacl must be 0x34 (after Group SID)");
        ASSERT_TRUE(IsValidSecurityDescriptor(const_cast<unsigned char*>(sd)) != FALSE,
                    "Default Security Descriptor must pass Win32 IsValidSecurityDescriptor");

        auto dev = std::make_shared<titanrefs::MemoryBlockDevice>("FspDisk", 16384, 4096);
        auto fs = std::make_shared<titanrefs::RefsFileSystem>();
        ASSERT_TRUE(titanrefs::IsSuccess(fs->format(*dev, 65536, L"THIS_LABEL_IS_MUCH_LONGER_THAN_31_CHARACTERS_LONG")),
                    "format with long label must succeed");

        titanrefs::WinFspMountSession session;
        auto testAddDirInfo = [](titanrefs::FSP_FSCTL_DIR_INFO* dirInfo, PVOID buffer, ULONG length, PULONG pTransferred) -> BOOLEAN {
            if (!pTransferred) return FALSE;
            if (!dirInfo) return TRUE;
            ULONG aligned = (*pTransferred + 7u) & ~7u;
            if (aligned + dirInfo->Size > length) return FALSE;
            std::memcpy(static_cast<uint8_t*>(buffer) + aligned, dirInfo, dirInfo->Size);
            *pTransferred = aligned + dirInfo->Size;
            return TRUE;
        };
        session.attachForTesting(fs, testAddDirInfo);

        titanrefs::FSP_FILE_SYSTEM fakeFs{};
        fakeFs.UserContext = &session;

        titanrefs::FSP_FSCTL_VOLUME_INFO volInfo{};
        ASSERT_EQ(titanrefs::WinFspMountSession::CbGetVolumeInfo(&fakeFs, &volInfo), STATUS_SUCCESS, "CbGetVolumeInfo must succeed");
        ASSERT_EQ(volInfo.VolumeLabelLength, static_cast<UINT16>(31 * sizeof(WCHAR)), "Volume label must clamp to 31 WCHARs");
        ASSERT_EQ(volInfo.VolumeLabel[31], static_cast<WCHAR>(0), "Volume label must remain NUL-terminated");

        PVOID fileCtx = nullptr;
        titanrefs::FSP_FSCTL_FILE_INFO fi{};
        std::wstring fName = L"\\io_test.bin";
        ASSERT_EQ(titanrefs::WinFspMountSession::CbCreate(&fakeFs, fName.data(), 0, 0, FILE_ATTRIBUTE_ARCHIVE, nullptr, 0, &fileCtx, &fi),
                  STATUS_SUCCESS, "CbCreate must succeed");

        const char part1[] = "Hello";
        const char part2[] = "World";
        ULONG xfer = 0;
        ASSERT_EQ(titanrefs::WinFspMountSession::CbWrite(&fakeFs, fileCtx, const_cast<char*>(part1), 0, 5, FALSE, FALSE, &xfer, &fi),
                  STATUS_SUCCESS, "Initial CbWrite must succeed");
        ASSERT_EQ(xfer, 5u, "Initial CbWrite must transfer 5 bytes");

        ASSERT_EQ(titanrefs::WinFspMountSession::CbWrite(&fakeFs, fileCtx, const_cast<char*>(part2), UINT64_MAX, 5, TRUE, FALSE, &xfer, &fi),
                  STATUS_SUCCESS, "WriteToEndOfFile CbWrite must append cleanly");
        ASSERT_EQ(xfer, 5u, "Append must transfer 5 bytes");
        ASSERT_EQ(fi.FileSize, 10u, "FileSize after append must be 10");

        const char part3[] = "1234567890";
        ASSERT_EQ(titanrefs::WinFspMountSession::CbWrite(&fakeFs, fileCtx, const_cast<char*>(part3), 8, 10, FALSE, TRUE, &xfer, &fi),
                  STATUS_SUCCESS, "ConstrainedIo CbWrite must succeed");
        ASSERT_EQ(xfer, 2u, "ConstrainedIo must clamp write to remaining 2 bytes");
        ASSERT_EQ(fi.FileSize, 10u, "ConstrainedIo must not grow FileSize");

        char rbuf[16] = {};
        ASSERT_EQ(titanrefs::WinFspMountSession::CbRead(&fakeFs, fileCtx, rbuf, 10, 16, &xfer),
                  STATUS_END_OF_FILE, "CbRead at EOF must return STATUS_END_OF_FILE");
        titanrefs::WinFspMountSession::CbClose(&fakeFs, fileCtx);

        std::wstring longName = L"\\" + std::wstring(300, L'L') + L".txt";
        ASSERT_TRUE(titanrefs::IsSuccess(fs->createFile(longName, titanrefs::FILE_ATTR_ARCHIVE, 0)), "create long filename must succeed");
        PVOID dirCtx = nullptr;
        std::wstring rootName = L"\\";
        ASSERT_EQ(titanrefs::WinFspMountSession::CbOpen(&fakeFs, rootName.data(), FILE_DIRECTORY_FILE, 0, &dirCtx, &fi),
                  STATUS_SUCCESS, "CbOpen root must succeed");
        std::vector<uint8_t> enumBuf(4096, 0);
        ULONG enumBytes = 0;
        ASSERT_EQ(titanrefs::WinFspMountSession::CbReadDirectory(&fakeFs, dirCtx, nullptr, nullptr, enumBuf.data(), static_cast<ULONG>(enumBuf.size()), &enumBytes),
                  STATUS_SUCCESS, "CbReadDirectory with 304-char name must succeed without overflow");
        ASSERT_TRUE(enumBytes > 600u, "CbReadDirectory must enumerate the 304-char filename");
        titanrefs::WinFspMountSession::CbClose(&fakeFs, dirCtx);
    }
#endif

    std::cout << "    [PASS] All TitanReFS P0/P1 hardening regressions verified\n";
}

// ============================================================================
// NEW Persistent On-Disk ReFS 3.x Verification Tests
// ============================================================================

void Test_OnDisk_VBR_Superblock_Checkpoint_Layout() {
    std::cout << "[*] Running Test_OnDisk_VBR_Superblock_Checkpoint_Layout...\n";

    // 1. Blank unformatted disk MUST fail mount() and MUST NOT be silently auto-formatted
    {
        auto blankDev = std::make_shared<titanrefs::MemoryBlockDevice>("BlankDisk", 16384, 4096);
        titanrefs::RefsFileSystem fs;
        ASSERT_EQ(fs.mount(blankDev), titanrefs::Status::VolumeNotMounted,
                  "mount() on unformatted blank device must fail with VolumeNotMounted");
        ASSERT_FALSE(fs.isMounted(), "failed mount must leave filesystem unmounted");
        // Verify sector 0 is still all zeros (zero silent auto-format!)
        const auto& raw = blankDev->getRawStorage();
        bool allZero = true;
        for (size_t i = 0; i < 4096; ++i) {
            if (raw[i] != 0) { allZero = false; break; }
        }
        ASSERT_TRUE(allZero, "failed mount() must never write/auto-format raw disk");
    }

    // 2. Verify real on-disk VBR, Backup VBR, Cluster 0x1E Primary Superblock, Backup Superblocks, and Dual Checkpoints
    auto dev = std::make_shared<titanrefs::MemoryBlockDevice>("LayoutDisk", 16384, 4096); // 64 MiB = 1024 clusters
    titanrefs::RefsFileSystem fs;
    ASSERT_TRUE(titanrefs::IsSuccess(fs.format(dev, 65536, L"LAYOUT_REFS")), "format must succeed");

    const auto& raw = dev->getRawStorage();
    // Primary VBR at Sector 0
    titanrefs::RefsBootSector vbr0{};
    std::memcpy(&vbr0, raw.data(), sizeof(vbr0));
    ASSERT_EQ(std::memcmp(vbr0.oemId, "ReFS\0\0\0\0", 8), 0, "Primary VBR OEM ID must be canonical ReFS\\0\\0\\0\\0");
    ASSERT_EQ(vbr0.signature, titanrefs::REFS_BOOT_SIGNATURE, "Primary VBR must have 0xAA55 signature");
    ASSERT_EQ(vbr0.bytesPerSector, 4096u, "VBR bytesPerSector mismatch");
    ASSERT_EQ(vbr0.sectorsPerCluster, 16u, "VBR sectorsPerCluster mismatch");
    ASSERT_EQ(vbr0.totalSectors, 16384ULL, "VBR totalSectors mismatch");
    ASSERT_EQ(vbr0.superblockLba1, titanrefs::REFS_PRIMARY_SUPERBLOCK_LCN * 16ULL, "Primary SB LBA must map to Cluster 0x1E");
    ASSERT_EQ(vbr0.backupVbrLba, 16383ULL, "Backup VBR must be at last sector");
    ASSERT_EQ(vbr0.vbrChecksum, titanrefs::RefsFileSystem::computeVbrChecksum(vbr0), "VBR CRC64 must match");

    // Backup VBR at last sector must be byte-identical to Sector 0
    ASSERT_EQ(std::memcmp(raw.data(), raw.data() + (16383ULL * 4096ULL), 512), 0,
              "Backup VBR at last sector must match Primary VBR at sector 0");

    // Primary Superblock at Cluster 0x1E + Backup Superblocks at totalClusters - 3 and - 2
    const uint64_t sbLcns[3] = {titanrefs::REFS_PRIMARY_SUPERBLOCK_LCN, 1024 - 3, 1024 - 2};
    for (uint64_t lcn : sbLcns) {
        const uint8_t* pagePtr = raw.data() + (lcn * 65536ULL);
        titanrefs::RefsSuperblock sb{};
        std::memcpy(&sb, pagePtr, sizeof(sb));
        ASSERT_EQ(sb.header.signature, titanrefs::REFS_SUPERBLOCK_SIG, "Superblock signature must be SUPB");
        ASSERT_EQ(sb.header.selfLcn, lcn, "Superblock selfLcn must match its physical cluster");
        ASSERT_EQ(sb.header.pageSize, titanrefs::REFS_PAGE_SIZE_64K, "Superblock pageSize must be 16 KiB");
        const uint64_t computed = titanrefs::RefsFileSystem::computePageChecksum(
            std::span<const uint8_t>(pagePtr, sb.header.pageSize));
        ASSERT_EQ(sb.header.checksum, computed, "Superblock full-page CRC64 must match");
    }

    // Dual Checkpoints at Cluster 0x1F and totalClusters - 4
    const uint64_t ckLcns[2] = {titanrefs::REFS_PRIMARY_CHECKPOINT_LCN, 1024 - 4};
    for (uint64_t lcn : ckLcns) {
        const uint8_t* pagePtr = raw.data() + (lcn * 65536ULL);
        titanrefs::RefsCheckpoint ck{};
        std::memcpy(&ck, pagePtr, sizeof(ck));
        ASSERT_EQ(ck.header.signature, titanrefs::REFS_CHECKPOINT_SIG, "Checkpoint signature must be CHKP");
        ASSERT_EQ(ck.header.selfLcn, lcn, "Checkpoint selfLcn must match its slot cluster");
        ASSERT_EQ(ck.seqNo, 1ULL, "Initial formatted checkpoint seqNo must be 1");
        ASSERT_TRUE(ck.objectTableRootLcn >= titanrefs::REFS_FIRST_ALLOCATABLE_LCN, "Object table root must be allocated");
        ASSERT_TRUE(ck.containerTableRootLcn >= titanrefs::REFS_FIRST_ALLOCATABLE_LCN, "Container table root must be allocated");
        ASSERT_TRUE(ck.allocatorBitmapRootLcn >= titanrefs::REFS_FIRST_ALLOCATABLE_LCN, "Allocator bitmap root must be allocated");
        ASSERT_TRUE(ck.rootDirTreeRootLcn >= titanrefs::REFS_FIRST_ALLOCATABLE_LCN, "Root dir tree root must be allocated");
        ASSERT_TRUE(ck.checksumTreeRootLcn >= titanrefs::REFS_FIRST_ALLOCATABLE_LCN, "Checksum tree root must be allocated");
        const uint64_t computed = titanrefs::RefsFileSystem::computePageChecksum(
            std::span<const uint8_t>(pagePtr, ck.header.pageSize));
        ASSERT_EQ(ck.header.checksum, computed, "Checkpoint full-page CRC64 must match");
    }

    titanrefs::RefsScrubReport scrubRep{};
    ASSERT_TRUE(titanrefs::IsSuccess(fs.scrub(scrubRep)), "Newly formatted volume must scrub 100% clean");
    ASSERT_EQ(scrubRep.totalErrors, 0ULL, "Zero scrub errors expected");
    ASSERT_TRUE(scrubRep.metadataPagesScanned >= 12ULL, "Scrub must scan VBRs, SBs, Checkpoints, Allocator, and B+tree roots");
    std::cout << "    [PASS] Real on-disk VBR, Backup VBR, Cluster 0x1E Superblocks, and Dual Checkpoints verified\n";
}

static void runColdRemountScenario(bool useFileBlockDevice) {
    const std::string imgPath = useFileBlockDevice ? makeTempImagePath("titanrefs_cold_remount") : "";

    const std::string smallText = "Small ReFS 3.12 integrity-protected file persisted across cold remount!";
    const std::string movedText = "Moved across directories and verified after complete RefsFileSystem destruction.";
    const std::string deepText = "Deep file inside renamed directory subtree!";

    // Multi-cluster payload > 64 KiB (150 KiB = 3 clusters!)
    std::vector<uint8_t> largePayload(153600);
    for (size_t i = 0; i < largePayload.size(); ++i) {
        largePayload[i] = static_cast<uint8_t>((i * 131u + 23u) & 0xFFu);
    }
    // Cross-cluster overwrite spanning cluster 0 -> cluster 1 boundary [64000 .. 68096)
    std::vector<uint8_t> patchChunk(4096);
    for (size_t i = 0; i < patchChunk.size(); ++i) {
        patchChunk[i] = static_cast<uint8_t>(0xA5u ^ (i & 0xFFu));
    }
    std::vector<uint8_t> expectedLarge = largePayload;
    std::memcpy(expectedLarge.data() + 64000, patchChunk.data(), patchChunk.size());

    // Zero-copy 2-cluster block clone payload (131072 bytes = exactly 2 clusters)
    std::vector<uint8_t> cloneSrcPayload(131072);
    for (size_t i = 0; i < cloneSrcPayload.size(); ++i) {
        cloneSrcPayload[i] = static_cast<uint8_t>((i * 53u + 7u) & 0xFFu);
    }
    std::vector<uint8_t> cloneMutPatch(2048, 0x5Au);
    std::vector<uint8_t> expectedMutatedClone = cloneSrcPayload;
    std::memcpy(expectedMutatedClone.data() + 1024, cloneMutPatch.data(), cloneMutPatch.size());

    // Truncated file payload: 140 KiB -> 5000 bytes
    std::vector<uint8_t> truncOrig(143360);
    for (size_t i = 0; i < truncOrig.size(); ++i) {
        truncOrig[i] = static_cast<uint8_t>((i * 19u + 11u) & 0xFFu);
    }
    std::vector<uint8_t> expectedTrunc(truncOrig.begin(), truncOrig.begin() + 5000);

    std::shared_ptr<titanrefs::MemoryBlockDevice> memDev;
    uint64_t expectedFreeClusters = 0;
    uint64_t expectedSeqNo = 0;
    uint64_t expectedSerial = 0;

    // Session 1: Format + rich mutations + destroy RefsFileSystem completely
    {
        std::shared_ptr<titanrefs::IBlockDevice> dev;
        if (useFileBlockDevice) {
            dev = std::make_shared<titanrefs::FileBlockDevice>("ColdFileDev", imgPath, 4096, 64ULL * 1024ULL * 1024ULL);
            ASSERT_TRUE(dev->isOnline(), "FileBlockDevice must open cleanly");
        } else {
            memDev = std::make_shared<titanrefs::MemoryBlockDevice>("ColdMemDev", 16384, 4096);
            dev = memDev;
        }

        titanrefs::RefsFileSystem fs;
        ASSERT_TRUE(titanrefs::IsSuccess(fs.format(dev, 65536, L"TITAN_PERSIST")), "format must succeed");

        titanrefs::REFS_VOLUME_DATA_BUFFER initialVol{};
        ASSERT_TRUE(titanrefs::IsSuccess(fs.getVolumeInformation(initialVol)), "getVolumeInformation initial");
        expectedSerial = initialVol.volumeSerialNumber;

        // Nested directories
        ASSERT_TRUE(titanrefs::IsSuccess(fs.createDirectory(L"\\Projects")), "mkdir \\Projects");
        ASSERT_TRUE(titanrefs::IsSuccess(fs.createDirectory(L"\\Projects\\2026")), "mkdir \\Projects\\2026");
        ASSERT_TRUE(titanrefs::IsSuccess(fs.createDirectory(L"\\Projects\\2026\\Docs")), "mkdir \\Projects\\2026\\Docs");
        ASSERT_TRUE(titanrefs::IsSuccess(fs.createDirectory(L"\\Archive")), "mkdir \\Archive");
        ASSERT_TRUE(titanrefs::IsSuccess(fs.createDirectory(L"\\OldTree")), "mkdir \\OldTree");
        ASSERT_TRUE(titanrefs::IsSuccess(fs.createDirectory(L"\\OldTree\\Sub")), "mkdir \\OldTree\\Sub");

        size_t written = 0;
        // Small file with custom attributes
        ASSERT_TRUE(titanrefs::IsSuccess(fs.createFile(L"\\Projects\\2026\\Docs\\readme.txt",
                    titanrefs::FILE_ATTR_ARCHIVE | titanrefs::FILE_ATTR_INTEGRITY_STREAM, 0)), "create readme.txt");
        ASSERT_TRUE(titanrefs::IsSuccess(fs.writeFile(L"\\Projects\\2026\\Docs\\readme.txt", 0,
                    std::span<const uint8_t>(reinterpret_cast<const uint8_t*>(smallText.data()), smallText.size()), written)),
                    "write readme.txt");
        ASSERT_TRUE(titanrefs::IsSuccess(fs.setFileAttributes(L"\\Projects\\2026\\Docs\\readme.txt",
                    titanrefs::FILE_ATTR_READONLY | titanrefs::FILE_ATTR_HIDDEN | titanrefs::FILE_ATTR_INTEGRITY_STREAM)),
                    "setFileAttributes readme.txt");

        // Multi-cluster > 64 KiB file + cross-cluster overwrite
        ASSERT_TRUE(titanrefs::IsSuccess(fs.writeFile(L"\\Projects\\2026\\large_blob.bin", 0, largePayload, written)), "write large_blob.bin");
        ASSERT_EQ(written, largePayload.size(), "large write byte count");
        ASSERT_TRUE(titanrefs::IsSuccess(fs.writeFile(L"\\Projects\\2026\\large_blob.bin", 64000, patchChunk, written)), "overwrite cross-cluster");
        ASSERT_EQ(written, patchChunk.size(), "overwrite byte count");

        // File to delete (verify disk clusters reclaimed)
        titanrefs::REFS_VOLUME_DATA_BUFFER beforeDelVol{};
        ASSERT_TRUE(titanrefs::IsSuccess(fs.getVolumeInformation(beforeDelVol)), "vol info before delete_me");
        ASSERT_TRUE(titanrefs::IsSuccess(fs.writeFile(L"\\Projects\\delete_me.bin", 0, largePayload, written)), "write delete_me.bin");
        titanrefs::REFS_VOLUME_DATA_BUFFER withDelVol{};
        ASSERT_TRUE(titanrefs::IsSuccess(fs.getVolumeInformation(withDelVol)), "vol info with delete_me");
        ASSERT_TRUE(withDelVol.freeClusters + 3 <= beforeDelVol.freeClusters, "150 KiB file must consume >= 3 clusters");
        ASSERT_TRUE(titanrefs::IsSuccess(fs.deleteFile(L"\\Projects\\delete_me.bin")), "delete delete_me.bin");
        titanrefs::REFS_VOLUME_DATA_BUFFER afterDelVol{};
        ASSERT_TRUE(titanrefs::IsSuccess(fs.getVolumeInformation(afterDelVol)), "vol info after delete_me");
        ASSERT_EQ(afterDelVol.freeClusters, beforeDelVol.freeClusters, "deleting file must reclaim all 3 disk clusters");

        // Truncated file (140 KiB -> 5000 B must reclaim 2 clusters)
        ASSERT_TRUE(titanrefs::IsSuccess(fs.writeFile(L"\\Projects\\trunc.bin", 0, truncOrig, written)), "write trunc.bin");
        titanrefs::REFS_VOLUME_DATA_BUFFER beforeTruncVol{};
        ASSERT_TRUE(titanrefs::IsSuccess(fs.getVolumeInformation(beforeTruncVol)), "vol info before trunc");
        ASSERT_TRUE(titanrefs::IsSuccess(fs.setFileSize(L"\\Projects\\trunc.bin", 5000)), "truncate trunc.bin");
        titanrefs::REFS_VOLUME_DATA_BUFFER afterTruncVol{};
        ASSERT_TRUE(titanrefs::IsSuccess(fs.getVolumeInformation(afterTruncVol)), "vol info after trunc");
        ASSERT_EQ(afterTruncVol.freeClusters, beforeTruncVol.freeClusters + 2ULL, "truncating 3-cluster file to 1 cluster must free 2 clusters");

        // File rename across directories
        ASSERT_TRUE(titanrefs::IsSuccess(fs.writeFile(L"\\Projects\\temp.txt", 0,
                    std::span<const uint8_t>(reinterpret_cast<const uint8_t*>(movedText.data()), movedText.size()), written)), "write temp.txt");
        ASSERT_TRUE(titanrefs::IsSuccess(fs.renameFile(L"\\Projects\\temp.txt", L"\\Archive\\moved.txt", false)), "rename temp.txt -> moved.txt");

        // Directory subtree rename
        ASSERT_TRUE(titanrefs::IsSuccess(fs.writeFile(L"\\OldTree\\Sub\\deep.txt", 0,
                    std::span<const uint8_t>(reinterpret_cast<const uint8_t*>(deepText.data()), deepText.size()), written)), "write deep.txt");
        ASSERT_TRUE(titanrefs::IsSuccess(fs.renameFile(L"\\OldTree", L"\\NewTree", false)), "rename \\OldTree -> \\NewTree");

        // True zero-copy full-cluster Block Cloning + CoW divergence
        ASSERT_TRUE(titanrefs::IsSuccess(fs.writeFile(L"\\Archive\\base.vhdx", 0, cloneSrcPayload, written)), "write base.vhdx");
        ASSERT_TRUE(titanrefs::IsSuccess(fs.createFile(L"\\Archive\\cloned.vhdx",
                    titanrefs::FILE_ATTR_ARCHIVE | titanrefs::FILE_ATTR_INTEGRITY_STREAM, 0)), "create cloned.vhdx");
        titanrefs::REFS_VOLUME_DATA_BUFFER preCloneVol{};
        ASSERT_TRUE(titanrefs::IsSuccess(fs.getVolumeInformation(preCloneVol)), "vol info before clone");
        ASSERT_TRUE(titanrefs::IsSuccess(fs.duplicateExtents(L"\\Archive\\base.vhdx", 0, L"\\Archive\\cloned.vhdx", 0, 131072)),
                    "full-cluster zero-copy duplicateExtents must succeed");
        titanrefs::REFS_VOLUME_DATA_BUFFER postCloneVol{};
        ASSERT_TRUE(titanrefs::IsSuccess(fs.getVolumeInformation(postCloneVol)), "vol info after zero-copy clone");
        ASSERT_EQ(postCloneVol.freeClusters, preCloneVol.freeClusters,
                  "zero-copy 2-cluster reflink must consume 0 additional data clusters");

        // CoW mutate cluster 0 of cloned.vhdx -> base.vhdx must remain completely untouched!
        ASSERT_TRUE(titanrefs::IsSuccess(fs.writeFile(L"\\Archive\\cloned.vhdx", 1024, cloneMutPatch, written)), "CoW mutate clone");

        titanrefs::REFS_VOLUME_DATA_BUFFER finalVol{};
        ASSERT_TRUE(titanrefs::IsSuccess(fs.getVolumeInformation(finalVol)), "vol info end S1");
        expectedFreeClusters = finalVol.freeClusters;
        expectedSeqNo = fs.getCheckpointSequenceNumber();
        ASSERT_TRUE(expectedSeqNo >= 15ULL, "Checkpoint seqNo must advance monotonically on every mutation");

        fs.unmount();
        // RefsFileSystem (and FileBlockDevice) completely destroyed at scope exit!
    }

    // Session 2: Brand-new cold RefsFileSystem (and freshly reopened FileBlockDevice!)
    {
        std::shared_ptr<titanrefs::IBlockDevice> dev;
        if (useFileBlockDevice) {
            dev = std::make_shared<titanrefs::FileBlockDevice>("ColdFileDevReopen", imgPath, 4096, 0);
            ASSERT_TRUE(dev->isOnline(), "Reopened FileBlockDevice must be online");
        } else {
            dev = memDev;
        }

        titanrefs::RefsFileSystem fs;
        ASSERT_TRUE(titanrefs::IsSuccess(fs.mount(dev)), "Cold remount from disk must succeed");

        titanrefs::REFS_VOLUME_DATA_BUFFER vol{};
        ASSERT_TRUE(titanrefs::IsSuccess(fs.getVolumeInformation(vol)), "getVolumeInformation after remount");
        ASSERT_EQ(vol.volumeSerialNumber, expectedSerial, "Volume serial must persist");
        ASSERT_EQ(vol.freeClusters, expectedFreeClusters, "Free clusters must match exact persisted allocator state");
        ASSERT_EQ(fs.getCheckpointSequenceNumber(), expectedSeqNo, "Checkpoint seqNo must match persisted value");
        ASSERT_TRUE(fs.getVolumeLabel() == L"TITAN_PERSIST", "Volume label must persist across cold remount");

        // Full on-disk CRC64 scrub must pass 100%
        titanrefs::RefsScrubReport scrubRep{};
        ASSERT_TRUE(titanrefs::IsSuccess(fs.scrub(scrubRep)), "Cold-remounted volume must pass full on-disk scrub");
        ASSERT_EQ(scrubRep.totalErrors, 0ULL, "Cold-remounted volume must have 0 scrub errors");
        ASSERT_TRUE(scrubRep.dataClustersScanned >= 8ULL, "Scrub must scan all persisted file data clusters");

        // Verify deleted & old-renamed paths are NOT resurrected
        ASSERT_FALSE(fs.fileExists(L"\\Projects\\delete_me.bin"), "Deleted file must not resurrect after remount");
        ASSERT_FALSE(fs.fileExists(L"\\Projects\\temp.txt"), "Old renamed file path must not exist");
        ASSERT_FALSE(fs.fileExists(L"\\OldTree"), "Old renamed dir must not exist");
        ASSERT_FALSE(fs.fileExists(L"\\OldTree\\Sub\\deep.txt"), "Old subtree path must not exist");

        // Verify small file, attributes & timestamps
        titanrefs::RefsFileRecord rec{};
        ASSERT_TRUE(fs.getFileRecord(L"\\Projects\\2026\\Docs\\readme.txt", rec), "readme.txt must exist");
        ASSERT_EQ(rec.size, smallText.size(), "readme.txt size mismatch");
        ASSERT_EQ(rec.attributes,
                  titanrefs::FILE_ATTR_READONLY | titanrefs::FILE_ATTR_HIDDEN | titanrefs::FILE_ATTR_INTEGRITY_STREAM,
                  "readme.txt attributes must persist");
        ASSERT_TRUE(rec.integrityStream, "readme.txt integrityStream must persist");
        ASSERT_TRUE(rec.creationTime > 0 && rec.lastWriteTime > 0, "readme.txt timestamps must persist");

        std::vector<uint8_t> buf(smallText.size());
        size_t nRead = 0;
        ASSERT_TRUE(titanrefs::IsSuccess(fs.readFile(L"\\Projects\\2026\\Docs\\readme.txt", 0, buf, nRead)), "read readme.txt");
        ASSERT_EQ(std::string(buf.begin(), buf.end()), smallText, "readme.txt bytes mismatch");

        // Verify 150 KiB multi-cluster file + cross-cluster overwrite
        buf.assign(expectedLarge.size(), 0);
        ASSERT_TRUE(titanrefs::IsSuccess(fs.readFile(L"\\Projects\\2026\\large_blob.bin", 0, buf, nRead)), "read large_blob.bin");
        ASSERT_EQ(nRead, expectedLarge.size(), "large_blob.bin size mismatch");
        ASSERT_TRUE(buf == expectedLarge, "150 KiB multi-cluster file bytes mismatch after cold remount");

        // Verify truncated file
        buf.assign(expectedTrunc.size(), 0);
        ASSERT_TRUE(titanrefs::IsSuccess(fs.readFile(L"\\Projects\\trunc.bin", 0, buf, nRead)), "read trunc.bin");
        ASSERT_EQ(nRead, expectedTrunc.size(), "trunc.bin size mismatch");
        ASSERT_TRUE(buf == expectedTrunc, "trunc.bin bytes mismatch");

        // Verify renamed file
        buf.assign(movedText.size(), 0);
        ASSERT_TRUE(titanrefs::IsSuccess(fs.readFile(L"\\Archive\\moved.txt", 0, buf, nRead)), "read moved.txt");
        ASSERT_EQ(std::string(buf.begin(), buf.end()), movedText, "moved.txt bytes mismatch");

        // Verify renamed directory subtree
        buf.assign(deepText.size(), 0);
        ASSERT_TRUE(titanrefs::IsSuccess(fs.readFile(L"\\NewTree\\Sub\\deep.txt", 0, buf, nRead)), "read deep.txt");
        ASSERT_EQ(std::string(buf.begin(), buf.end()), deepText, "deep.txt bytes mismatch");

        // Verify CoW Block Clone isolation after cold remount!
        buf.assign(cloneSrcPayload.size(), 0);
        ASSERT_TRUE(titanrefs::IsSuccess(fs.readFile(L"\\Archive\\base.vhdx", 0, buf, nRead)), "read base.vhdx");
        ASSERT_TRUE(buf == cloneSrcPayload, "base.vhdx must remain completely untouched after clone CoW mutation");

        buf.assign(expectedMutatedClone.size(), 0);
        ASSERT_TRUE(titanrefs::IsSuccess(fs.readFile(L"\\Archive\\cloned.vhdx", 0, buf, nRead)), "read cloned.vhdx");
        ASSERT_TRUE(buf == expectedMutatedClone, "cloned.vhdx must contain CoW-mutated bytes");

        fs.unmount();
    }

    if (useFileBlockDevice) {
        removeTempImage(imgPath);
    }
}

void Test_Cold_Remount_Persistence_MemoryAndFile() {
    std::cout << "[*] Running Test_Cold_Remount_Persistence_MemoryAndFile...\n";
    runColdRemountScenario(false); // MemoryBlockDevice
    runColdRemountScenario(true);  // Real FileBlockDevice
    std::cout << "    [PASS] Cold-remount persistence verified on BOTH MemoryBlockDevice AND real FileBlockDevice\n";
}

void Test_MultiSession_Incremental_Persistence() {
    std::cout << "[*] Running Test_MultiSession_Incremental_Persistence...\n";
    const std::string imgPath = makeTempImagePath("titanrefs_multisession");

    std::vector<uint8_t> alphaPart1(81920);
    for (size_t i = 0; i < alphaPart1.size(); ++i) alphaPart1[i] = static_cast<uint8_t>((i * 7u + 1u) & 0xFFu);
    std::vector<uint8_t> alphaPart2(61440);
    for (size_t i = 0; i < alphaPart2.size(); ++i) alphaPart2[i] = static_cast<uint8_t>((i * 13u + 5u) & 0xFFu);
    std::vector<uint8_t> expectedAlpha = alphaPart1;
    expectedAlpha.insert(expectedAlpha.end(), alphaPart2.begin(), alphaPart2.end());

    std::vector<uint8_t> betaOrig(73728, 0x33);
    std::vector<uint8_t> betaMid(8192, 0xCC);
    std::vector<uint8_t> expectedBeta = betaOrig;
    std::memcpy(expectedBeta.data() + 32768, betaMid.data(), betaMid.size());

    const std::string keepText = "Survived 3 cold remounts and a directory move!";
    const std::string gammaText = "Added in session 3.";

    uint64_t seq1 = 0, seq2 = 0, seq3 = 0;

    // Session 1: Initial format & population
    {
        auto dev = std::make_shared<titanrefs::FileBlockDevice>("MS1", imgPath, 4096, 64ULL * 1024ULL * 1024ULL);
        titanrefs::RefsFileSystem fs;
        ASSERT_TRUE(titanrefs::IsSuccess(fs.format(dev, 65536, L"MULTI_S1")), "S1 format");
        ASSERT_TRUE(titanrefs::IsSuccess(fs.createDirectory(L"\\S1")), "S1 mkdir");
        size_t w = 0;
        ASSERT_TRUE(titanrefs::IsSuccess(fs.writeFile(L"\\S1\\alpha.bin", 0, alphaPart1, w)), "S1 write alpha");
        ASSERT_TRUE(titanrefs::IsSuccess(fs.writeFile(L"\\S1\\keep.txt", 0,
                    std::span<const uint8_t>(reinterpret_cast<const uint8_t*>(keepText.data()), keepText.size()), w)), "S1 write keep");
        std::vector<uint8_t> tempBig(131072, 0xEE);
        ASSERT_TRUE(titanrefs::IsSuccess(fs.writeFile(L"\\S1\\temp_del.bin", 0, tempBig, w)), "S1 write temp_del");
        seq1 = fs.getCheckpointSequenceNumber();
        fs.unmount();
    }

    // Session 2 (Cold Remount #1): Verify S1, append alpha, delete temp_del, create S2/beta
    {
        auto dev = std::make_shared<titanrefs::FileBlockDevice>("MS2", imgPath, 4096, 0);
        titanrefs::RefsFileSystem fs;
        ASSERT_TRUE(titanrefs::IsSuccess(fs.mount(dev)), "S2 cold remount");
        ASSERT_EQ(fs.getCheckpointSequenceNumber(), seq1, "S2 seqNo match");

        std::vector<uint8_t> check(alphaPart1.size());
        size_t r = 0;
        ASSERT_TRUE(titanrefs::IsSuccess(fs.readFile(L"\\S1\\alpha.bin", 0, check, r)), "S2 read alpha");
        ASSERT_TRUE(check == alphaPart1, "S2 alpha bytes match");

        size_t w = 0;
        ASSERT_TRUE(titanrefs::IsSuccess(fs.writeFile(L"\\S1\\alpha.bin", alphaPart1.size(), alphaPart2, w)), "S2 append alpha");
        ASSERT_TRUE(titanrefs::IsSuccess(fs.deleteFile(L"\\S1\\temp_del.bin")), "S2 delete temp_del");
        ASSERT_TRUE(titanrefs::IsSuccess(fs.createDirectory(L"\\S2")), "S2 mkdir \\S2");
        ASSERT_TRUE(titanrefs::IsSuccess(fs.writeFile(L"\\S2\\beta.bin", 0, betaOrig, w)), "S2 write beta");
        seq2 = fs.getCheckpointSequenceNumber();
        ASSERT_TRUE(seq2 > seq1, "S2 seqNo must increase");
        fs.unmount();
    }

    // Session 3 (Cold Remount #2): Rename keep.txt, overwrite middle of beta, update label, add S3/gamma
    {
        auto dev = std::make_shared<titanrefs::FileBlockDevice>("MS3", imgPath, 4096, 0);
        titanrefs::RefsFileSystem fs;
        ASSERT_TRUE(titanrefs::IsSuccess(fs.mount(dev)), "S3 cold remount");
        ASSERT_EQ(fs.getCheckpointSequenceNumber(), seq2, "S3 seqNo match");
        ASSERT_FALSE(fs.fileExists(L"\\S1\\temp_del.bin"), "S3 deleted file must stay gone");

        ASSERT_TRUE(titanrefs::IsSuccess(fs.renameFile(L"\\S1\\keep.txt", L"\\S2\\kept.txt", false)), "S3 rename keep -> kept");
        size_t w = 0;
        ASSERT_TRUE(titanrefs::IsSuccess(fs.writeFile(L"\\S2\\beta.bin", 32768, betaMid, w)), "S3 patch beta");
        ASSERT_TRUE(titanrefs::IsSuccess(fs.createDirectory(L"\\S3")), "S3 mkdir \\S3");
        ASSERT_TRUE(titanrefs::IsSuccess(fs.writeFile(L"\\S3\\gamma.txt", 0,
                    std::span<const uint8_t>(reinterpret_cast<const uint8_t*>(gammaText.data()), gammaText.size()), w)), "S3 write gamma");
        ASSERT_TRUE(titanrefs::IsSuccess(fs.setFileAttributes(L"\\S3\\gamma.txt",
                    titanrefs::FILE_ATTR_SYSTEM | titanrefs::FILE_ATTR_INTEGRITY_STREAM)), "S3 set gamma attrs");
        ASSERT_TRUE(titanrefs::IsSuccess(fs.setVolumeLabel(L"MULTI_S3_FINAL")), "S3 setVolumeLabel");
        seq3 = fs.getCheckpointSequenceNumber();
        ASSERT_TRUE(seq3 > seq2, "S3 seqNo must increase");
        fs.unmount();
    }

    // Session 4 (Cold Remount #3): Final full verification + on-disk scrub
    {
        auto dev = std::make_shared<titanrefs::FileBlockDevice>("MS4", imgPath, 4096, 0);
        titanrefs::RefsFileSystem fs;
        ASSERT_TRUE(titanrefs::IsSuccess(fs.mount(dev)), "S4 cold remount");
        ASSERT_EQ(fs.getCheckpointSequenceNumber(), seq3, "S4 seqNo match");
        ASSERT_TRUE(fs.getVolumeLabel() == L"MULTI_S3_FINAL", "S4 persisted label mismatch");

        titanrefs::RefsScrubReport rep{};
        ASSERT_TRUE(titanrefs::IsSuccess(fs.scrub(rep)), "S4 full scrub must pass clean");
        ASSERT_EQ(rep.totalErrors, 0ULL, "S4 scrub errors must be 0");

        ASSERT_FALSE(fs.fileExists(L"\\S1\\temp_del.bin"), "temp_del must stay deleted");
        ASSERT_FALSE(fs.fileExists(L"\\S1\\keep.txt"), "old keep.txt path must not exist");

        std::vector<uint8_t> buf(expectedAlpha.size());
        size_t r = 0;
        ASSERT_TRUE(titanrefs::IsSuccess(fs.readFile(L"\\S1\\alpha.bin", 0, buf, r)), "S4 read alpha");
        ASSERT_EQ(r, expectedAlpha.size(), "S4 alpha size");
        ASSERT_TRUE(buf == expectedAlpha, "S4 alpha bytes mismatch");

        buf.assign(expectedBeta.size(), 0);
        ASSERT_TRUE(titanrefs::IsSuccess(fs.readFile(L"\\S2\\beta.bin", 0, buf, r)), "S4 read beta");
        ASSERT_EQ(r, expectedBeta.size(), "S4 beta size");
        ASSERT_TRUE(buf == expectedBeta, "S4 beta bytes mismatch");

        buf.assign(keepText.size(), 0);
        ASSERT_TRUE(titanrefs::IsSuccess(fs.readFile(L"\\S2\\kept.txt", 0, buf, r)), "S4 read kept");
        ASSERT_EQ(std::string(buf.begin(), buf.end()), keepText, "S4 kept bytes mismatch");

        buf.assign(gammaText.size(), 0);
        ASSERT_TRUE(titanrefs::IsSuccess(fs.readFile(L"\\S3\\gamma.txt", 0, buf, r)), "S4 read gamma");
        ASSERT_EQ(std::string(buf.begin(), buf.end()), gammaText, "S4 gamma bytes mismatch");
        titanrefs::RefsFileRecord gRec{};
        ASSERT_TRUE(fs.getFileRecord(L"\\S3\\gamma.txt", gRec), "S4 get gamma record");
        ASSERT_EQ(gRec.attributes, titanrefs::FILE_ATTR_SYSTEM | titanrefs::FILE_ATTR_INTEGRITY_STREAM, "S4 gamma attrs");

        fs.unmount();
    }

    removeTempImage(imgPath);
    std::cout << "    [PASS] Multi-session incremental persistence across 3 cold remounts verified\n";
}

void Test_Real_OnDisk_BitRot_Scrub_And_Recovery() {
    std::cout << "[*] Running Test_Real_OnDisk_BitRot_Scrub_And_Recovery...\n";
    const std::string imgPath = makeTempImagePath("titanrefs_bitrot_recovery");

    std::vector<uint8_t> ledgerData(135168); // > 2 clusters (3 allocated 64 KiB clusters)
    for (size_t i = 0; i < ledgerData.size(); ++i) {
        ledgerData[i] = static_cast<uint8_t>((i * 61u + 17u) & 0xFFu);
    }
    const std::string notesText = "Critical audit notes protected by CRC64 integrity streams.";

    auto dev = std::make_shared<titanrefs::FileBlockDevice>("BitRotDev", imgPath, 4096, 64ULL * 1024ULL * 1024ULL);
    ASSERT_TRUE(dev->isOnline(), "FileBlockDevice must open");

    uint64_t secondClusterLcn = 0;
    uint64_t objectRootLcn = 0;
    uint64_t totalClusters = 0;

    {
        titanrefs::RefsFileSystem fs;
        ASSERT_TRUE(titanrefs::IsSuccess(fs.format(dev, 65536, L"SCRUB_VOL")), "format must succeed");
        ASSERT_TRUE(titanrefs::IsSuccess(fs.createDirectory(L"\\Critical")), "mkdir \\Critical");

        size_t w = 0;
        ASSERT_TRUE(titanrefs::IsSuccess(fs.writeFile(L"\\Critical\\ledger.dat", 0, ledgerData, w)), "write ledger.dat");
        ASSERT_TRUE(titanrefs::IsSuccess(fs.writeFile(L"\\Critical\\notes.txt", 0,
                    std::span<const uint8_t>(reinterpret_cast<const uint8_t*>(notesText.data()), notesText.size()), w)),
                    "write notes.txt");

        titanrefs::RefsFileRecord rec{};
        ASSERT_TRUE(fs.getFileRecord(L"\\Critical\\ledger.dat", rec), "getFileRecord ledger.dat");
        ASSERT_TRUE(!rec.extents.empty(), "ledger.dat must have real disk extents");
        // Locate physical LCN of VCN 1 (second cluster)
        for (const auto& run : rec.extents) {
            if (run.vcn <= 1 && 1 < run.vcn + run.clusterCount) {
                secondClusterLcn = run.lcn + (1 - run.vcn);
                break;
            }
        }
        ASSERT_TRUE(secondClusterLcn >= titanrefs::REFS_FIRST_ALLOCATABLE_LCN, "secondClusterLcn must be valid");

        auto ck = fs.getActiveCheckpointSnapshot();
        objectRootLcn = ck.objectTableRootLcn;
        totalClusters = ck.totalClusters;

        // Baseline scrub must be 100% clean
        titanrefs::RefsScrubReport cleanRep{};
        ASSERT_TRUE(titanrefs::IsSuccess(fs.scrub(cleanRep)), "baseline scrub must pass");
        ASSERT_EQ(cleanRep.totalErrors, 0ULL, "baseline totalErrors == 0");
        ASSERT_TRUE(cleanRep.dataClustersScanned >= 4ULL, "baseline must scan all 4 file data clusters");

        // A. Flip 1 SINGLE BIT in raw on-disk data cluster directly on FileBlockDevice!
        const uint64_t corruptLba = secondClusterLcn * 16ULL + 3;
        std::vector<uint8_t> secBuf(4096);
        ASSERT_TRUE(titanrefs::IsSuccess(dev->readBlock(corruptLba, secBuf)), "read raw data sector");
        secBuf[777] ^= 0x01u;
        ASSERT_TRUE(titanrefs::IsSuccess(dev->writeBlock(corruptLba, secBuf)), "inject 1-bit data rot");
        dev->flush();

        titanrefs::RefsScrubReport dataRotRep{};
        ASSERT_EQ(fs.scrub(dataRotRep), titanrefs::Status::DataChecksumError, "scrub MUST detect 1-bit raw disk data rot");
        ASSERT_EQ(dataRotRep.dataErrors, 1ULL, "scrub MUST count exactly 1 corrupted data cluster");
        ASSERT_EQ(dataRotRep.metadataErrors, 0ULL, "metadata must still have 0 errors");
        ASSERT_EQ(dataRotRep.corruptedFiles.size(), 1u, "scrub MUST identify 1 corrupted file");
        ASSERT_TRUE(dataRotRep.corruptedFiles[0] == L"\\Critical\\ledger.dat", "scrub MUST report \\Critical\\ledger.dat");

        std::vector<uint8_t> rbuf(ledgerData.size());
        size_t nRead = 0;
        ASSERT_EQ(fs.readFile(L"\\Critical\\ledger.dat", 0, rbuf, nRead), titanrefs::Status::DataChecksumError,
                  "readFile MUST reject bit-rotted cluster with DataChecksumError");

        // Restore the 1 flipped bit -> scrub & readFile pass again!
        secBuf[777] ^= 0x01u;
        ASSERT_TRUE(titanrefs::IsSuccess(dev->writeBlock(corruptLba, secBuf)), "restore data bit");
        dev->flush();

        titanrefs::RefsScrubReport restoredRep{};
        ASSERT_TRUE(titanrefs::IsSuccess(fs.scrub(restoredRep)), "restored data must scrub clean");
        ASSERT_TRUE(titanrefs::IsSuccess(fs.readFile(L"\\Critical\\ledger.dat", 0, rbuf, nRead)) && rbuf == ledgerData,
                    "restored ledger.dat must read identically");
        fs.unmount();
    }

    // B. Destroy ENTIRE Primary Superblock at Cluster 0x1E -> Backup Superblock fallback mount + self-healing repair!
    {
        std::vector<uint8_t> trash(4096, 0x55);
        for (uint64_t s = 0; s < 4; ++s) {
            ASSERT_TRUE(titanrefs::IsSuccess(dev->writeBlock(titanrefs::REFS_PRIMARY_SUPERBLOCK_LCN * 16ULL + s, trash)),
                        "destroy primary superblock");
        }
        dev->flush();

        titanrefs::RefsFileSystem fallbackFs;
        ASSERT_TRUE(titanrefs::IsSuccess(fallbackFs.mount(dev)), "mount MUST fall back to backup superblock");
        std::vector<uint8_t> check(ledgerData.size());
        size_t nRead = 0;
        ASSERT_TRUE(titanrefs::IsSuccess(fallbackFs.readFile(L"\\Critical\\ledger.dat", 0, check, nRead)) && check == ledgerData,
                    "backup superblock fallback mount must recover full ledger.dat");

        titanrefs::RefsScrubReport badSbRep{};
        ASSERT_EQ(fallbackFs.scrub(badSbRep), titanrefs::Status::DataChecksumError, "scrub must flag corrupt primary SB");
        ASSERT_FALSE(badSbRep.primarySuperblockValid, "primarySuperblockValid must be false");
        ASSERT_TRUE(badSbRep.backupSuperblock1Valid && badSbRep.backupSuperblock2Valid, "backup SBs must be valid");

        titanrefs::RefsScrubReport repRep{};
        ASSERT_TRUE(titanrefs::IsSuccess(fallbackFs.repair(repRep)), "repair() must heal Primary Superblock from backup");
        ASSERT_EQ(repRep.repairedBlocks, 1ULL, "repair() must report 1 repaired block");
        ASSERT_TRUE(repRep.primarySuperblockValid && repRep.totalErrors == 0ULL, "post-repair volume must be 100% clean");
        fallbackFs.unmount();
    }

    // C. Destroy Primary Checkpoint at Cluster 0x1F -> Secondary Checkpoint fallback mount + self-healing repair!
    {
        std::vector<uint8_t> trash(4096, 0xCC);
        for (uint64_t s = 0; s < 4; ++s) {
            ASSERT_TRUE(titanrefs::IsSuccess(dev->writeBlock(titanrefs::REFS_PRIMARY_CHECKPOINT_LCN * 16ULL + s, trash)),
                        "destroy primary checkpoint");
        }
        dev->flush();

        titanrefs::RefsFileSystem ckFallbackFs;
        ASSERT_TRUE(titanrefs::IsSuccess(ckFallbackFs.mount(dev)), "mount MUST fall back to secondary checkpoint");
        std::vector<uint8_t> check(notesText.size());
        size_t nRead = 0;
        ASSERT_TRUE(titanrefs::IsSuccess(ckFallbackFs.readFile(L"\\Critical\\notes.txt", 0, check, nRead)), "read notes via secondary checkpoint");
        ASSERT_EQ(std::string(check.begin(), check.end()), notesText, "notes.txt mismatch via secondary checkpoint");

        titanrefs::RefsScrubReport repRep{};
        ASSERT_TRUE(titanrefs::IsSuccess(ckFallbackFs.repair(repRep)), "repair() must heal Primary Checkpoint");
        ASSERT_EQ(repRep.repairedBlocks, 1ULL, "repair() must report 1 repaired checkpoint");
        ASSERT_TRUE(repRep.primaryCheckpointValid && repRep.secondaryCheckpointValid && repRep.totalErrors == 0ULL,
                    "both checkpoints must be valid after repair");
        ckFallbackFs.unmount();
    }

    // C2. Dual Checkpoint highest-seqNo selection & CoW atomic rollback verification!
    {
        // Snapshot the valid Secondary Checkpoint at seqNo = K BEFORE adding a new file
        const uint64_t secCkLba = (totalClusters - 4) * 16ULL;
        std::vector<uint8_t> savedOldCk(16384);
        for (uint64_t s = 0; s < 4; ++s) {
            ASSERT_TRUE(titanrefs::IsSuccess(dev->readBlock(secCkLba + s,
                        std::span<uint8_t>(savedOldCk.data() + static_cast<size_t>(s * 4096), 4096))),
                        "save secondary checkpoint at seqNo K");
        }

        uint64_t seqBefore = 0;
        uint64_t seqAfter = 0;
        {
            titanrefs::RefsFileSystem mutFs;
            ASSERT_TRUE(titanrefs::IsSuccess(mutFs.mount(dev)), "mount for seqNo test");
            seqBefore = mutFs.getCheckpointSequenceNumber();
            size_t w = 0;
            const std::string latestMsg = "Committed strictly in seqNo K+1!";
            ASSERT_TRUE(titanrefs::IsSuccess(mutFs.writeFile(L"\\Critical\\latest_tx.txt", 0,
                        std::span<const uint8_t>(reinterpret_cast<const uint8_t*>(latestMsg.data()), latestMsg.size()), w)),
                        "write latest_tx.txt at seqNo K+1");
            seqAfter = mutFs.getCheckpointSequenceNumber();
            ASSERT_EQ(seqAfter, seqBefore + 1ULL, "single file write must advance checkpoint seqNo by 1");
            objectRootLcn = mutFs.getActiveCheckpointSnapshot().objectTableRootLcn;
            mutFs.unmount();
        }

        // Write valid older seqNo = K checkpoint back into Secondary slot while Primary holds valid seqNo = K+1
        for (uint64_t s = 0; s < 4; ++s) {
            ASSERT_TRUE(titanrefs::IsSuccess(dev->writeBlock(secCkLba + s,
                        std::span<const uint8_t>(savedOldCk.data() + static_cast<size_t>(s * 4096), 4096))),
                        "write older valid seqNo K to secondary slot");
        }
        dev->flush();

        // Mount MUST pick highest valid seqNo (K+1) and see \Critical\latest_tx.txt!
        {
            titanrefs::RefsFileSystem highSeqFs;
            ASSERT_TRUE(titanrefs::IsSuccess(highSeqFs.mount(dev)), "mount must pick highest valid checkpoint seqNo");
            ASSERT_EQ(highSeqFs.getCheckpointSequenceNumber(), seqAfter, "mount must select seqNo K+1 over K");
            ASSERT_TRUE(highSeqFs.fileExists(L"\\Critical\\latest_tx.txt"), "latest_tx.txt must be visible at seqNo K+1");
            highSeqFs.unmount();
        }

        // Now save Primary Checkpoint (K+1), corrupt Primary -> mount MUST cleanly roll back to CoW snapshot K!
        const uint64_t priCkLba = titanrefs::REFS_PRIMARY_CHECKPOINT_LCN * 16ULL;
        std::vector<uint8_t> savedNewCk(16384);
        for (uint64_t s = 0; s < 4; ++s) {
            ASSERT_TRUE(titanrefs::IsSuccess(dev->readBlock(priCkLba + s,
                        std::span<uint8_t>(savedNewCk.data() + static_cast<size_t>(s * 4096), 4096))),
                        "save primary checkpoint at seqNo K+1");
        }
        std::vector<uint8_t> torn(4096, 0xEE);
        ASSERT_TRUE(titanrefs::IsSuccess(dev->writeBlock(priCkLba, torn)), "simulate torn primary checkpoint write");
        dev->flush();

        {
            titanrefs::RefsFileSystem rollbackFs;
            ASSERT_TRUE(titanrefs::IsSuccess(rollbackFs.mount(dev)), "mount MUST roll back cleanly to CoW snapshot seqNo K");
            ASSERT_EQ(rollbackFs.getCheckpointSequenceNumber(), seqBefore, "rolled-back mount must land on seqNo K");
            ASSERT_FALSE(rollbackFs.fileExists(L"\\Critical\\latest_tx.txt"), "uncommitted/torn seqNo K+1 file must not appear in seqNo K");
            ASSERT_TRUE(rollbackFs.fileExists(L"\\Critical\\ledger.dat"), "pre-existing seqNo K files must remain 100% intact");
            rollbackFs.unmount();
        }

        // Restore Primary (K+1) and mirror it cleanly to Secondary via repair/write
        for (uint64_t s = 0; s < 4; ++s) {
            ASSERT_TRUE(titanrefs::IsSuccess(dev->writeBlock(priCkLba + s,
                        std::span<const uint8_t>(savedNewCk.data() + static_cast<size_t>(s * 4096), 4096))),
                        "restore primary checkpoint K+1");
        }
        // Corrupt secondary momentarily so repair() syncs both slots to K+1
        ASSERT_TRUE(titanrefs::IsSuccess(dev->writeBlock(secCkLba, torn)), "mark secondary stale");
        dev->flush();
        {
            titanrefs::RefsFileSystem syncFs;
            titanrefs::RefsScrubReport syncRep{};
            ASSERT_TRUE(titanrefs::IsSuccess(syncFs.repair(dev, syncRep)), "repair() syncs secondary slot to K+1");
            ASSERT_EQ(syncRep.totalErrors, 0ULL, "synced K+1 volume must scrub 100% clean");
        }
    }

    // D. Wipe Sector 0 (Primary VBR) -> Backup VBR at last sector fallback mount + repair!
    {
        std::vector<uint8_t> zeros(4096, 0x00);
        ASSERT_TRUE(titanrefs::IsSuccess(dev->writeBlock(0, zeros)), "wipe sector 0 VBR");
        dev->flush();

        titanrefs::RefsFileSystem vbrFallbackFs;
        ASSERT_TRUE(titanrefs::IsSuccess(vbrFallbackFs.mount(dev)), "mount MUST fall back to Backup VBR at last sector");
        ASSERT_TRUE(vbrFallbackFs.fileExists(L"\\Critical\\ledger.dat"), "files must recover via Backup VBR");

        titanrefs::RefsScrubReport repRep{};
        ASSERT_TRUE(titanrefs::IsSuccess(vbrFallbackFs.repair(repRep)), "repair() must restore Primary VBR from Backup VBR");
        ASSERT_EQ(repRep.repairedBlocks, 1ULL, "repair() must report 1 repaired VBR");
        ASSERT_TRUE(repRep.primaryVbrValid && repRep.backupVbrValid && repRep.totalErrors == 0ULL,
                    "both VBRs must be valid after repair");
        vbrFallbackFs.unmount();
    }

    // E. Raw 1-byte bit-rot inside live Object Table B+tree root page -> scrub & cold mount MUST catch it!
    {
        const uint64_t objRootLba = objectRootLcn * 16ULL;
        std::vector<uint8_t> secBuf(4096);
        ASSERT_TRUE(titanrefs::IsSuccess(dev->readBlock(objRootLba, secBuf)), "read object table root");
        secBuf[128] ^= 0x80u;
        ASSERT_TRUE(titanrefs::IsSuccess(dev->writeBlock(objRootLba, secBuf)), "inject B+tree page bit-rot");
        dev->flush();

        titanrefs::RefsFileSystem probeFs;
        titanrefs::RefsScrubReport metaRotRep{};
        ASSERT_EQ(probeFs.scrub(dev, metaRotRep), titanrefs::Status::DataChecksumError,
                  "scrub() MUST detect B+tree page bit-rot");
        ASSERT_TRUE(metaRotRep.metadataErrors >= 1ULL, "metadataErrors must be >= 1 for B+tree corruption");
        ASSERT_EQ(probeFs.mount(dev), titanrefs::Status::DataChecksumError,
                  "mount() MUST cleanly reject corrupted Object Table B+tree page");
        (void)totalClusters;
    }

    dev->close();
    removeTempImage(imgPath);
    std::cout << "    [PASS] Real on-disk CRC64 bit-rot scrub, Backup VBR/SB/Checkpoint fallback & repair verified\n";
}

void Test_MultiLevel_BTree_4K_Clusters() {
    std::cout << "[*] Running Test_MultiLevel_BTree_4K_Clusters...\n";
    const std::string imgPath = makeTempImagePath("titanrefs_multilevel_4k");
    constexpr int kFileCount = 80;

    // 4 KiB clusters -> 4 KiB metadata pages -> 80 files force multi-level interior B+tree nodes (level >= 1)!
    {
        auto dev = std::make_shared<titanrefs::FileBlockDevice>("Tree4K", imgPath, 4096, 32ULL * 1024ULL * 1024ULL);
        titanrefs::RefsFileSystem fs;
        ASSERT_TRUE(titanrefs::IsSuccess(fs.format(dev, 4096, L"BTREE_4K")), "4K format must succeed");
        ASSERT_TRUE(titanrefs::IsSuccess(fs.createDirectory(L"\\Bulk")), "mkdir \\Bulk");

        for (int i = 0; i < kFileCount; ++i) {
            std::wstring path = L"\\Bulk\\record_entry_number_" + std::to_wstring(i) + L"_verified.dat";
            std::string body = "Multi-level ReFS MSB+ B+tree payload #" + std::to_string(i);
            size_t w = 0;
            ASSERT_TRUE(titanrefs::IsSuccess(fs.writeFile(path, 0,
                        std::span<const uint8_t>(reinterpret_cast<const uint8_t*>(body.data()), body.size()), w)),
                        "write bulk file");
        }

        auto ck = fs.getActiveCheckpointSnapshot();
        ASSERT_TRUE(ck.objectTableLevels >= 1u, "80 objects on 4 KiB pages must build multi-level Object B+tree (level >= 1)");
        ASSERT_TRUE(ck.rootDirTreeLevels >= 1u, "80 long dir entries on 4 KiB pages must build multi-level Dir B+tree (level >= 1)");
        fs.unmount();
    }

    // Cold remount and verify EVERY single file + clean scrub across all interior & leaf B+tree pages
    {
        auto dev = std::make_shared<titanrefs::FileBlockDevice>("Tree4KReopen", imgPath, 4096, 0);
        titanrefs::RefsFileSystem fs;
        ASSERT_TRUE(titanrefs::IsSuccess(fs.mount(dev)), "4K multi-level cold remount must succeed");

        auto ck = fs.getActiveCheckpointSnapshot();
        ASSERT_TRUE(ck.objectTableLevels >= 1u && ck.rootDirTreeLevels >= 1u,
                    "Remounted checkpoint must preserve multi-level B+tree heights");

        titanrefs::RefsScrubReport rep{};
        ASSERT_TRUE(titanrefs::IsSuccess(fs.scrub(rep)), "4K multi-level volume must scrub 100% clean");
        ASSERT_EQ(rep.totalErrors, 0ULL, "0 scrub errors expected");
        ASSERT_EQ(rep.dataClustersScanned, static_cast<uint64_t>(kFileCount), "all 80 data clusters must be scrubbed");

        std::vector<titanrefs::RefsFileRecord> listing;
        ASSERT_TRUE(fs.listDirectory(L"\\Bulk", listing), "listDirectory \\Bulk");
        ASSERT_EQ(listing.size(), static_cast<size_t>(kFileCount), "listing must contain all 80 files");

        for (int i = 0; i < kFileCount; ++i) {
            std::wstring path = L"\\Bulk\\record_entry_number_" + std::to_wstring(i) + L"_verified.dat";
            std::string expected = "Multi-level ReFS MSB+ B+tree payload #" + std::to_string(i);
            std::vector<uint8_t> buf(expected.size());
            size_t r = 0;
            ASSERT_TRUE(titanrefs::IsSuccess(fs.readFile(path, 0, buf, r)), "read bulk file");
            ASSERT_EQ(std::string(buf.begin(), buf.end()), expected, "bulk file payload mismatch");
        }
        fs.unmount();
    }

    removeTempImage(imgPath);
    std::cout << "    [PASS] Multi-level MSB+ B+tree (4 KiB clusters, interior + leaf nodes) verified across cold remount\n";
}

namespace {

struct Wave10Rng {
    uint64_t state;
    explicit Wave10Rng(uint64_t seed) noexcept : state(seed ? seed : 0xA0761D6478BD642FULL) {}
    uint64_t next64() noexcept {
        uint64_t x = state;
        x ^= x >> 12;
        x ^= x << 25;
        x ^= x >> 27;
        state = x;
        return x * 2685821657736338717ULL;
    }
    uint32_t next32() noexcept { return static_cast<uint32_t>(next64() >> 32); }
    uint8_t nextByte() noexcept { return static_cast<uint8_t>(next64() & 0xFFu); }
};

uint64_t countRawOnDiskAlocSetBits(titanrefs::IBlockDevice& dev,
                                   const titanrefs::RefsCheckpoint& ck,
                                   uint32_t secPerClus,
                                   uint32_t pageSize) {
    uint64_t totalSetBits = 0;
    uint64_t curLcn = ck.allocatorBitmapRootLcn;
    uint32_t pagesVisited = 0;
    const uint64_t secSize = dev.getBlockSize();
    const uint64_t secPerPage = pageSize / secSize;
    std::vector<uint8_t> pageBuf(pageSize, 0);

    while (curLcn != 0 && pagesVisited < ck.allocatorPageCount) {
        const uint64_t startLba = curLcn * secPerClus;
        for (uint64_t s = 0; s < secPerPage; ++s) {
            std::span<uint8_t> dst(pageBuf.data() + static_cast<size_t>(s * secSize), static_cast<size_t>(secSize));
            ASSERT_TRUE(titanrefs::IsSuccess(dev.readBlock(startLba + s, dst)), "read raw ALOC page sector");
        }
        titanrefs::RefsAllocPageHeader ah{};
        std::memcpy(&ah, pageBuf.data(), sizeof(ah));
        ASSERT_EQ(ah.page.signature, titanrefs::REFS_ALLOC_SIG, "raw ALOC signature mismatch");
        ASSERT_EQ(ah.page.checksum, titanrefs::RefsFileSystem::computePageChecksum(pageBuf), "raw ALOC CRC64 mismatch");

        for (uint64_t b = 0; b < ah.clusterBitCount; ++b) {
            const size_t byteIdx = sizeof(titanrefs::RefsAllocPageHeader) + static_cast<size_t>(b >> 3);
            if ((pageBuf[byteIdx] & static_cast<uint8_t>(1u << (b & 7u))) != 0) {
                ++totalSetBits;
            }
        }
        curLcn = ah.nextPageLcn;
        ++pagesVisited;
    }
    ASSERT_EQ(pagesVisited, ck.allocatorPageCount, "raw ALOC page chain count mismatch");
    return totalSetBits;
}

void stampRefsPageCrc(std::vector<uint8_t>& pageBuf) {
    titanrefs::RefsPageHeader hdr{};
    std::memcpy(&hdr, pageBuf.data(), sizeof(hdr));
    hdr.checksum = 0;
    std::memcpy(pageBuf.data(), &hdr, sizeof(hdr));
    hdr.checksum = titanrefs::RefsFileSystem::computePageChecksum(pageBuf);
    std::memcpy(pageBuf.data(), &hdr, sizeof(hdr));
}

} // namespace

void Test_Wave10_MultiLevel_MSBPlus_And_ALOC_Stress() {
    std::cout << "[*] Running Test_Wave10_MultiLevel_MSBPlus_And_ALOC_Stress...\n";
    const std::string imgPath = makeTempImagePath("titanrefs_wave10_msb_aloc");

    // 4 KiB clusters on a 32 MiB volume (8192 clusters): forces multi-level MSB+ B+trees (level >= 1)
    // across Object, RootDir, Container, and Checksum tables, AND tight ALOC bitmap accounting!
    constexpr uint64_t kVolBytes = 32ULL * 1024ULL * 1024ULL;
    constexpr uint32_t kClusterSize = 4096u;
    constexpr uint32_t kSecPerClus = 1u;
    constexpr int kNumDirs = 6;
    constexpr int kFilesPerDir = 22; // 132 files across 6 nested directories!
    constexpr int kTotalFiles = kNumDirs * kFilesPerDir;
    constexpr uint64_t kSystemReservedClusters = titanrefs::REFS_FIRST_ALLOCATABLE_LCN + 4ULL; // 32 + 4 = 36

    auto makePayload = [](int id, uint32_t rev, size_t len) {
        std::vector<uint8_t> buf(len);
        for (size_t i = 0; i < len; ++i) {
            buf[i] = static_cast<uint8_t>(((i * 47u) + static_cast<uint32_t>(id) * 19u + rev * 61u) & 0xFFu);
        }
        return buf;
    };

    auto assertZeroAlocLeaks = [&](titanrefs::RefsFileSystem& fs, titanrefs::IBlockDevice& dev) {
        titanrefs::REFS_VOLUME_DATA_BUFFER vol{};
        ASSERT_TRUE(titanrefs::IsSuccess(fs.getVolumeInformation(vol)), "getVolumeInformation for ALOC check");
        const auto ck = fs.getActiveCheckpointSnapshot();
        const uint64_t rawSetBits = countRawOnDiskAlocSetBits(dev, ck, kSecPerClus, fs.getMetadataPageSize());
        const uint64_t expectedUsed = kSystemReservedClusters +
                                      static_cast<uint64_t>(fs.getAllocatedDataClusterCount()) +
                                      static_cast<uint64_t>(fs.getActiveMetadataPageCount());
        ASSERT_EQ(rawSetBits, expectedUsed, "ALOC set bits must EXACTLY equal reserved + live data + live metadata (0 leaks!)");
        ASSERT_EQ(vol.freeClusters, vol.totalClusters - rawSetBits, "freeClusters must match exact raw ALOC bitmap");
    };

    std::map<std::wstring, std::vector<uint8_t>> expectedFiles;
    uint64_t baselineEmptyFreeClusters = 0;

    // Session 1: Format, create 132 files in nested dirs, verify multi-level MSB+, delete half,
    // overwrite/grow/shrink survivors, verify zero ALOC leaks!
    {
        auto dev = std::make_shared<titanrefs::FileBlockDevice>("W10Stress1", imgPath, 4096, kVolBytes);
        ASSERT_TRUE(dev->isOnline(), "FileBlockDevice must open");
        titanrefs::RefsFileSystem fs;
        ASSERT_TRUE(titanrefs::IsSuccess(fs.format(dev, kClusterSize, L"W10_MSB_ALOC")), "4K format must succeed");

        titanrefs::REFS_VOLUME_DATA_BUFFER initVol{};
        ASSERT_TRUE(titanrefs::IsSuccess(fs.getVolumeInformation(initVol)), "init vol info");
        baselineEmptyFreeClusters = initVol.freeClusters;
        assertZeroAlocLeaks(fs, *dev);

        ASSERT_TRUE(titanrefs::IsSuccess(fs.createDirectory(L"\\W10")), "mkdir \\W10");
        for (int d = 0; d < kNumDirs; ++d) {
            std::wstring dp = L"\\W10\\D" + std::to_wstring(d);
            ASSERT_TRUE(titanrefs::IsSuccess(fs.createDirectory(dp)), "mkdir \\W10\\Dn");
            ASSERT_TRUE(titanrefs::IsSuccess(fs.createDirectory(dp + L"\\Sub")), "mkdir \\W10\\Dn\\Sub");
        }

        size_t written = 0;
        for (int idx = 0; idx < kTotalFiles; ++idx) {
            int d = idx % kNumDirs;
            std::wstring path = L"\\W10\\D" + std::to_wstring(d) + L"\\Sub\\entry_" + std::to_wstring(idx) + L".bin";
            // Varying sizes: 1 to 4 clusters (500 B .. 14 KiB)
            size_t len = (idx % 4 == 0) ? (12288u + static_cast<size_t>((idx % 5) * 513u))
                       : (idx % 2 == 0) ? (5000u + static_cast<size_t>((idx % 7) * 257u))
                                        : (400u + static_cast<size_t>((idx % 9) * 173u));
            auto body = makePayload(idx, 1, len);
            ASSERT_TRUE(titanrefs::IsSuccess(fs.writeFile(path, 0, body, written)) && written == body.size(), "write stress file");
            expectedFiles[path] = std::move(body);
        }

        // Verify genuine multi-level MSB+ B+trees across ALL tables!
        const auto peakCk = fs.getActiveCheckpointSnapshot();
        ASSERT_TRUE(peakCk.objectTableLevels >= 1u, "Object Table MSB+ must split to level >= 1");
        ASSERT_TRUE(peakCk.rootDirTreeLevels >= 1u, "RootDir Table MSB+ must split to level >= 1");
        ASSERT_TRUE(peakCk.containerTableLevels >= 1u, "Container Table MSB+ must split to level >= 1");
        ASSERT_TRUE(peakCk.checksumTreeLevels >= 1u, "Checksum Table MSB+ must split to level >= 1");
        assertZeroAlocLeaks(fs, *dev);

        // Zero-copy reflink clone on a multi-cluster file before mutations
        const std::wstring cloneSrc = L"\\W10\\D0\\Sub\\entry_0.bin";
        const std::wstring cloneDst = L"\\W10\\D0\\Sub\\cloned_reflink.bin";
        ASSERT_TRUE(titanrefs::IsSuccess(fs.createFile(cloneDst, titanrefs::FILE_ATTR_ARCHIVE | titanrefs::FILE_ATTR_INTEGRITY_STREAM, 0)),
                    "create reflink target");
        const size_t alignedCloneBytes = (expectedFiles[cloneSrc].size() / kClusterSize) * kClusterSize;
        ASSERT_TRUE(alignedCloneBytes >= kClusterSize * 2, "reflink source must span >= 2 clusters");
        const size_t dataClustersBeforeClone = fs.getAllocatedDataClusterCount();
        ASSERT_TRUE(titanrefs::IsSuccess(fs.duplicateExtents(cloneSrc, 0, cloneDst, 0, static_cast<int64_t>(alignedCloneBytes))),
                    "zero-copy reflink must succeed");
        ASSERT_EQ(fs.getAllocatedDataClusterCount(), dataClustersBeforeClone, "zero-copy reflink must allocate 0 new data clusters");
        expectedFiles[cloneDst] = std::vector<uint8_t>(expectedFiles[cloneSrc].begin(),
                                                       expectedFiles[cloneSrc].begin() + static_cast<std::ptrdiff_t>(alignedCloneBytes));
        assertZeroAlocLeaks(fs, *dev);

        // Delete half (66 odd-indexed files), overwrite 22, grow 22, shrink 22!
        const uint64_t freeBeforeDeletes = [&]() {
            titanrefs::REFS_VOLUME_DATA_BUFFER v{};
            fs.getVolumeInformation(v);
            return v.freeClusters;
        }();

        for (int idx = 0; idx < kTotalFiles; ++idx) {
            int d = idx % kNumDirs;
            std::wstring path = L"\\W10\\D" + std::to_wstring(d) + L"\\Sub\\entry_" + std::to_wstring(idx) + L".bin";
            if (idx % 2 == 1) {
                ASSERT_TRUE(titanrefs::IsSuccess(fs.deleteFile(path)), "delete half file");
                expectedFiles.erase(path);
            } else if (idx % 6 == 0) {
                // Cross-cluster overwrite (including CoW divergence on entry_0.bin shared with cloneDst!)
                auto patch = makePayload(idx, 2, 5000);
                ASSERT_TRUE(titanrefs::IsSuccess(fs.writeFile(path, 2000, patch, written)) && written == patch.size(), "overwrite file");
                auto& exp = expectedFiles[path];
                if (exp.size() < 7000) exp.resize(7000, 0);
                std::memcpy(exp.data() + 2000, patch.data(), patch.size());
            } else if (idx % 6 == 2) {
                // Grow via setFileSize (adds zero-filled integrity-checked clusters)
                const uint64_t grownSize = expectedFiles[path].size() + 6144ULL;
                ASSERT_TRUE(titanrefs::IsSuccess(fs.setFileSize(path, grownSize)), "grow file via setFileSize");
                expectedFiles[path].resize(static_cast<size_t>(grownSize), 0);
            } else if (idx % 6 == 4) {
                // Shrink via setFileSize (reclaims tail clusters + zeros partial tail bytes!)
                const uint64_t shrunkSize = (idx % 12 == 4) ? 1500ULL : 4096ULL;
                ASSERT_TRUE(titanrefs::IsSuccess(fs.setFileSize(path, shrunkSize)), "shrink file via setFileSize");
                expectedFiles[path].resize(static_cast<size_t>(shrunkSize), 0);
            }
        }

        assertZeroAlocLeaks(fs, *dev);
        titanrefs::REFS_VOLUME_DATA_BUFFER afterHalfVol{};
        ASSERT_TRUE(titanrefs::IsSuccess(fs.getVolumeInformation(afterHalfVol)), "vol info after half delete");
        ASSERT_TRUE(afterHalfVol.freeClusters > freeBeforeDeletes, "deleting half + shrinking must net reclaim ALOC clusters");

        titanrefs::RefsScrubReport s1{};
        ASSERT_TRUE(titanrefs::IsSuccess(fs.scrub(s1)) && s1.totalErrors == 0ULL, "S1 scrub must pass clean");
        fs.unmount();
        dev->close();
    }

    // Session 2: Cold remount #1 -> verify bit-exact surviving files + recreate deleted half (reusing ALOC clusters!)
    {
        auto dev = std::make_shared<titanrefs::FileBlockDevice>("W10Stress2", imgPath, 4096, 0);
        titanrefs::RefsFileSystem fs;
        ASSERT_TRUE(titanrefs::IsSuccess(fs.mount(dev)), "Cold remount #1 must succeed");
        assertZeroAlocLeaks(fs, *dev);

        for (const auto& [path, exp] : expectedFiles) {
            std::vector<uint8_t> rd(exp.size(), 0);
            size_t br = 0;
            ASSERT_TRUE(titanrefs::IsSuccess(fs.readFile(path, 0, rd, br)), "remount #1 read survivor");
            ASSERT_EQ(br, exp.size(), "remount #1 read size");
            ASSERT_TRUE(rd == exp, "remount #1 bit-exact payload mismatch");
        }
        for (int idx = 1; idx < kTotalFiles; idx += 2) {
            int d = idx % kNumDirs;
            std::wstring path = L"\\W10\\D" + std::to_wstring(d) + L"\\Sub\\entry_" + std::to_wstring(idx) + L".bin";
            ASSERT_FALSE(fs.fileExists(path), "deleted file must not resurrect on cold remount");
        }

        // Recreate all 66 deleted files with new multi-cluster data (forces ALOC cluster reuse!)
        size_t written = 0;
        for (int idx = 1; idx < kTotalFiles; idx += 2) {
            int d = idx % kNumDirs;
            std::wstring path = L"\\W10\\D" + std::to_wstring(d) + L"\\Sub\\entry_" + std::to_wstring(idx) + L".bin";
            size_t len = (idx % 5 == 0) ? 10000u : 2200u;
            auto body = makePayload(idx, 7, len);
            ASSERT_TRUE(titanrefs::IsSuccess(fs.writeFile(path, 0, body, written)) && written == body.size(), "recreate file");
            expectedFiles[path] = std::move(body);
        }
        assertZeroAlocLeaks(fs, *dev);
        fs.unmount();
        dev->close();
    }

    // Session 3: Cold remount #2 -> verify ALL 133 files bit-exact, remove \W10 subtree, prove 0 leaked ALOC clusters!
    {
        auto dev = std::make_shared<titanrefs::FileBlockDevice>("W10Stress3", imgPath, 4096, 0);
        titanrefs::RefsFileSystem fs;
        ASSERT_TRUE(titanrefs::IsSuccess(fs.mount(dev)), "Cold remount #2 must succeed");

        titanrefs::RefsScrubReport s3{};
        ASSERT_TRUE(titanrefs::IsSuccess(fs.scrub(s3)) && s3.totalErrors == 0ULL, "Cold remount #2 scrub must pass");

        for (const auto& [path, exp] : expectedFiles) {
            std::vector<uint8_t> rd(exp.size(), 0);
            size_t br = 0;
            ASSERT_TRUE(titanrefs::IsSuccess(fs.readFile(path, 0, rd, br)), "remount #2 read");
            ASSERT_EQ(br, exp.size(), "remount #2 read size");
            ASSERT_TRUE(rd == exp, "remount #2 bit-exact payload mismatch");
        }

        // Recursively delete entire \W10 subtree -> ALOC MUST return to EXACT empty-volume free cluster count!
        ASSERT_TRUE(titanrefs::IsSuccess(fs.removeDirectoryRecursive(L"\\W10")), "removeDirectoryRecursive \\W10");
        ASSERT_EQ(fs.getAllocatedDataClusterCount(), 0u, "0 data clusters must remain after deleting \\W10");
        assertZeroAlocLeaks(fs, *dev);

        titanrefs::REFS_VOLUME_DATA_BUFFER finalVol{};
        ASSERT_TRUE(titanrefs::IsSuccess(fs.getVolumeInformation(finalVol)), "final vol info");
        ASSERT_EQ(finalVol.freeClusters, baselineEmptyFreeClusters,
                  "ALOC freeClusters MUST return to exact empty-volume baseline (0 leaked clusters!)");

        titanrefs::RefsScrubReport finalScrub{};
        ASSERT_TRUE(titanrefs::IsSuccess(fs.scrub(finalScrub)) && finalScrub.totalErrors == 0ULL, "final scrub clean");
        fs.unmount();
        dev->close();
    }

    removeTempImage(imgPath);
    std::cout << "    [PASS] Wave-10 multi-level MSB+ B+tree & exact zero-leak ALOC bitmap stress verified across 133 files\n";
}

void Test_Wave10_DualCHKP_TornWrite_And_Parser_Fuzzing() {
    std::cout << "[*] Running Test_Wave10_DualCHKP_TornWrite_And_Parser_Fuzzing...\n";
    Wave10Rng rng(0x52654653573130ULL);

    // ------------------------------------------------------------------------
    // Part A: Dual CHKP Checkpoint Torn-Write Rollback (Both Torn-CHKP & Torn-MSB+ Scenarios!)
    // ------------------------------------------------------------------------
    {
        auto dev = std::make_shared<titanrefs::MemoryBlockDevice>("DualChkpDev", 8192, 4096); // 32 MiB = 512x 64KiB clusters
        titanrefs::RefsFileSystem fs;
        ASSERT_TRUE(titanrefs::IsSuccess(fs.format(dev, 65536, L"CHKP_ROLLBACK")), "format failed");

        const std::string stablePayload = "Transaction K committed durable payload!";
        const std::string tornPayload   = "Transaction K+1 torn payload that MUST be rolled back!";
        size_t w = 0;
        ASSERT_TRUE(titanrefs::IsSuccess(fs.writeFile(L"\\stable.txt", 0,
                    std::span<const uint8_t>(reinterpret_cast<const uint8_t*>(stablePayload.data()), stablePayload.size()), w)),
                    "write stable.txt");

        const uint64_t totalClusters = 512ULL;
        const uint64_t slotAOff = titanrefs::REFS_PRIMARY_CHECKPOINT_LCN * 65536ULL;
        const uint64_t slotBOff = (totalClusters - 4ULL) * 65536ULL;
        const uint64_t seqK = fs.getCheckpointSequenceNumber();
        const uint32_t pageSize = fs.getMetadataPageSize();

        // Snapshot valid Checkpoint K from Slot B before performing Transaction K+1
        std::vector<uint8_t> savedChkpK(pageSize);
        std::memcpy(savedChkpK.data(), dev->getRawStorage().data() + slotBOff, pageSize);

        // Commit Transaction K+1 (adds \torn_only.txt and overwrites \stable.txt)
        ASSERT_TRUE(titanrefs::IsSuccess(fs.writeFile(L"\\torn_only.txt", 0,
                    std::span<const uint8_t>(reinterpret_cast<const uint8_t*>(tornPayload.data()), tornPayload.size()), w)),
                    "write torn_only.txt in tx K+1");
        const uint64_t seqK1 = fs.getCheckpointSequenceNumber();
        ASSERT_EQ(seqK1, seqK + 1ULL, "seqNo must advance by 1");
        const auto ckK1 = fs.getActiveCheckpointSnapshot();
        fs.unmount();

        // Scenario A1: Simulate crash between Phase 2 & Phase 3 where Slot A holds valid K+1 with CRC64 intact,
        // Slot B still holds intact K, AND K+1's Object Table MSB+ root page suffered a torn write!
        std::vector<uint8_t> savedSlotAK1(pageSize);
        std::memcpy(savedSlotAK1.data(), dev->getRawStorage().data() + slotAOff, pageSize);
        std::memcpy(dev->getRawStorage().data() + slotBOff, savedChkpK.data(), pageSize);

        const uint64_t objRootK1Off = ckK1.objectTableRootLcn * 65536ULL;
        const uint8_t origObjByte = dev->getRawStorage()[objRootK1Off + 128];
        dev->getRawStorage()[objRootK1Off + 128] ^= 0xFFu; // Tear K+1's Object Table B+tree root!

        {
            titanrefs::RefsFileSystem rbFs;
            ASSERT_TRUE(titanrefs::IsSuccess(rbFs.mount(dev)),
                        "mount MUST reject K+1 with torn MSB+ page and roll back cleanly to prior valid Checkpoint K");
            ASSERT_EQ(rbFs.getCheckpointSequenceNumber(), seqK, "rollback must land strictly on seqNo K");
            ASSERT_FALSE(rbFs.fileExists(L"\\torn_only.txt"), "tx K+1 file must not exist after rollback to K");
            std::vector<uint8_t> rd(stablePayload.size());
            size_t br = 0;
            ASSERT_TRUE(titanrefs::IsSuccess(rbFs.readFile(L"\\stable.txt", 0, rd, br)), "read stable.txt after rollback");
            ASSERT_EQ(std::string(rd.begin(), rd.end()), stablePayload, "stable.txt must be bit-exact from tx K");
            rbFs.unmount();
        }

        // Restore K+1's Object Table root and now tear Slot A (active CHKP CRC64 invalid) while Slot B holds K
        dev->getRawStorage()[objRootK1Off + 128] = origObjByte;
        std::memset(dev->getRawStorage().data() + slotAOff + 64, 0xA5, 512);

        {
            titanrefs::RefsFileSystem rbFs2;
            ASSERT_TRUE(titanrefs::IsSuccess(rbFs2.mount(dev)), "mount MUST roll back when active CHKP slot is torn");
            ASSERT_EQ(rbFs2.getCheckpointSequenceNumber(), seqK, "active CHKP torn rollback must select prior valid seqNo K");
            ASSERT_FALSE(rbFs2.fileExists(L"\\torn_only.txt"), "torn tx K+1 must not leak into seqNo K");

            // Self-heal torn Slot A from valid Slot B (K), verify 100% clean scrub
            titanrefs::RefsScrubReport rep{};
            ASSERT_TRUE(titanrefs::IsSuccess(rbFs2.repair(rep)), "repair() must heal torn CHKP slot from prior valid CHKP");
            ASSERT_EQ(rep.totalErrors, 0ULL, "repaired dual-checkpoint volume must scrub 100% clean");
            ASSERT_TRUE(rep.primaryCheckpointValid && rep.secondaryCheckpointValid, "both CHKP slots valid after repair");
            rbFs2.unmount();
        }
    }

    // ------------------------------------------------------------------------
    // Part B: 250+ Deterministic PRNG Fuzz Buffers Against VBR / SB (0x1E) / CHKP / ALOC / MSB+ Parsers
    // ------------------------------------------------------------------------
    auto baseDev = std::make_shared<titanrefs::MemoryBlockDevice>("RefsFuzzBase", 4096, 4096); // 16 MiB = 256x 64KiB clusters
    titanrefs::RefsCheckpoint baseCk{};
    {
        titanrefs::RefsFileSystem baseFs;
        ASSERT_TRUE(titanrefs::IsSuccess(baseFs.format(baseDev, 65536, L"FUZZ_BASE")), "fuzz base format");
        ASSERT_TRUE(titanrefs::IsSuccess(baseFs.createDirectory(L"\\FuzzDir")), "fuzz base mkdir");
        size_t w = 0;
        std::vector<uint8_t> data(8192, 0x3C);
        ASSERT_TRUE(titanrefs::IsSuccess(baseFs.writeFile(L"\\FuzzDir\\blob.bin", 0, data, w)), "fuzz base write");
        baseCk = baseFs.getActiveCheckpointSnapshot();
        baseFs.unmount();
    }

    const uint64_t totalClusters = 256ULL;
    const uint32_t pageSize = titanrefs::REFS_PAGE_SIZE_64K;
    const uint64_t sb1Off = titanrefs::REFS_PRIMARY_SUPERBLOCK_LCN * 65536ULL;
    const uint64_t sb2Off = (totalClusters - 3ULL) * 65536ULL;
    const uint64_t sb3Off = (totalClusters - 2ULL) * 65536ULL;
    const uint64_t ck1Off = titanrefs::REFS_PRIMARY_CHECKPOINT_LCN * 65536ULL;
    const uint64_t ck2Off = (totalClusters - 4ULL) * 65536ULL;

    auto fuzzDev = std::make_shared<titanrefs::MemoryBlockDevice>("RefsFuzzScratch", 4096, 4096);
    for (int iter = 0; iter < 250; ++iter) {
        fuzzDev->getRawStorage() = baseDev->getRawStorage();
        auto& raw = fuzzDev->getRawStorage();
        const int mode = iter % 6;

        if (mode == 0) {
            // Fuzz Primary & Backup VBRs (including CRC64-stamped invalid totalSectors=0/1/10 underflow traps!)
            titanrefs::RefsBootSector vbr{};
            std::memcpy(&vbr, raw.data(), sizeof(vbr));
            const int sub = (iter / 6) % 5;
            if (sub == 0) {
                for (size_t i = 0; i < 512; ++i) raw[i] = rng.nextByte();
                std::memcpy(raw.data() + (4095ULL * 4096ULL), raw.data(), 512);
            } else if (sub == 1) {
                vbr.totalSectors = 1; // totalClusters = 0 -> tests totalClusters - 3 underflow guard!
                vbr.vbrChecksum = titanrefs::RefsFileSystem::computeVbrChecksum(vbr);
                std::memcpy(raw.data(), &vbr, sizeof(vbr));
                std::memcpy(raw.data() + (4095ULL * 4096ULL), &vbr, sizeof(vbr));
            } else if (sub == 2) {
                vbr.totalSectors = 32; // totalClusters = 2 (< REFS_MIN_CLUSTERS) -> underflow guard!
                vbr.vbrChecksum = titanrefs::RefsFileSystem::computeVbrChecksum(vbr);
                std::memcpy(raw.data(), &vbr, sizeof(vbr));
                std::memcpy(raw.data() + (4095ULL * 4096ULL), &vbr, sizeof(vbr));
            } else if (sub == 3) {
                vbr.totalSectors = UINT64_MAX;
                vbr.vbrChecksum = titanrefs::RefsFileSystem::computeVbrChecksum(vbr);
                std::memcpy(raw.data(), &vbr, sizeof(vbr));
                std::memcpy(raw.data() + (4095ULL * 4096ULL), &vbr, sizeof(vbr));
            } else {
                vbr.bytesPerSector = (iter & 1) ? 512u : 0u;
                vbr.sectorsPerCluster = rng.next32() % 64u;
                vbr.vbrChecksum = titanrefs::RefsFileSystem::computeVbrChecksum(vbr);
                std::memcpy(raw.data(), &vbr, sizeof(vbr));
                std::memcpy(raw.data() + (4095ULL * 4096ULL), &vbr, sizeof(vbr));
            }
        } else if (mode == 1) {
            // Fuzz Primary (0x1E) & Backup Superblocks (raw + CRC64-stamped bogus geometry/LCNs)
            const uint64_t sbOffs[3] = { sb1Off, sb2Off, sb3Off };
            for (uint64_t off : sbOffs) {
                std::vector<uint8_t> page(raw.begin() + static_cast<std::ptrdiff_t>(off),
                                          raw.begin() + static_cast<std::ptrdiff_t>(off + pageSize));
                if (iter & 1) {
                    titanrefs::RefsSuperblock sb{};
                    std::memcpy(&sb, page.data(), sizeof(sb));
                    sb.primaryCheckpointLcn = rng.next64();
                    sb.secondaryCheckpointLcn = rng.next64();
                    sb.totalClusters = (iter & 2) ? rng.next64() : totalClusters;
                    sb.metadataPageSize = (iter & 4) ? (rng.next32() & 0xFFFFu) : pageSize;
                    std::memcpy(page.data(), &sb, sizeof(sb));
                    stampRefsPageCrc(page);
                } else {
                    for (int k = 0; k < 32; ++k) page[rng.next32() % pageSize] ^= rng.nextByte();
                }
                std::memcpy(raw.data() + off, page.data(), pageSize);
            }
        } else if (mode == 2) {
            // Fuzz Dual Checkpoints (CHKP) with huge tree heights, huge allocatorPageCount, OOB root LCNs
            const uint64_t ckOffs[2] = { ck1Off, ck2Off };
            for (uint64_t off : ckOffs) {
                std::vector<uint8_t> page(raw.begin() + static_cast<std::ptrdiff_t>(off),
                                          raw.begin() + static_cast<std::ptrdiff_t>(off + pageSize));
                titanrefs::RefsCheckpoint ck{};
                std::memcpy(&ck, page.data(), sizeof(ck));
                const int sub = (iter / 6) % 4;
                if (sub == 0) {
                    ck.objectTableLevels = 100000u; // Stack overflow trap!
                } else if (sub == 1) {
                    ck.allocatorPageCount = UINT32_MAX;
                } else if (sub == 2) {
                    ck.objectTableRootLcn = rng.next64();
                    ck.rootDirTreeRootLcn = rng.next64();
                } else {
                    for (int k = 0; k < 24; ++k) page[64 + (rng.next32() % 256u)] ^= rng.nextByte();
                }
                if (sub != 3) {
                    std::memcpy(page.data(), &ck, sizeof(ck));
                }
                stampRefsPageCrc(page);
                std::memcpy(raw.data() + off, page.data(), pageSize);
            }
        } else if (mode == 3) {
            // Fuzz ALOC Bitmap Page (CRC64-stamped clusterBitCount=UINT64_MAX overflow, misaligned startBit, self-cycle)
            const uint64_t alocOff = baseCk.allocatorBitmapRootLcn * 65536ULL;
            std::vector<uint8_t> page(raw.begin() + static_cast<std::ptrdiff_t>(alocOff),
                                      raw.begin() + static_cast<std::ptrdiff_t>(alocOff + pageSize));
            titanrefs::RefsAllocPageHeader ah{};
            std::memcpy(&ah, page.data(), sizeof(ah));
            const int sub = (iter / 6) % 4;
            if (sub == 0) {
                ah.firstClusterBit = 0;
                ah.clusterBitCount = UINT64_MAX;
            } else if (sub == 1) {
                ah.firstClusterBit = 1;
                ah.clusterBitCount = UINT64_MAX; // firstClusterBit + clusterBitCount wraps to 0!
            } else if (sub == 2) {
                ah.nextPageLcn = baseCk.allocatorBitmapRootLcn; // self-cycle!
            } else {
                ah.clusterBitCount = 0;
            }
            std::memcpy(page.data(), &ah, sizeof(ah));
            stampRefsPageCrc(page);
            std::memcpy(raw.data() + alocOff, page.data(), pageSize);
        } else if (mode == 4) {
            // Fuzz MSB+ Object Table B+tree page (CRC64-stamped huge entryCount, OOB slots, huge RefsDiskExtentRun clusterCount!)
            const uint64_t objOff = baseCk.objectTableRootLcn * 65536ULL;
            std::vector<uint8_t> page(raw.begin() + static_cast<std::ptrdiff_t>(objOff),
                                      raw.begin() + static_cast<std::ptrdiff_t>(objOff + pageSize));
            titanrefs::RefsBTreeNodeHeader nh{};
            std::memcpy(&nh, page.data(), sizeof(nh));
            const int sub = (iter / 6) % 5;
            if (sub == 0) {
                nh.entryCount = 0xFFFFFFFFu;
                std::memcpy(page.data(), &nh, sizeof(nh));
            } else if (sub == 1) {
                // Corrupt first slot's recordOffset/lengths to test OOB & overflow
                titanrefs::RefsBTreeSlot slot{};
                slot.recordOffset = 0xFFFFFFF0u;
                slot.keyLength = 0xFFFFu;
                slot.valLength = 0xFFFFu;
                std::memcpy(page.data() + sizeof(titanrefs::RefsBTreeNodeHeader), &slot, sizeof(slot));
            } else if (sub == 2) {
                // Inject monstrous RefsDiskExtentRun::clusterCount = UINT64_MAX (tests scrubDeviceLocked DoS/OOM guard!)
                for (uint32_t s = 0; s < nh.entryCount; ++s) {
                    titanrefs::RefsBTreeSlot slot{};
                    std::memcpy(&slot, page.data() + sizeof(titanrefs::RefsBTreeNodeHeader) + static_cast<size_t>(s) * sizeof(slot), sizeof(slot));
                    if (slot.keyLength == 17 && slot.valLength == sizeof(titanrefs::RefsDiskExtentRun)) {
                        titanrefs::RefsDiskExtentRun run{};
                        std::memcpy(&run, page.data() + slot.recordOffset + slot.keyLength, sizeof(run));
                        run.clusterCount = (iter & 1) ? UINT64_MAX : 500000000ULL;
                        run.vcn = UINT64_MAX - 2ULL;
                        std::memcpy(page.data() + slot.recordOffset + slot.keyLength, &run, sizeof(run));
                    }
                }
            } else if (sub == 3) {
                nh.level = 99;
                std::memcpy(page.data(), &nh, sizeof(nh));
            } else {
                for (int k = 0; k < 20; ++k) {
                    page[sizeof(titanrefs::RefsBTreeNodeHeader) + (rng.next32() % (pageSize - sizeof(titanrefs::RefsBTreeNodeHeader)))] ^= rng.nextByte();
                }
            }
            stampRefsPageCrc(page);
            std::memcpy(raw.data() + objOff, page.data(), pageSize);
        } else {
            // Fuzz MSB+ Root Directory B+tree page (self-loop parentId == childObjectId, invalid nameLen) + CompressionEngine
            const uint64_t dirOff = baseCk.rootDirTreeRootLcn * 65536ULL;
            std::vector<uint8_t> page(raw.begin() + static_cast<std::ptrdiff_t>(dirOff),
                                      raw.begin() + static_cast<std::ptrdiff_t>(dirOff + pageSize));
            titanrefs::RefsBTreeNodeHeader nh{};
            std::memcpy(&nh, page.data(), sizeof(nh));
            if (nh.entryCount > 0) {
                titanrefs::RefsBTreeSlot slot{};
                std::memcpy(&slot, page.data() + sizeof(titanrefs::RefsBTreeNodeHeader), sizeof(slot));
                if (slot.recordOffset + slot.keyLength + sizeof(titanrefs::RefsDiskDirEntry) <= pageSize) {
                    titanrefs::RefsDiskDirEntry de{};
                    std::memcpy(&de, page.data() + slot.recordOffset + slot.keyLength, sizeof(de));
                    de.childObjectId = (iter & 1) ? titanrefs::REFS_TABLE_ROOT_DIRECTORY : 0xDEADBEEFULL;
                    std::memcpy(page.data() + slot.recordOffset + slot.keyLength, &de, sizeof(de));
                }
            }
            stampRefsPageCrc(page);
            std::memcpy(raw.data() + dirOff, page.data(), pageSize);

            // Also fuzz CompressionEngine LZ4 & RLE
            std::vector<uint8_t> csrc(rng.next32() % 200u), cdst(rng.next32() % 300u, 0);
            for (auto& b : csrc) b = rng.nextByte();
            (void)titanrefs::CompressionEngine::DecompressLZ4(csrc, cdst);
            (void)titanrefs::CompressionEngine::DecompressRLE(csrc, cdst);
        }

        // Exercise mount(), scrub(), and repair() against fuzzed volume: must NEVER crash/OOB/UB/leak!
        titanrefs::RefsFileSystem probe;
        if (titanrefs::IsSuccess(probe.mount(fuzzDev))) {
            std::vector<uint8_t> rd(128, 0);
            size_t br = 0;
            (void)probe.readFile(L"\\FuzzDir\\blob.bin", 0, rd, br);
            probe.unmount();
        }
        titanrefs::RefsScrubReport scrubRep{};
        (void)probe.scrub(fuzzDev, scrubRep);
        titanrefs::RefsScrubReport repairRep{};
        (void)probe.repair(fuzzDev, repairRep);
    }

    std::cout << "    [PASS] Wave-10 Dual CHKP torn-write rollback & 250+ VBR/SB/CHKP/ALOC/MSB+ PRNG fuzz inputs verified\n";
}

int main(int argc, char* argv[]) {
    std::cout << "========================================================\n"
              << "TitanReFS Clean-Room Verification Suite (v3.12)\n"
              << "========================================================\n";

    const std::vector<std::pair<std::string, std::function<void()>>> tests = {
        {"CRC32C_Castagnoli",                       Test_CRC32C_Castagnoli},
        {"ReFS_Format_And_Mount",                   Test_ReFS_Format_And_Mount},
        {"ReFS_File_IO_And_IntegrityStreams",       Test_ReFS_File_IO_And_IntegrityStreams},
        {"ReFS_Block_Cloning",                      Test_ReFS_Block_Cloning},
        {"ReFS_Directory_Lifecycle",                Test_ReFS_Directory_Lifecycle},
        {"ReFS_Extended_File_Ops",                  Test_ReFS_Extended_File_Ops},
        {"Compression_LZ4_And_RLE",                 Test_Compression_LZ4_And_RLE},
        {"Hardening_Regressions",                   Test_Hardening_Regressions},
        {"OnDisk_VBR_Superblock_Checkpoint_Layout", Test_OnDisk_VBR_Superblock_Checkpoint_Layout},
        {"Cold_Remount_Persistence_MemoryAndFile",  Test_Cold_Remount_Persistence_MemoryAndFile},
        {"MultiSession_Incremental_Persistence",    Test_MultiSession_Incremental_Persistence},
        {"Real_OnDisk_BitRot_Scrub_And_Recovery",   Test_Real_OnDisk_BitRot_Scrub_And_Recovery},
        {"MultiLevel_BTree_4K_Clusters",            Test_MultiLevel_BTree_4K_Clusters},
        {"Wave10_MultiLevel_MSBPlus_And_ALOC_Stress", Test_Wave10_MultiLevel_MSBPlus_And_ALOC_Stress},
        {"Wave10_DualCHKP_TornWrite_And_Parser_Fuzzing", Test_Wave10_DualCHKP_TornWrite_And_Parser_Fuzzing}
    };

    std::string filter;
    for (int i = 1; i < argc; ++i) {
        if (std::string(argv[i]) == "--test" && i + 1 < argc) {
            filter = argv[++i];
        }
    }

    size_t ran = 0;
    for (const auto& [name, fn] : tests) {
        if (!filter.empty() && filter != name) continue;
        fn();
        ++ran;
    }

    if (ran == 0) {
        std::cerr << "[FAIL] No test matched filter: " << filter << "\n";
        return 1;
    }

    std::cout << "========================================================\n"
              << "[+] All " << ran << " TitanReFS unit test(s) passed successfully (100% Green)\n"
              << "========================================================\n";
    return 0;
}
