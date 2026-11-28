#include "titanrefs/refs.hpp"
#include "titanrefs/compression.hpp"
#include "titanrefs/ipc.hpp"
#ifdef _WIN32
#include "titanrefs/winfsp_bridge.hpp"
#endif
#include <iostream>
#include <cassert>
#include <vector>
#include <string>
#include <cstring>
#include <climits>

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

void Test_CRC32C_Castagnoli() {
    std::cout << "[*] Running Test_CRC32C_Castagnoli...\n";
    // 32 bytes of zeros
    std::vector<uint8_t> zeros(32, 0);
    uint32_t c1 = titanrefs::Crc32c::Compute(zeros);
    ASSERT_TRUE(c1 != 0, "CRC32C of 32 zeros must not be zero");

    // Standard RFC 3720 check string: "123456789"
    const char* str = "123456789";
    uint32_t c2 = titanrefs::Crc32c::Compute(str, std::strlen(str));
    // Known Castagnoli CRC32C of "123456789" is 0xE3069283
    ASSERT_EQ(c2, 0xE3069283u, "Castagnoli CRC32C test vector mismatch");
    std::cout << "    [PASS] Castagnoli CRC32C verified with RFC 3720 test vector (0xE3069283)\n";
}

void Test_ReFS_Format_And_Mount() {
    std::cout << "[*] Running Test_ReFS_Format_And_Mount...\n";
    auto dev = std::make_shared<titanrefs::MemoryBlockDevice>("RamDisk", 16384, 4096); // 64 MB
    titanrefs::RefsFileSystem fs;

    auto st = fs.format(*dev, 65536, L"TEST_REFS");
    ASSERT_TRUE(titanrefs::IsSuccess(st), "Formatting must succeed");

    titanrefs::REFS_VOLUME_DATA_BUFFER info{};
    st = fs.getVolumeInformation(info);
    ASSERT_TRUE(titanrefs::IsSuccess(st), "Querying volume info must succeed");
    ASSERT_EQ(info.bytesPerSector, 4096u, "Sector size must be 4096");
    ASSERT_EQ(info.bytesPerCluster, 65536u, "Cluster size must be 65536");
    ASSERT_EQ(info.majorVersion, 3, "Major version must be 3");

    fs.unmount();
    ASSERT_TRUE(!fs.isMounted(), "Volume must be unmounted");

    // Re-mount
    st = fs.mount(dev);
    ASSERT_TRUE(titanrefs::IsSuccess(st), "Re-mounting formatted volume must succeed");
    std::cout << "    [PASS] ReFS volume formatted and remounted successfully\n";
}

void Test_ReFS_File_IO_And_IntegrityStreams() {
    std::cout << "[*] Running Test_ReFS_File_IO_And_IntegrityStreams...\n";
    auto dev = std::make_shared<titanrefs::MemoryBlockDevice>("RamDisk", 16384, 4096);
    titanrefs::RefsFileSystem fs;
    fs.format(*dev, 65536, L"INTEGRITY_TEST");

    // Create file with integrity stream
    auto st = fs.createFile(L"\\test_data.bin", titanrefs::FILE_ATTR_ARCHIVE | titanrefs::FILE_ATTR_INTEGRITY_STREAM, 0);
    ASSERT_TRUE(titanrefs::IsSuccess(st), "createFile must succeed");

    std::vector<uint8_t> payload = {0xDE, 0xAD, 0xBE, 0xEF, 0x01, 0x02, 0x03, 0x04};
    size_t written = 0;
    st = fs.writeFile(L"\\test_data.bin", 0, payload, written);
    ASSERT_TRUE(titanrefs::IsSuccess(st), "writeFile must succeed");
    ASSERT_EQ(written, payload.size(), "Written size must match payload size");

    // Read back
    std::vector<uint8_t> readBuf(payload.size());
    size_t bytesRead = 0;
    st = fs.readFile(L"\\test_data.bin", 0, readBuf, bytesRead);
    ASSERT_TRUE(titanrefs::IsSuccess(st), "readFile must succeed");
    ASSERT_EQ(bytesRead, payload.size(), "Read size must match payload size");
    ASSERT_TRUE(std::memcmp(readBuf.data(), payload.data(), payload.size()) == 0, "Data read must match data written");

    // Inject bit-rot corruption
    st = fs.corruptFileData(L"\\test_data.bin", 2);
    ASSERT_TRUE(titanrefs::IsSuccess(st), "corruptFileData must succeed");

    // Read back must now fail with DataChecksumError
    st = fs.readFile(L"\\test_data.bin", 0, readBuf, bytesRead);
    ASSERT_EQ(st, titanrefs::Status::DataChecksumError, "readFile must detect bit-rot and return STATUS_DATA_CHECKSUM_ERROR");

    // Scrubber must identify the corrupted file
    std::vector<std::wstring> corrupted;
    fs.scrubIntegrityStreams(corrupted);
    ASSERT_EQ(corrupted.size(), 1u, "Scrubber must report exactly 1 corrupted file");
    ASSERT_TRUE(corrupted[0] == L"\\test_data.bin", "Corrupted filename must match");
    std::cout << "    [PASS] Integrity streams and bit-rot detection verified\n";
}

void Test_ReFS_Block_Cloning() {
    std::cout << "[*] Running Test_ReFS_Block_Cloning...\n";
    auto dev = std::make_shared<titanrefs::MemoryBlockDevice>("RamDisk", 16384, 4096);
    titanrefs::RefsFileSystem fs;
    fs.format(*dev, 65536, L"CLONE_TEST");

    // Create source file
    std::vector<uint8_t> sourceData(4096, 0xAA);
    size_t written = 0;
    fs.writeFile(L"\\source_vm.vhdx", 0, sourceData, written);

    // Create target file
    fs.createFile(L"\\clone_vm.vhdx", titanrefs::FILE_ATTR_ARCHIVE, 0);

    // Duplicate extents (FSCTL_DUPLICATE_EXTENTS_TO_FILE)
    auto st = fs.duplicateExtents(L"\\source_vm.vhdx", 0, L"\\clone_vm.vhdx", 0, 4096);
    ASSERT_TRUE(titanrefs::IsSuccess(st), "duplicateExtents must succeed");

    // Verify clone content
    std::vector<uint8_t> cloneData(4096, 0);
    size_t bytesRead = 0;
    fs.readFile(L"\\clone_vm.vhdx", 0, cloneData, bytesRead);
    ASSERT_EQ(bytesRead, 4096u, "Cloned file must read 4096 bytes");
    ASSERT_TRUE(std::memcmp(cloneData.data(), sourceData.data(), 4096) == 0, "Cloned data must match source data exactly");
    std::cout << "    [PASS] Block Cloning (FSCTL_DUPLICATE_EXTENTS_TO_FILE) verified\n";
}

void Test_ReFS_Directory_Lifecycle() {
    std::cout << "[*] Running Test_ReFS_Directory_Lifecycle...\n";
    auto dev = std::make_shared<titanrefs::MemoryBlockDevice>("RamDisk", 16384, 4096);
    titanrefs::RefsFileSystem fs;
    fs.format(*dev, 65536, L"DIR_TEST");

    // Create nested dirs
    auto st = fs.createDirectory(L"\\Storage");
    ASSERT_TRUE(titanrefs::IsSuccess(st), "createDirectory must succeed");

    st = fs.createFile(L"\\Storage\\doc.txt", titanrefs::FILE_ATTR_ARCHIVE, 0);
    ASSERT_TRUE(titanrefs::IsSuccess(st), "createFile inside directory must succeed");

    // Attempting to remove non-empty directory must fail with DirectoryNotEmpty
    st = fs.removeDirectory(L"\\Storage");
    ASSERT_EQ(st, titanrefs::Status::DirectoryNotEmpty, "removeDirectory on non-empty directory must fail");

    // Recursive removal must succeed
    st = fs.removeDirectoryRecursive(L"\\Storage");
    ASSERT_TRUE(titanrefs::IsSuccess(st), "removeDirectoryRecursive must succeed");

    // File inside removed directory must no longer exist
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
    fs.format(*dev, 65536, L"EXT_TEST");

    fs.createDirectory(L"\\FolderA");
    fs.createFile(L"\\FolderA\\original.txt", titanrefs::FILE_ATTR_ARCHIVE, 128);

    // List directory
    std::vector<titanrefs::RefsFileRecord> records;
    ASSERT_TRUE(fs.listDirectory(L"\\FolderA", records), "listDirectory must succeed");
    ASSERT_EQ(records.size(), 1, "FolderA must have 1 file");

    // Rename file
    auto st = fs.renameFile(L"\\FolderA\\original.txt", L"\\FolderA\\renamed.txt", false);
    ASSERT_TRUE(titanrefs::IsSuccess(st), "renameFile must succeed");
    ASSERT_TRUE(fs.fileExists(L"\\FolderA\\renamed.txt"), "renamed.txt must exist");
    ASSERT_FALSE(fs.fileExists(L"\\FolderA\\original.txt"), "original.txt must not exist");

    // Resize file
    st = fs.setFileSize(L"\\FolderA\\renamed.txt", 256);
    ASSERT_TRUE(titanrefs::IsSuccess(st), "setFileSize must succeed");
    titanrefs::RefsFileRecord rec;
    ASSERT_TRUE(fs.getFileRecord(L"\\FolderA\\renamed.txt", rec), "getFileRecord must succeed");
    ASSERT_EQ(rec.size, 256, "file size must be 256");

    // Set attributes
    st = fs.setFileAttributes(L"\\FolderA\\renamed.txt", titanrefs::FILE_ATTR_READONLY | titanrefs::FILE_ATTR_INTEGRITY_STREAM);
    ASSERT_TRUE(titanrefs::IsSuccess(st), "setFileAttributes must succeed");
    ASSERT_TRUE(fs.getFileRecord(L"\\FolderA\\renamed.txt", rec), "getFileRecord must succeed");
    ASSERT_TRUE(rec.integrityStream, "integrity stream must be enabled");

    std::cout << "    [PASS] Extended operations (list, rename, resize, attributes) verified\n";
}

void Test_Compression_LZ4_And_RLE() {
    std::cout << "[*] Running Test_Compression_LZ4_And_RLE...\n";
    // 1. Test RLE on all-zero block
    std::vector<uint8_t> zeros(65536, 0);
    std::vector<uint8_t> rleCompressed;
    size_t rleSz = titanrefs::CompressionEngine::CompressRLE(zeros, rleCompressed);
    ASSERT_EQ(rleSz, 9u, "All-zero RLE block must compress to 9 bytes");

    std::vector<uint8_t> rleDecomp(65536, 0xFF);
    bool ok = titanrefs::CompressionEngine::DecompressRLE(rleCompressed, rleDecomp);
    ASSERT_TRUE(ok, "RLE decompression must succeed");
    ASSERT_TRUE(titanrefs::CompressionEngine::IsAllZero(rleDecomp), "Decompressed RLE block must be all zeros");

    // 2. Test LZ4 on repetitive text data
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
        std::vector<uint8_t> raw(sz);
        for (size_t i = 0; i < sz; ++i) raw[i] = static_cast<uint8_t>('A' + i);
        std::vector<uint8_t> comp;
        titanrefs::CompressionEngine::CompressLZ4(raw, comp);
        std::vector<uint8_t> decomp(sz, 0xCC);
        ASSERT_TRUE(titanrefs::CompressionEngine::DecompressLZ4(comp, decomp), "LZ4 tiny round-trip must succeed");
        ASSERT_TRUE(decomp == raw, "LZ4 tiny data must match");
    }
    {
        // Token: 1 literal ('X'), matchLen=0(+4), offset=0 (invalid)
        std::vector<uint8_t> badZeroOff = {0x10, 'X', 0x00, 0x00};
        std::vector<uint8_t> out(16, 0);
        ASSERT_FALSE(titanrefs::CompressionEngine::DecompressLZ4(badZeroOff, out), "LZ4 offset==0 must fail");

        // Token: 1 literal ('X'), offset=50 (> written 1 byte)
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

        // Zero out sectorsPerCluster in boot sector
        auto& raw = dev->getRawStorage();
        titanrefs::RefsBootSector boot{};
        std::memcpy(&boot, raw.data(), sizeof(boot));
        boot.sectorsPerCluster = 0;
        std::memcpy(raw.data(), &boot, sizeof(boot));
        ASSERT_EQ(fs.mount(dev), titanrefs::Status::CorruptVolume, "mount must reject sectorsPerCluster == 0");

        // Restore sectorsPerCluster, zero bytesPerSector
        boot.sectorsPerCluster = 16;
        boot.bytesPerSector = 0;
        std::memcpy(raw.data(), &boot, sizeof(boot));
        ASSERT_EQ(fs.mount(dev), titanrefs::Status::CorruptVolume, "mount must reject bytesPerSector == 0");
    }

    // 4. Full-structure Superblock & Checkpoint CRC64 verification
    {
        auto dev = std::make_shared<titanrefs::MemoryBlockDevice>("CsumDisk", 16384, 4096);
        titanrefs::RefsFileSystem fs;
        ASSERT_TRUE(titanrefs::IsSuccess(fs.format(*dev, 65536, L"CSUM_TEST")), "format must succeed");
        fs.unmount();

        // Corrupt a byte deep inside BOTH primary (LBA 32) and backup (LBA 64) checkpoints (byte 120 > old 80B hash window!)
        auto& raw = dev->getRawStorage();
        raw[32ULL * 4096ULL + 120] ^= 0x55;
        raw[64ULL * 4096ULL + 120] ^= 0x55;
        ASSERT_EQ(fs.mount(dev), titanrefs::Status::DataChecksumError,
                  "mount must detect corruption past byte 80 in both checkpoints via full-struct CRC64");

        // Restore backup checkpoint -> mount must succeed via backup fallback
        raw[64ULL * 4096ULL + 120] ^= 0x55;
        ASSERT_TRUE(titanrefs::IsSuccess(fs.mount(dev)), "mount must recover using intact backup checkpoint");
        bool pSb = false, bSb = false, pCk = false, bCk = false;
        ASSERT_TRUE(titanrefs::IsSuccess(fs.verifyOnDiskMetadata(pSb, bSb, pCk, bCk)), "verifyOnDiskMetadata must pass with healthy backup");
        ASSERT_TRUE(pSb && bSb && !pCk && bCk, "verifyOnDiskMetadata must report corrupt primary checkpoint and healthy backup");
        fs.unmount();

        // Corrupt byte 200 (deep in padding > old 32B hash window!) in BOTH superblocks (LBA 30 & 62)
        raw[30ULL * 4096ULL + 200] ^= 0xAA;
        raw[62ULL * 4096ULL + 200] ^= 0xAA;
        ASSERT_EQ(fs.mount(dev), titanrefs::Status::DataChecksumError,
                  "mount must detect corruption past byte 32 in both superblocks via full-struct CRC64");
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
        // Overflow in duplicateExtents
        ASSERT_EQ(fs.duplicateExtents(L"\\clone.bin", 0, L"\\clone.bin", INT64_MAX - 2, 4),
                  titanrefs::Status::InvalidParameter, "duplicateExtents must reject dstOffset+byteCount overflow");
        ASSERT_EQ(fs.duplicateExtents(L"\\clone.bin", INT64_MAX - 2, L"\\clone.bin", 0, 4),
                  titanrefs::Status::InvalidParameter, "duplicateExtents must reject srcOffset+byteCount overflow");

        // Overlapping same-file copy: copy [0..6) ("ABCDEF") to [2..8) -> "ABABCDEF"
        ASSERT_TRUE(titanrefs::IsSuccess(fs.duplicateExtents(L"\\clone.bin", 0, L"\\clone.bin", 2, 6)),
                    "overlapping same-file duplicateExtents must succeed");
        std::vector<uint8_t> readBack(8, 0);
        size_t nRead = 0;
        ASSERT_TRUE(titanrefs::IsSuccess(fs.readFile(L"\\clone.bin", 0, readBack, nRead)), "readFile after memmove clone must succeed");
        std::string actual(readBack.begin(), readBack.end());
        ASSERT_EQ(actual, std::string("ABABCDEF"), "overlapping duplicateExtents must preserve exact memmove semantics");
    }

    // 6. Directory renameFile() updating childNames + subtree cycle rejection
    {
        auto dev = std::make_shared<titanrefs::MemoryBlockDevice>("RenDisk", 16384, 4096);
        titanrefs::RefsFileSystem fs;
        ASSERT_TRUE(titanrefs::IsSuccess(fs.format(*dev, 65536, L"REN_TEST")), "format must succeed");

        ASSERT_TRUE(titanrefs::IsSuccess(fs.createDirectory(L"\\DirOld")), "create DirOld");
        ASSERT_TRUE(titanrefs::IsSuccess(fs.createDirectory(L"\\DirOld\\Sub")), "create DirOld\\Sub");
        ASSERT_TRUE(titanrefs::IsSuccess(fs.createFile(L"\\DirOld\\Sub\\leaf.txt", titanrefs::FILE_ATTR_ARCHIVE, 16)), "create leaf.txt");

        // Subtree cycle must be rejected
        ASSERT_EQ(fs.renameFile(L"\\DirOld", L"\\DirOld\\Sub\\Cycle", false), titanrefs::Status::InvalidParameter,
                  "renaming directory into its own subtree must fail");
        // Self-rename must succeed as no-op
        ASSERT_TRUE(titanrefs::IsSuccess(fs.renameFile(L"\\DirOld", L"\\DirOld", false)), "self-rename must succeed");

        // Rename directory and verify listDirectory works at both renamed levels!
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
    // 7. WinFsp 2.1 ABI, Security Descriptor OffsetDacl==0x34, Volume Label Clamping, EOF/Write flags, Long Filename ReadDirectory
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

        // Volume label clamped to 31 WCHARs (62 bytes) without overflowing VolumeLabel[32]
        titanrefs::FSP_FSCTL_VOLUME_INFO volInfo{};
        ASSERT_EQ(titanrefs::WinFspMountSession::CbGetVolumeInfo(&fakeFs, &volInfo), STATUS_SUCCESS, "CbGetVolumeInfo must succeed");
        ASSERT_EQ(volInfo.VolumeLabelLength, static_cast<UINT16>(31 * sizeof(WCHAR)), "Volume label must clamp to 31 WCHARs");
        ASSERT_EQ(volInfo.VolumeLabel[31], static_cast<WCHAR>(0), "Volume label must remain NUL-terminated");

        // CbCreate / CbWrite (WriteToEndOfFile & ConstrainedIo) / CbRead (STATUS_END_OF_FILE)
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

        // WriteToEndOfFile with bogus UINT64_MAX offset must append at size 5!
        ASSERT_EQ(titanrefs::WinFspMountSession::CbWrite(&fakeFs, fileCtx, const_cast<char*>(part2), UINT64_MAX, 5, TRUE, FALSE, &xfer, &fi),
                  STATUS_SUCCESS, "WriteToEndOfFile CbWrite must append cleanly");
        ASSERT_EQ(xfer, 5u, "Append must transfer 5 bytes");
        ASSERT_EQ(fi.FileSize, 10u, "FileSize after append must be 10");

        // ConstrainedIo at offset 8 with length 10 must clamp to 2 bytes and NOT extend file!
        const char part3[] = "1234567890";
        ASSERT_EQ(titanrefs::WinFspMountSession::CbWrite(&fakeFs, fileCtx, const_cast<char*>(part3), 8, 10, FALSE, TRUE, &xfer, &fi),
                  STATUS_SUCCESS, "ConstrainedIo CbWrite must succeed");
        ASSERT_EQ(xfer, 2u, "ConstrainedIo must clamp write to remaining 2 bytes");
        ASSERT_EQ(fi.FileSize, 10u, "ConstrainedIo must not grow FileSize");

        // CbRead at EOF must return STATUS_END_OF_FILE
        char rbuf[16] = {};
        ASSERT_EQ(titanrefs::WinFspMountSession::CbRead(&fakeFs, fileCtx, rbuf, 10, 16, &xfer),
                  STATUS_END_OF_FILE, "CbRead at EOF must return STATUS_END_OF_FILE");
        titanrefs::WinFspMountSession::CbClose(&fakeFs, fileCtx);

        // CbReadDirectory with > 260 WCHAR filename must NOT overflow heap buffer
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

int main() {
    std::cout << "========================================================\n"
              << "TitanReFS Clean-Room Verification Suite (v3.12)\n"
              << "========================================================\n";

    Test_CRC32C_Castagnoli();
    Test_ReFS_Format_And_Mount();
    Test_ReFS_File_IO_And_IntegrityStreams();
    Test_ReFS_Block_Cloning();
    Test_ReFS_Directory_Lifecycle();
    Test_ReFS_Extended_File_Ops();
    Test_Compression_LZ4_And_RLE();
    Test_Hardening_Regressions();

    std::cout << "========================================================\n"
              << "[+] All TitanReFS unit tests passed successfully (100% Green)\n"
              << "========================================================\n";
    return 0;
}
