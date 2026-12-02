#pragma once

#include "titanrefs/types.hpp"
#include "titanrefs/crc32c.hpp"
#include "titanrefs/device.hpp"
#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <cwctype>
#include <limits>
#include <map>
#include <memory>
#include <mutex>
#include <ratio>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <tuple>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace titanrefs {

// ============================================================================
// ReFS 3.x On-Disk Structural Signatures & Constants
// ============================================================================

inline constexpr uint16_t REFS_BOOT_SIGNATURE           = 0xAA55;
inline constexpr uint32_t REFS_SUPERBLOCK_SIG           = 0x42505553; // "SUPB" (ReFS 3.x canonical)
inline constexpr uint32_t REFS_CHECKPOINT_SIG           = 0x504B4843; // "CHKP" (ReFS 3.x canonical)
inline constexpr uint32_t REFS_MSBPLUS_SIG              = 0x2B42534D; // "MSB+" (ReFS 3.x B+tree page)
inline constexpr uint32_t REFS_NODE_SIG                 = REFS_MSBPLUS_SIG;
inline constexpr uint32_t REFS_ALLOC_SIG                = 0x434F4C41; // "ALOC" (Allocator Bitmap page)
inline constexpr uint32_t REFS_CONTAINER_SIG            = 0x52544E43; // "CNTR" (Container Table page)

inline constexpr uint16_t REFS_MAJOR_VERSION_3          = 3;
inline constexpr uint16_t REFS_MINOR_VERSION_4          = 4;
inline constexpr uint16_t REFS_MINOR_VERSION_12         = 12;

inline constexpr uint32_t REFS_TABLE_OBJECT_ID          = 0;
inline constexpr uint32_t REFS_TABLE_SCHEMA             = 1;
inline constexpr uint32_t REFS_TABLE_SECURITY           = 2;
inline constexpr uint32_t REFS_TABLE_ALLOCATOR          = 3;
inline constexpr uint32_t REFS_TABLE_ROOT_DIRECTORY     = 4;
inline constexpr uint32_t REFS_TABLE_CONTAINER          = 5;
inline constexpr uint32_t REFS_TABLE_CHECKSUM           = 6;

inline constexpr uint32_t REFS_DEFAULT_CLUSTER_SIZE     = 65536; // 64 KiB default
inline constexpr uint32_t REFS_PAGE_SIZE_64K            = 16384; // 16 KiB ReFS 3.x metadata page
inline constexpr uint32_t REFS_PAGE_SIZE_4K             = 4096;  // 4 KiB ReFS 3.x metadata page

inline constexpr uint64_t REFS_PRIMARY_SUPERBLOCK_LCN   = 0x1E;  // Cluster 30 (canonical ReFS 3.x)
inline constexpr uint64_t REFS_PRIMARY_CHECKPOINT_LCN   = 0x1F;  // Cluster 31 (Checkpoint Slot A)
inline constexpr uint64_t REFS_FIRST_ALLOCATABLE_LCN    = 0x20;  // Cluster 32 (CoW pool start)
inline constexpr uint64_t REFS_MIN_CLUSTERS             = 64;
inline constexpr uint64_t REFS_METADATA_RESERVE_CLUSTERS = 16;

inline constexpr uint32_t REFS_PAGE_FLAG_CHECKSUMMED    = 0x00000001u;
inline constexpr uint32_t REFS_OBJ_FLAG_DIRECTORY       = 0x00000001u;
inline constexpr uint32_t REFS_OBJ_FLAG_INTEGRITY       = 0x00000002u;
inline constexpr uint32_t REFS_EXTENT_FLAG_INTEGRITY    = 0x00000001u;
inline constexpr uint32_t REFS_EXTENT_FLAG_SHARED       = 0x00000002u;

inline constexpr uint8_t  REFS_OBJ_REC_METADATA         = 0x01u;
inline constexpr uint8_t  REFS_OBJ_REC_EXTENT           = 0x02u;

inline constexpr size_t   REFS_MAX_LABEL_CHARS          = 64;
inline constexpr size_t   REFS_MAX_COMPONENT_CHARS      = 1024;
inline constexpr uint64_t REFS_MAX_FILE_SIZE_BYTES      = 256ULL * 1024ULL * 1024ULL;
inline constexpr uint32_t REFS_MAX_BTREE_LEVELS         = 16;

// ============================================================================
// On-Disk Structural Headers (Packed for Exact Binary Layout)
// ============================================================================

#pragma pack(push, 1)

/**
 * @brief ReFS 3.x Volume Boot Record (Primary at Sector 0, Backup at Last Sector).
 */
struct RefsBootSector {
    uint8_t  jmpBoot[3]{0xEB, 0x52, 0x90};
    char     oemId[8]{'R', 'e', 'F', 'S', 0, 0, 0, 0}; // Canonical "ReFS\0\0\0\0"
    uint8_t  zeroPad[7]{0};
    uint32_t bytesPerSector{4096};
    uint32_t sectorsPerCluster{16}; // 16 * 4096 = 64 KiB
    uint64_t totalSectors{0};
    uint64_t volumeSerialNumber{0x8E21F4A0B9C371D5ULL};
    uint16_t majorVersion{REFS_MAJOR_VERSION_3};
    uint16_t minorVersion{REFS_MINOR_VERSION_12};
    uint16_t volumeFlags{0};
    uint16_t reserved1{0};
    uint64_t superblockLba1{0};   // Sector LBA of Primary Superblock (Cluster 0x1E)
    uint64_t superblockLba2{0};   // Sector LBA of Backup Superblock 1 (totalClusters - 3)
    uint64_t superblockLba3{0};   // Sector LBA of Backup Superblock 2 (totalClusters - 2)
    uint64_t backupVbrLba{0};     // Sector LBA of Backup VBR (totalSectors - 1)
    uint64_t vbrChecksum{0};      // CRC64-ECMA over entire 512B VBR (with vbrChecksum == 0)
    uint8_t  bootCode[420]{0};
    uint16_t signature{REFS_BOOT_SIGNATURE};
};
static_assert(sizeof(RefsBootSector) == 512, "RefsBootSector must be 512 bytes");

/**
 * @brief Uniform 64-byte ReFS 3.x Metadata Page Header with Full-Page CRC64.
 */
struct RefsPageHeader {
    uint32_t signature{0};
    uint32_t flags{REFS_PAGE_FLAG_CHECKSUMMED};
    uint64_t virtualClock{1};
    uint64_t selfLcn{0};
    uint64_t seqNo{1};
    uint32_t tableId{0};
    uint32_t pageSize{REFS_PAGE_SIZE_64K};
    uint32_t volumeGuid[4]{0x54495441u, 0x4E524546u, 0x535F5356u, 0x00261001u};
    uint64_t checksum{0};
};
static_assert(sizeof(RefsPageHeader) == 64, "RefsPageHeader must be 64 bytes");
static_assert(offsetof(RefsPageHeader, checksum) == 56, "RefsPageHeader::checksum must be at offset 56");

/**
 * @brief ReFS 3.x Superblock Payload (Primary at Cluster 0x1E, Backups at end of volume).
 */
struct RefsSuperblock {
    RefsPageHeader header{};
    uint32_t majorVersion{REFS_MAJOR_VERSION_3};
    uint32_t minorVersion{REFS_MINOR_VERSION_12};
    uint64_t totalClusters{0};
    uint32_t clusterSize{REFS_DEFAULT_CLUSTER_SIZE};
    uint32_t metadataPageSize{REFS_PAGE_SIZE_64K};
    uint64_t volumeSerialNumber{0};
    uint64_t primaryCheckpointLcn{REFS_PRIMARY_CHECKPOINT_LCN};
    uint64_t secondaryCheckpointLcn{0};
    uint64_t backupSuperblock1Lcn{0};
    uint64_t backupSuperblock2Lcn{0};
    uint64_t latestCheckpointSeq{1};
    uint32_t volumeLabelLen{0};
    uint32_t reserved{0};
    uint16_t volumeLabel[REFS_MAX_LABEL_CHARS]{0};
};
static_assert(sizeof(RefsSuperblock) == 272, "RefsSuperblock must be 272 bytes");

/**
 * @brief ReFS 3.x Dual Atomic Checkpoint Payload (Slot A = 0x1F, Slot B = totalClusters - 4).
 */
struct RefsCheckpoint {
    RefsPageHeader header{};
    uint32_t majorVersion{REFS_MAJOR_VERSION_3};
    uint32_t minorVersion{REFS_MINOR_VERSION_12};
    uint64_t seqNo{1};
    uint64_t virtualClock{1};
    uint64_t nextObjectId{0x600};
    uint64_t totalClusters{0};
    uint64_t freeClusters{0};
    uint64_t objectTableRootLcn{0};
    uint64_t containerTableRootLcn{0};
    uint64_t allocatorBitmapRootLcn{0};
    uint64_t rootDirTreeRootLcn{0};
    uint64_t checksumTreeRootLcn{0};
    uint64_t schemaTableRootLcn{0};
    uint32_t objectTableLevels{0};
    uint32_t containerTableLevels{0};
    uint32_t rootDirTreeLevels{0};
    uint32_t checksumTreeLevels{0};
    uint32_t allocatorPageCount{0};
    uint32_t volumeLabelLen{0};
    uint32_t volumeFlags{0};
    uint32_t reserved{0};
    uint16_t volumeLabel[REFS_MAX_LABEL_CHARS]{0};
};
static_assert(sizeof(RefsCheckpoint) == 320, "RefsCheckpoint must be 320 bytes");

/**
 * @brief ReFS 3.x Allocator Bitmap Page Header ("ALOC").
 */
struct RefsAllocPageHeader {
    RefsPageHeader page{};
    uint64_t firstClusterBit{0};
    uint64_t clusterBitCount{0};
    uint64_t nextPageLcn{0};
    uint64_t reserved{0};
};
static_assert(sizeof(RefsAllocPageHeader) == 96, "RefsAllocPageHeader must be 96 bytes");

/**
 * @brief ReFS 3.x B+Tree Node Page Header ("MSB+").
 */
struct RefsBTreeNodeHeader {
    RefsPageHeader page{};
    uint32_t level{0};           // 0 = Leaf, 1+ = Interior Index Node
    uint32_t entryCount{0};
    uint32_t dataStartOffset{96};
    uint32_t freeSpaceBytes{0};
    uint64_t nextLeafLcn{0};
    uint64_t prevLeafLcn{0};
};
static_assert(sizeof(RefsBTreeNodeHeader) == 96, "RefsBTreeNodeHeader must be 96 bytes");

/**
 * @brief Slotted Page Directory Entry inside an "MSB+" B+Tree Node.
 */
struct RefsBTreeSlot {
    uint32_t recordOffset{0};
    uint16_t keyLength{0};
    uint16_t valLength{0};
};
static_assert(sizeof(RefsBTreeSlot) == 8, "RefsBTreeSlot must be 8 bytes");

/**
 * @brief On-Disk Object Metadata Record (stored in Object Table B+Tree).
 */
struct RefsDiskObjectRecord {
    uint64_t objectId{0};
    uint64_t parentObjectId{0};
    uint32_t attributes{0};
    uint32_t flags{0};
    uint64_t fileSize{0};
    uint64_t allocatedSize{0};
    uint64_t creationTime{0};
    uint64_t lastAccessTime{0};
    uint64_t lastWriteTime{0};
    uint64_t changeTime{0};
    uint64_t wholeFileChecksum{0};
    uint32_t extentCount{0};
    uint32_t reserved{0};
};
static_assert(sizeof(RefsDiskObjectRecord) == 88, "RefsDiskObjectRecord must be 88 bytes");

/**
 * @brief On-Disk File Cluster Run / Extent Descriptor (stored in Object Table B+Tree).
 */
struct RefsDiskExtentRun {
    uint64_t vcn{0};
    uint64_t lcn{0};
    uint64_t clusterCount{0};
    uint32_t flags{0};
    uint32_t reserved{0};
};
static_assert(sizeof(RefsDiskExtentRun) == 32, "RefsDiskExtentRun must be 32 bytes");

/**
 * @brief On-Disk Directory Entry Value (stored in Root Directory B+Tree).
 */
struct RefsDiskDirEntry {
    uint64_t childObjectId{0};
    uint32_t attributes{0};
    uint32_t flags{0};
};
static_assert(sizeof(RefsDiskDirEntry) == 16, "RefsDiskDirEntry must be 16 bytes");

/**
 * @brief On-Disk Cluster Refcount Entry (stored in Container Table B+Tree).
 */
struct RefsDiskRefCountEntry {
    uint64_t lcn{0};
    uint32_t refCount{0};
    uint32_t flags{0};
};
static_assert(sizeof(RefsDiskRefCountEntry) == 16, "RefsDiskRefCountEntry must be 16 bytes");

/**
 * @brief On-Disk Per-Cluster Integrity Checksum Entry (stored in Checksum B+Tree).
 */
struct RefsDiskClusterChecksum {
    uint64_t lcn{0};
    uint64_t crc64{0};
    uint32_t validBytes{0};
    uint32_t flags{0};
};
static_assert(sizeof(RefsDiskClusterChecksum) == 24, "RefsDiskClusterChecksum must be 24 bytes");

/**
 * @brief Block Cloning Request Descriptor (FSCTL_DUPLICATE_EXTENTS_TO_FILE).
 */
struct DUPLICATE_EXTENTS_DATA {
    uint64_t sourceFileHandle{0};
    int64_t  sourceFileOffset{0};
    int64_t  targetFileOffset{0};
    int64_t  byteCount{0};
};

/**
 * @brief ReFS Volume Telemetry & Information Buffer.
 */
struct REFS_VOLUME_DATA_BUFFER {
    uint64_t volumeSerialNumber{0};
    uint64_t numberSectors{0};
    uint64_t totalClusters{0};
    uint64_t freeClusters{0};
    uint32_t bytesPerSector{0};
    uint32_t bytesPerCluster{0};
    uint16_t majorVersion{0};
    uint16_t minorVersion{0};
    uint32_t rootDirectoryTableId{0};
    uint32_t isIntegrityEnabled{1};
};

#pragma pack(pop)

// ============================================================================
// High-Speed Table-Driven CRC64-ECMA & Castagnoli CRC32C Engine
// ============================================================================

namespace detail {

inline constexpr uint64_t CRC64_ECMA_POLY = 0xC96C5795D7870F42ULL;

constexpr std::array<uint64_t, 256> MakeCrc64Table() noexcept {
    std::array<uint64_t, 256> table{};
    for (uint64_t i = 0; i < 256; ++i) {
        uint64_t c = i;
        for (int b = 0; b < 8; ++b) {
            if (c & 1ULL) {
                c = (c >> 1) ^ CRC64_ECMA_POLY;
            } else {
                c >>= 1;
            }
        }
        table[static_cast<size_t>(i)] = c;
    }
    return table;
}

inline constexpr auto CRC64_TABLE = MakeCrc64Table();

} // namespace detail

class RefsChecksum {
public:
    [[nodiscard]] static uint64_t compute64(const uint8_t* buffer, size_t size, uint64_t initial = 0) noexcept {
        uint64_t crc = initial ^ 0xFFFFFFFFFFFFFFFFULL;
        for (size_t i = 0; i < size; ++i) {
            crc = (crc >> 8) ^ detail::CRC64_TABLE[static_cast<size_t>((crc ^ buffer[i]) & 0xFFu)];
        }
        return crc ^ 0xFFFFFFFFFFFFFFFFULL;
    }

    [[nodiscard]] static uint32_t computeCrc32c(const uint8_t* buffer, size_t size, uint32_t initial = 0) noexcept {
        return Crc32c::Compute(buffer, size, initial);
    }
};

// ============================================================================
// Public File Record & On-Disk Scrub Report
// ============================================================================

struct RefsFileRecord {
    std::wstring fileName;
    uint64_t fileId{0};
    uint32_t attributes{FILE_ATTR_ARCHIVE};
    uint64_t size{0};
    uint64_t allocatedSize{0};
    uint64_t dataChecksum{0};
    uint64_t creationTime{0};
    uint64_t lastAccessTime{0};
    uint64_t lastWriteTime{0};
    uint64_t changeTime{0};
    bool isDirectory{false};
    bool integrityStream{true};
    std::vector<RefsDiskExtentRun> extents;
};

struct RefsScrubReport {
    bool primaryVbrValid{false};
    bool backupVbrValid{false};
    bool primarySuperblockValid{false};
    bool backupSuperblock1Valid{false};
    bool backupSuperblock2Valid{false};
    bool primaryCheckpointValid{false};
    bool secondaryCheckpointValid{false};
    uint64_t activeCheckpointSeqNo{0};
    uint64_t metadataPagesScanned{0};
    uint64_t metadataErrors{0};
    uint64_t dataClustersScanned{0};
    uint64_t dataErrors{0};
    uint64_t totalErrors{0};
    uint64_t repairedBlocks{0};
    std::vector<std::wstring> corruptedFiles;
};

// ============================================================================
// Persistent On-Disk CRC64-Verified TitanReFS v3.12 File System Engine
// ============================================================================

class RefsFileSystem {
public:
    RefsFileSystem() = default;

    // ------------------------------------------------------------------------
    // Static Checksum & Geometry Helpers
    // ------------------------------------------------------------------------

    [[nodiscard]] static uint64_t computeVbrChecksum(const RefsBootSector& vbr) noexcept {
        RefsBootSector copy = vbr;
        copy.vbrChecksum = 0;
        return RefsChecksum::compute64(reinterpret_cast<const uint8_t*>(&copy), sizeof(copy));
    }

    [[nodiscard]] static uint64_t computePageChecksum(std::span<const uint8_t> page) noexcept {
        if (page.size() < sizeof(RefsPageHeader)) return 0;
        constexpr size_t kCsumOff = offsetof(RefsPageHeader, checksum);
        constexpr std::array<uint8_t, 8> kZeros{};
        uint64_t crc = RefsChecksum::compute64(page.data(), kCsumOff, 0);
        crc = RefsChecksum::compute64(kZeros.data(), kZeros.size(), crc);
        if (page.size() > kCsumOff + 8) {
            crc = RefsChecksum::compute64(page.data() + kCsumOff + 8, page.size() - (kCsumOff + 8), crc);
        }
        return crc;
    }

    [[nodiscard]] static uint64_t computeSuperblockChecksum(const RefsSuperblock& sb) noexcept {
        RefsSuperblock copy = sb;
        copy.header.checksum = 0;
        return RefsChecksum::compute64(reinterpret_cast<const uint8_t*>(&copy), sizeof(copy));
    }

    [[nodiscard]] static uint64_t computeCheckpointChecksum(const RefsCheckpoint& chkp) noexcept {
        RefsCheckpoint copy = chkp;
        copy.header.checksum = 0;
        return RefsChecksum::compute64(reinterpret_cast<const uint8_t*>(&copy), sizeof(copy));
    }

    [[nodiscard]] static uint64_t alignUpCluster(uint64_t size, uint32_t clusterSize) noexcept {
        if (size == 0 || clusterSize == 0) return 0;
        const uint64_t clusters = ((size - 1) / clusterSize) + 1;
        if (clusters > UINT64_MAX / clusterSize) return UINT64_MAX;
        return clusters * clusterSize;
    }

    [[nodiscard]] static uint64_t currentFileTime() noexcept {
        constexpr uint64_t kEpochDiff100ns = 116444736000000000ULL;
        const auto now = std::chrono::system_clock::now().time_since_epoch();
        const auto ticks = std::chrono::duration_cast<std::chrono::duration<int64_t, std::ratio<1, 10000000>>>(now).count();
        if (ticks < 0) return kEpochDiff100ns;
        return kEpochDiff100ns + static_cast<uint64_t>(ticks);
    }

    // ------------------------------------------------------------------------
    // Format (Writes Real Persistent ReFS 3.x On-Disk Volume Layout)
    // ------------------------------------------------------------------------

    Status format(
        IBlockDevice& dev,
        uint32_t clusterSize = REFS_DEFAULT_CLUSTER_SIZE,
        std::wstring_view volumeLabel = L"Resilient Volume"
    ) {
        std::lock_guard<std::mutex> lock(mutex_);
        device_.reset();
        return formatLocked(dev, clusterSize, volumeLabel);
    }

    Status format(
        std::shared_ptr<IBlockDevice> dev,
        uint32_t clusterSize = REFS_DEFAULT_CLUSTER_SIZE,
        std::wstring_view volumeLabel = L"Resilient Volume"
    ) {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!dev) return Status::InvalidParameter;
        Status st = formatLocked(*dev, clusterSize, volumeLabel);
        if (IsSuccess(st)) {
            device_ = std::move(dev);
            rawDevice_ = device_.get();
        }
        return st;
    }

    // ------------------------------------------------------------------------
    // Cold Mount (Reconstructs 100% of Filesystem State Strictly From Disk)
    // ------------------------------------------------------------------------

    Status mount(std::shared_ptr<IBlockDevice> dev) {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!dev) return Status::InvalidParameter;
        if (!dev->isOnline()) return Status::NoSuchDevice;

        clearStateLocked();

        const uint64_t devSecSize = dev->getBlockSize();
        const uint64_t devTotalSectors = dev->getTotalBlocks();
        if (devSecSize < 512 || devTotalSectors == 0) {
            return Status::InvalidParameter;
        }

        // 1. Read & validate Primary VBR (Sector 0) with Backup VBR (Last Sector) fallback
        RefsBootSector activeVbr{};
        bool primaryVbrValid = false;
        bool backupVbrValid = false;
        Status vbrStatus = loadAndValidateVbr(*dev, activeVbr, primaryVbrValid, backupVbrValid);
        if (!IsSuccess(vbrStatus)) {
            return vbrStatus;
        }

        const uint32_t bytesPerSector = activeVbr.bytesPerSector;
        const uint32_t secPerClus = activeVbr.sectorsPerCluster;
        const uint64_t clusBytes = static_cast<uint64_t>(bytesPerSector) * static_cast<uint64_t>(secPerClus);
        const uint64_t totalClusters = activeVbr.totalSectors / secPerClus;
        if (totalClusters < REFS_MIN_CLUSTERS || activeVbr.totalSectors > devTotalSectors) {
            return Status::CorruptVolume;
        }
        if (bytesPerSector != devSecSize) {
            return Status::CorruptVolume;
        }

        const uint32_t expectedPageSize = computeMetadataPageSize(static_cast<uint32_t>(clusBytes));

        // 2. Read & verify Primary Superblock (0x1E) and Backup Superblocks (end of volume)
        const std::array<uint64_t, 3> sbLcns = {
            REFS_PRIMARY_SUPERBLOCK_LCN,
            totalClusters - 3,
            totalClusters - 2
        };

        RefsSuperblock bestSb{};
        bool foundSb = false;
        for (uint64_t sbLcn : sbLcns) {
            RefsSuperblock cand{};
            if (readVerifySuperblock(*dev, sbLcn, secPerClus, expectedPageSize,
                                     totalClusters, static_cast<uint32_t>(clusBytes), cand)) {
                if (!foundSb || cand.latestCheckpointSeq > bestSb.latestCheckpointSeq) {
                    bestSb = cand;
                    foundSb = true;
                }
            }
        }
        if (!foundSb) {
            return Status::DataChecksumError;
        }

        // 3. Read & verify Dual Checkpoints (Primary & Secondary), selecting highest valid seqNo
        std::vector<RefsCheckpoint> validCheckpoints;
        const std::array<uint64_t, 2> ckLcns = {
            bestSb.primaryCheckpointLcn,
            bestSb.secondaryCheckpointLcn
        };
        for (uint64_t ckLcn : ckLcns) {
            RefsCheckpoint ck{};
            if (readVerifyCheckpoint(*dev, ckLcn, secPerClus, bestSb.metadataPageSize,
                                     bestSb.header.volumeGuid, totalClusters, ck)) {
                validCheckpoints.push_back(ck);
            }
        }
        if (validCheckpoints.empty()) {
            return Status::DataChecksumError;
        }

        // Order descending by seqNo so we try newest valid checkpoint first, with automatic fallback
        std::sort(validCheckpoints.begin(), validCheckpoints.end(),
                  [](const RefsCheckpoint& a, const RefsCheckpoint& b) {
                      return a.seqNo > b.seqNo;
                  });

        // 4. Hydrate ALL 5 on-disk tables from the highest valid consistent Checkpoint
        bool hydrated = false;
        Status lastErr = Status::DataChecksumError;
        for (const auto& ck : validCheckpoints) {
            Status hSt = hydrateFromCheckpointLocked(*dev, activeVbr, bestSb, ck);
            if (IsSuccess(hSt)) {
                hydrated = true;
                break;
            }
            lastErr = hSt;
        }

        if (!hydrated) {
            clearStateLocked();
            return lastErr;
        }

        device_ = std::move(dev);
        rawDevice_ = device_.get();
        mounted_ = true;
        return Status::Success;
    }

    void unmount() {
        std::lock_guard<std::mutex> lock(mutex_);
        if (IBlockDevice* dev = activeDevice()) {
            dev->flush();
        }
        device_.reset();
        rawDevice_ = nullptr;
        clearStateLocked();
    }

    [[nodiscard]] bool isMounted() const noexcept {
        std::lock_guard<std::mutex> lock(mutex_);
        return mounted_;
    }

    // ------------------------------------------------------------------------
    // On-Disk Metadata Verification, Full Bit-Rot Scrub & Self-Healing Repair
    // ------------------------------------------------------------------------

    Status verifyOnDiskMetadata(bool& primarySbOk, bool& backupSbOk,
                                bool& primaryChkpOk, bool& backupChkpOk) const {
        std::lock_guard<std::mutex> lock(mutex_);
        primarySbOk = false;
        backupSbOk = false;
        primaryChkpOk = false;
        backupChkpOk = false;

        IBlockDevice* dev = activeDevice();
        if (!dev) return Status::VolumeNotMounted;

        RefsScrubReport rep{};
        inspectBootSuperCheckpoints(*dev, rep, nullptr, nullptr, nullptr);
        primarySbOk = rep.primarySuperblockValid;
        backupSbOk = (rep.backupSuperblock1Valid || rep.backupSuperblock2Valid);
        primaryChkpOk = rep.primaryCheckpointValid;
        backupChkpOk = rep.secondaryCheckpointValid;

        if (!(primarySbOk || backupSbOk)) return Status::DataChecksumError;
        return (primaryChkpOk || backupChkpOk) ? Status::Success : Status::DataChecksumError;
    }

    /**
     * @brief Full on-disk CRC64 scrubber: reads and verifies EVERY VBR, Superblock,
     *        Checkpoint, Allocator page, B+tree interior/leaf node, AND every live
     *        file data cluster directly from the underlying IBlockDevice.
     */
    Status scrub(RefsScrubReport& report) const {
        std::lock_guard<std::mutex> lock(mutex_);
        report = RefsScrubReport{};
        IBlockDevice* dev = activeDevice();
        if (!dev) return Status::VolumeNotMounted;
        return scrubDeviceLocked(*dev, report);
    }

    Status scrub(std::shared_ptr<IBlockDevice> dev, RefsScrubReport& report) const {
        std::lock_guard<std::mutex> lock(mutex_);
        report = RefsScrubReport{};
        if (!dev) return Status::InvalidParameter;
        return scrubDeviceLocked(*dev, report);
    }

    /**
     * @brief Background integrity stream scrubber returning all files with on-disk bit-rot.
     */
    void scrubIntegrityStreams(std::vector<std::wstring>& corruptedFiles) {
        std::lock_guard<std::mutex> lock(mutex_);
        corruptedFiles.clear();
        IBlockDevice* dev = activeDevice();
        if (!mounted_ || !dev) return;

        RefsScrubReport report{};
        (void)scrubDeviceLocked(*dev, report);
        corruptedFiles = std::move(report.corruptedFiles);
    }

    /**
     * @brief Repair damaged redundant metadata (Primary/Backup VBR, Primary/Backup Superblocks,
     *        Primary/Secondary Checkpoints) from intact on-disk copies and verify via full scrub.
     */
    Status repair(RefsScrubReport& report) {
        std::lock_guard<std::mutex> lock(mutex_);
        report = RefsScrubReport{};
        IBlockDevice* dev = activeDevice();
        if (!dev) return Status::VolumeNotMounted;
        return repairDeviceLocked(*dev, report);
    }

    Status repair(std::shared_ptr<IBlockDevice> dev, RefsScrubReport& report) {
        std::lock_guard<std::mutex> lock(mutex_);
        report = RefsScrubReport{};
        if (!dev) return Status::InvalidParameter;
        return repairDeviceLocked(*dev, report);
    }

    /**
     * @brief Inject real on-disk bit-rot directly into a file's allocated disk cluster on IBlockDevice.
     */
    Status corruptFileData(std::wstring_view path, size_t byteOffset) {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!mounted_) return Status::VolumeNotMounted;
        IBlockDevice* dev = activeDevice();
        if (!dev) return Status::NoSuchDevice;

        uint64_t objId = 0;
        if (!resolvePathLocked(path, objId)) return Status::NoSuchFile;
        auto it = objects_.find(objId);
        if (it == objects_.end() || it->second.isDirectory) return Status::NoSuchFile;
        if (byteOffset >= it->second.fileSize) return Status::InvalidParameter;

        const uint64_t vcn = byteOffset / clusterSize_;
        const uint64_t inClusterOff = byteOffset % clusterSize_;
        auto extIt = it->second.vcnToLcn.find(vcn);
        if (extIt == it->second.vcnToLcn.end() || extIt->second == 0) {
            return Status::InvalidParameter;
        }

        const uint64_t secSize = dev->getBlockSize();
        const uint64_t secInCluster = inClusterOff / secSize;
        const size_t byteInSec = static_cast<size_t>(inClusterOff % secSize);
        const uint64_t targetLba = (extIt->second * sectorsPerCluster_) + secInCluster;

        std::vector<uint8_t> secBuf(static_cast<size_t>(secSize));
        Status st = dev->readBlock(targetLba, secBuf);
        if (!IsSuccess(st)) return st;

        secBuf[byteInSec] ^= 0xFFu;
        st = dev->writeBlock(targetLba, secBuf);
        if (!IsSuccess(st)) return st;
        return dev->flush();
    }

    // ------------------------------------------------------------------------
    // File & Directory Operations (Every Mutation Persists Atomically to Disk)
    // ------------------------------------------------------------------------

    Status createFile(std::wstring_view path, uint32_t attributes = FILE_ATTR_ARCHIVE, uint64_t initialSize = 0) {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!mounted_) return Status::VolumeNotMounted;
        IBlockDevice* dev = activeDevice();
        if (!dev) return Status::NoSuchDevice;
        if (clusterSize_ == 0 || initialSize > REFS_MAX_FILE_SIZE_BYTES) {
            return Status::InvalidParameter;
        }

        std::wstring canon = canonicalizePath(path);
        if (canon == L"\\") return Status::ObjectNameCollision;

        uint64_t existingId = 0;
        if (resolvePathLocked(canon, existingId)) {
            return Status::ObjectNameCollision;
        }

        uint64_t parentId = 0;
        std::wstring baseName;
        Status pSt = resolveParentLocked(canon, parentId, baseName);
        if (!IsSuccess(pSt)) return pSt;

        const uint64_t neededClusters = (initialSize == 0) ? 0 : (((initialSize - 1) / clusterSize_) + 1);
        if (!hasDataHeadroomLocked(neededClusters)) {
            return Status::DiskFull;
        }

        // Prepare CoW zero-filled clusters on disk before mutating metadata
        std::vector<uint64_t> allocatedDataLcns;
        std::vector<uint8_t> zeroCluster;
        uint64_t zeroCsum = 0;
        if (neededClusters > 0) {
            zeroCluster.assign(clusterSize_, 0);
            zeroCsum = RefsChecksum::compute64(zeroCluster.data(), zeroCluster.size());
        }

        std::unordered_set<uint64_t> reservedDuringTx = buildProtectedSetLocked();
        for (uint64_t i = 0; i < neededClusters; ++i) {
            uint64_t lcn = 0;
            if (!findFreeClusterLocked(allocatedBitmap_, reservedDuringTx, lcn)) {
                return Status::DiskFull;
            }
            Status wSt = writeClusterLocked(*dev, lcn, zeroCluster);
            if (!IsSuccess(wSt)) return wSt;
            allocatedDataLcns.push_back(lcn);
            reservedDuringTx.insert(lcn);
        }

        // Snapshot metadata for rollback on commit failure
        const auto savedState = snapshotMetadataLocked();

        const uint64_t now = currentFileTime();
        ObjectEntry obj{};
        obj.objectId = ++nextObjectId_;
        obj.parentObjectId = parentId;
        obj.attributes = (attributes == 0) ? FILE_ATTR_ARCHIVE : attributes;
        obj.attributes &= ~FILE_ATTR_DIRECTORY;
        obj.isDirectory = false;
        obj.integrityStream = (obj.attributes & FILE_ATTR_INTEGRITY_STREAM) != 0;
        obj.fileSize = initialSize;
        obj.allocatedSize = alignUpCluster(initialSize, clusterSize_);
        obj.creationTime = now;
        obj.lastAccessTime = now;
        obj.lastWriteTime = now;
        obj.changeTime = now;

        for (uint64_t vcn = 0; vcn < allocatedDataLcns.size(); ++vcn) {
            const uint64_t lcn = allocatedDataLcns[static_cast<size_t>(vcn)];
            obj.vcnToLcn[vcn] = lcn;
            clusterRefCounts_[lcn] = 1;
            clusterChecksums_[lcn] = RefsDiskClusterChecksum{
                lcn,
                zeroCsum,
                clusterSize_,
                obj.integrityStream ? REFS_EXTENT_FLAG_INTEGRITY : 0u
            };
        }
        obj.wholeFileChecksum = computeObjectLogicalChecksumLocked(obj);

        objects_[obj.objectId] = std::move(obj);
        dirEntries_[{parentId, baseName}] = nextObjectId_;
        touchObjectTimesLocked(parentId, now);

        Status cSt = commitTransactionLocked(*dev, {});
        if (!IsSuccess(cSt)) {
            restoreMetadataLocked(savedState);
            return cSt;
        }
        return Status::Success;
    }

    Status readFile(std::wstring_view path, uint64_t offset, std::span<uint8_t> buffer, size_t& bytesRead) {
        std::lock_guard<std::mutex> lock(mutex_);
        bytesRead = 0;
        if (!mounted_) return Status::VolumeNotMounted;
        IBlockDevice* dev = activeDevice();
        if (!dev) return Status::NoSuchDevice;

        uint64_t objId = 0;
        if (!resolvePathLocked(path, objId)) return Status::NoSuchFile;
        const auto it = objects_.find(objId);
        if (it == objects_.end()) return Status::NoSuchFile;
        if (it->second.isDirectory) return Status::FileIsADirectory;

        const ObjectEntry& obj = it->second;
        if (offset >= obj.fileSize) {
            bytesRead = 0;
            return Status::Success;
        }

        const uint64_t available = obj.fileSize - offset;
        const size_t toCopy = static_cast<size_t>(std::min<uint64_t>(buffer.size(), available));
        if (toCopy == 0) {
            bytesRead = 0;
            return Status::Success;
        }

        std::vector<uint8_t> clusterBuf(clusterSize_);
        size_t copied = 0;
        while (copied < toCopy) {
            const uint64_t curOff = offset + copied;
            const uint64_t vcn = curOff / clusterSize_;
            const size_t inCluster = static_cast<size_t>(curOff % clusterSize_);
            const size_t chunk = std::min<size_t>(toCopy - copied, clusterSize_ - inCluster);

            auto extIt = obj.vcnToLcn.find(vcn);
            if (extIt == obj.vcnToLcn.end() || extIt->second == 0) {
                std::memset(buffer.data() + copied, 0, chunk);
            } else {
                const uint64_t lcn = extIt->second;
                Status rSt = readClusterLocked(*dev, lcn, clusterBuf);
                if (!IsSuccess(rSt)) return rSt;

                if (obj.integrityStream) {
                    auto csIt = clusterChecksums_.find(lcn);
                    if (csIt == clusterChecksums_.end()) {
                        return Status::DataChecksumError;
                    }
                    const uint64_t actualCsum = RefsChecksum::compute64(clusterBuf.data(), clusterBuf.size());
                    if (actualCsum != csIt->second.crc64) {
                        return Status::DataChecksumError;
                    }
                }
                std::memcpy(buffer.data() + copied, clusterBuf.data() + inCluster, chunk);
            }
            copied += chunk;
        }

        bytesRead = copied;
        return Status::Success;
    }

    Status writeFile(std::wstring_view path, uint64_t offset, std::span<const uint8_t> buffer, size_t& bytesWritten) {
        std::lock_guard<std::mutex> lock(mutex_);
        bytesWritten = 0;
        if (!mounted_) return Status::VolumeNotMounted;
        IBlockDevice* dev = activeDevice();
        if (!dev) return Status::NoSuchDevice;
        if (clusterSize_ == 0) return Status::CorruptVolume;

        if (offset > UINT64_MAX - buffer.size()) {
            return Status::InvalidParameter;
        }
        const uint64_t endPos = offset + buffer.size();
        if (endPos > REFS_MAX_FILE_SIZE_BYTES) {
            return Status::InvalidParameter;
        }

        std::wstring canon = canonicalizePath(path);
        if (canon == L"\\") return Status::FileIsADirectory;

        uint64_t objId = 0;
        bool createdNew = false;
        uint64_t parentId = 0;
        std::wstring baseName;

        if (!resolvePathLocked(canon, objId)) {
            Status pSt = resolveParentLocked(canon, parentId, baseName);
            if (!IsSuccess(pSt)) return pSt;
            createdNew = true;
        } else {
            auto it = objects_.find(objId);
            if (it == objects_.end()) return Status::NoSuchFile;
            if (it->second.isDirectory) return Status::FileIsADirectory;
        }

        const uint64_t oldSize = createdNew ? 0 : objects_[objId].fileSize;
        const uint64_t newSize = std::max(oldSize, endPos);
        const uint64_t oldClusterCount = (oldSize == 0) ? 0 : (((oldSize - 1) / clusterSize_) + 1);
        const uint64_t newClusterCount = (newSize == 0) ? 0 : (((newSize - 1) / clusterSize_) + 1);

        // Determine every VCN needing a freshly allocated CoW cluster
        std::vector<uint64_t> vcnsToWrite;
        if (!buffer.empty()) {
            const uint64_t firstWriteVcn = offset / clusterSize_;
            const uint64_t lastWriteVcn = (endPos - 1) / clusterSize_;
            // Any gap clusters between oldClusterCount and firstWriteVcn must also be zero-initialized
            for (uint64_t v = oldClusterCount; v < firstWriteVcn; ++v) {
                vcnsToWrite.push_back(v);
            }
            for (uint64_t v = firstWriteVcn; v <= lastWriteVcn; ++v) {
                vcnsToWrite.push_back(v);
            }
        } else if (newClusterCount > oldClusterCount) {
            for (uint64_t v = oldClusterCount; v < newClusterCount; ++v) {
                vcnsToWrite.push_back(v);
            }
        }

        if (!hasDataHeadroomLocked(vcnsToWrite.size())) {
            return Status::DiskFull;
        }

        // Write ALL modified/new clusters out-of-place (Allocate-on-Write) BEFORE mutating metadata
        std::unordered_set<uint64_t> reservedDuringTx = buildProtectedSetLocked();
        struct StagedCluster {
            uint64_t vcn{0};
            uint64_t newLcn{0};
            uint64_t oldLcn{0};
            uint64_t crc64{0};
        };
        std::vector<StagedCluster> staged;
        staged.reserve(vcnsToWrite.size());

        std::vector<uint8_t> clusterBuf(clusterSize_);
        const ObjectEntry* existingObj = createdNew ? nullptr : &objects_[objId];

        for (uint64_t vcn : vcnsToWrite) {
            const uint64_t clusterStart = vcn * clusterSize_;
            const uint64_t clusterEnd = clusterStart + clusterSize_;

            uint64_t oldLcn = 0;
            if (existingObj) {
                auto extIt = existingObj->vcnToLcn.find(vcn);
                if (extIt != existingObj->vcnToLcn.end()) {
                    oldLcn = extIt->second;
                }
            }

            const bool fullOverwrite = !buffer.empty() && (offset <= clusterStart) && (endPos >= clusterEnd);
            if (!fullOverwrite && oldLcn != 0) {
                Status rSt = readClusterLocked(*dev, oldLcn, clusterBuf);
                if (!IsSuccess(rSt)) return rSt;
                if (existingObj && existingObj->integrityStream) {
                    auto csIt = clusterChecksums_.find(oldLcn);
                    if (csIt == clusterChecksums_.end() ||
                        RefsChecksum::compute64(clusterBuf.data(), clusterBuf.size()) != csIt->second.crc64) {
                        return Status::DataChecksumError;
                    }
                }
            } else {
                std::memset(clusterBuf.data(), 0, clusterBuf.size());
            }

            if (!buffer.empty() && endPos > clusterStart && offset < clusterEnd) {
                const uint64_t copyStart = std::max(offset, clusterStart);
                const uint64_t copyEnd = std::min(endPos, clusterEnd);
                const size_t dstOff = static_cast<size_t>(copyStart - clusterStart);
                const size_t srcOff = static_cast<size_t>(copyStart - offset);
                const size_t copyLen = static_cast<size_t>(copyEnd - copyStart);
                std::memcpy(clusterBuf.data() + dstOff, buffer.data() + srcOff, copyLen);
            }

            uint64_t newLcn = 0;
            if (!findFreeClusterLocked(allocatedBitmap_, reservedDuringTx, newLcn)) {
                return Status::DiskFull;
            }
            Status wSt = writeClusterLocked(*dev, newLcn, clusterBuf);
            if (!IsSuccess(wSt)) return wSt;

            reservedDuringTx.insert(newLcn);
            staged.push_back(StagedCluster{
                vcn,
                newLcn,
                oldLcn,
                RefsChecksum::compute64(clusterBuf.data(), clusterBuf.size())
            });
        }

        const auto savedState = snapshotMetadataLocked();
        const uint64_t now = currentFileTime();
        std::vector<uint64_t> freedOldDataLcns;

        if (createdNew) {
            ObjectEntry newObj{};
            newObj.objectId = ++nextObjectId_;
            newObj.parentObjectId = parentId;
            newObj.attributes = FILE_ATTR_ARCHIVE | FILE_ATTR_INTEGRITY_STREAM;
            newObj.isDirectory = false;
            newObj.integrityStream = true;
            newObj.creationTime = now;
            newObj.lastAccessTime = now;
            newObj.lastWriteTime = now;
            newObj.changeTime = now;
            objId = newObj.objectId;
            objects_[objId] = std::move(newObj);
            dirEntries_[{parentId, baseName}] = objId;
            touchObjectTimesLocked(parentId, now);
        }

        ObjectEntry& obj = objects_[objId];
        for (const auto& sc : staged) {
            if (sc.oldLcn != 0) {
                if (releaseDataClusterRefLocked(sc.oldLcn)) {
                    freedOldDataLcns.push_back(sc.oldLcn);
                }
            }
            obj.vcnToLcn[sc.vcn] = sc.newLcn;
            clusterRefCounts_[sc.newLcn] = 1;
            clusterChecksums_[sc.newLcn] = RefsDiskClusterChecksum{
                sc.newLcn,
                sc.crc64,
                clusterSize_,
                obj.integrityStream ? REFS_EXTENT_FLAG_INTEGRITY : 0u
            };
        }

        obj.fileSize = newSize;
        obj.allocatedSize = alignUpCluster(newSize, clusterSize_);
        obj.lastWriteTime = now;
        obj.changeTime = now;
        obj.wholeFileChecksum = computeObjectLogicalChecksumLocked(obj);

        Status cSt = commitTransactionLocked(*dev, freedOldDataLcns);
        if (!IsSuccess(cSt)) {
            restoreMetadataLocked(savedState);
            return cSt;
        }

        bytesWritten = buffer.size();
        return Status::Success;
    }

    Status createDirectory(std::wstring_view path) {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!mounted_) return Status::VolumeNotMounted;
        IBlockDevice* dev = activeDevice();
        if (!dev) return Status::NoSuchDevice;

        std::wstring canon = canonicalizePath(path);
        if (canon == L"\\") return Status::ObjectNameCollision;

        uint64_t existingId = 0;
        if (resolvePathLocked(canon, existingId)) {
            return Status::ObjectNameCollision;
        }

        uint64_t parentId = 0;
        std::wstring baseName;
        Status pSt = resolveParentLocked(canon, parentId, baseName);
        if (!IsSuccess(pSt)) return pSt;

        const auto savedState = snapshotMetadataLocked();
        const uint64_t now = currentFileTime();

        ObjectEntry dir{};
        dir.objectId = ++nextObjectId_;
        dir.parentObjectId = parentId;
        dir.attributes = FILE_ATTR_DIRECTORY;
        dir.isDirectory = true;
        dir.integrityStream = false;
        dir.creationTime = now;
        dir.lastAccessTime = now;
        dir.lastWriteTime = now;
        dir.changeTime = now;

        const uint64_t dirId = dir.objectId;
        objects_[dirId] = std::move(dir);
        dirEntries_[{parentId, baseName}] = dirId;
        touchObjectTimesLocked(parentId, now);

        Status cSt = commitTransactionLocked(*dev, {});
        if (!IsSuccess(cSt)) {
            restoreMetadataLocked(savedState);
            return cSt;
        }
        return Status::Success;
    }

    Status removeDirectory(std::wstring_view path) {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!mounted_) return Status::VolumeNotMounted;
        IBlockDevice* dev = activeDevice();
        if (!dev) return Status::NoSuchDevice;

        std::wstring canon = canonicalizePath(path);
        if (canon == L"\\") return Status::InvalidParameter;

        uint64_t dirId = 0;
        if (!resolvePathLocked(canon, dirId)) return Status::NoSuchFile;
        auto it = objects_.find(dirId);
        if (it == objects_.end()) return Status::NoSuchFile;
        if (!it->second.isDirectory) return Status::NotADirectory;
        if (directoryHasChildrenLocked(dirId)) return Status::DirectoryNotEmpty;

        uint64_t parentId = 0;
        std::wstring baseName;
        Status pSt = resolveParentLocked(canon, parentId, baseName);
        if (!IsSuccess(pSt)) return pSt;

        const auto savedState = snapshotMetadataLocked();
        const uint64_t now = currentFileTime();

        dirEntries_.erase({parentId, baseName});
        objects_.erase(dirId);
        touchObjectTimesLocked(parentId, now);

        Status cSt = commitTransactionLocked(*dev, {});
        if (!IsSuccess(cSt)) {
            restoreMetadataLocked(savedState);
            return cSt;
        }
        return Status::Success;
    }

    Status removeDirectoryRecursive(std::wstring_view path) {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!mounted_) return Status::VolumeNotMounted;
        IBlockDevice* dev = activeDevice();
        if (!dev) return Status::NoSuchDevice;

        std::wstring canon = canonicalizePath(path);
        if (canon == L"\\") return Status::InvalidParameter;

        uint64_t rootTargetId = 0;
        if (!resolvePathLocked(canon, rootTargetId)) return Status::NoSuchFile;
        auto it = objects_.find(rootTargetId);
        if (it == objects_.end()) return Status::NoSuchFile;
        if (!it->second.isDirectory) return Status::NotADirectory;

        uint64_t parentId = 0;
        std::wstring baseName;
        Status pSt = resolveParentLocked(canon, parentId, baseName);
        if (!IsSuccess(pSt)) return pSt;

        const auto savedState = snapshotMetadataLocked();
        const uint64_t now = currentFileTime();

        std::vector<uint64_t> toDelete;
        collectSubtreeObjectIdsLocked(rootTargetId, toDelete);

        std::vector<uint64_t> freedDataLcns;
        std::unordered_set<uint64_t> deleteSet(toDelete.begin(), toDelete.end());

        for (uint64_t oid : toDelete) {
            auto oIt = objects_.find(oid);
            if (oIt != objects_.end()) {
                for (const auto& [vcn, lcn] : oIt->second.vcnToLcn) {
                    (void)vcn;
                    if (lcn != 0 && releaseDataClusterRefLocked(lcn)) {
                        freedDataLcns.push_back(lcn);
                    }
                }
                objects_.erase(oIt);
            }
        }

        for (auto dIt = dirEntries_.begin(); dIt != dirEntries_.end();) {
            if (deleteSet.count(dIt->first.first) || deleteSet.count(dIt->second)) {
                dIt = dirEntries_.erase(dIt);
            } else {
                ++dIt;
            }
        }
        dirEntries_.erase({parentId, baseName});
        touchObjectTimesLocked(parentId, now);

        Status cSt = commitTransactionLocked(*dev, freedDataLcns);
        if (!IsSuccess(cSt)) {
            restoreMetadataLocked(savedState);
            return cSt;
        }
        return Status::Success;
    }

    Status deleteFile(std::wstring_view path) {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!mounted_) return Status::VolumeNotMounted;
        IBlockDevice* dev = activeDevice();
        if (!dev) return Status::NoSuchDevice;

        std::wstring canon = canonicalizePath(path);
        if (canon == L"\\") return Status::FileIsADirectory;

        uint64_t objId = 0;
        if (!resolvePathLocked(canon, objId)) return Status::NoSuchFile;
        auto it = objects_.find(objId);
        if (it == objects_.end()) return Status::NoSuchFile;
        if (it->second.isDirectory) return Status::FileIsADirectory;

        uint64_t parentId = 0;
        std::wstring baseName;
        Status pSt = resolveParentLocked(canon, parentId, baseName);
        if (!IsSuccess(pSt)) return pSt;

        const auto savedState = snapshotMetadataLocked();
        const uint64_t now = currentFileTime();
        std::vector<uint64_t> freedDataLcns;

        for (const auto& [vcn, lcn] : it->second.vcnToLcn) {
            (void)vcn;
            if (lcn != 0 && releaseDataClusterRefLocked(lcn)) {
                freedDataLcns.push_back(lcn);
            }
        }

        dirEntries_.erase({parentId, baseName});
        objects_.erase(it);
        touchObjectTimesLocked(parentId, now);

        Status cSt = commitTransactionLocked(*dev, freedDataLcns);
        if (!IsSuccess(cSt)) {
            restoreMetadataLocked(savedState);
            return cSt;
        }
        return Status::Success;
    }

    /**
     * @brief FSCTL_DUPLICATE_EXTENTS_TO_FILE (Block Cloning / Zero-Copy Reflinks).
     * Performs true zero-copy shared-cluster cloning with Container Table refcounts when
     * cloning full cluster-aligned extents across files, and overlap-safe CoW cloning otherwise.
     */
    Status duplicateExtents(std::wstring_view srcPath, int64_t srcOffset,
                            std::wstring_view dstPath, int64_t dstOffset,
                            int64_t byteCount) {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!mounted_) return Status::VolumeNotMounted;
        IBlockDevice* dev = activeDevice();
        if (!dev) return Status::NoSuchDevice;
        if (clusterSize_ == 0) return Status::CorruptVolume;

        if (srcOffset < 0 || dstOffset < 0 || byteCount <= 0) return Status::InvalidParameter;

        const uint64_t uSrcOff = static_cast<uint64_t>(srcOffset);
        const uint64_t uDstOff = static_cast<uint64_t>(dstOffset);
        const uint64_t uCount = static_cast<uint64_t>(byteCount);

        if (uDstOff > UINT64_MAX - uCount) return Status::InvalidParameter;
        const uint64_t endPos = uDstOff + uCount;
        if (endPos > REFS_MAX_FILE_SIZE_BYTES) return Status::InvalidParameter;

        uint64_t srcId = 0;
        uint64_t dstId = 0;
        if (!resolvePathLocked(srcPath, srcId) || !resolvePathLocked(dstPath, dstId)) {
            return Status::NoSuchFile;
        }
        auto sIt = objects_.find(srcId);
        auto dIt = objects_.find(dstId);
        if (sIt == objects_.end() || dIt == objects_.end()) return Status::NoSuchFile;
        if (sIt->second.isDirectory || dIt->second.isDirectory) return Status::FileIsADirectory;

        const uint64_t srcSize = sIt->second.fileSize;
        if (uSrcOff > srcSize || uCount > srcSize - uSrcOff) {
            return Status::InvalidParameter;
        }

        // True zero-copy physical cluster sharing when aligned across distinct files
        const bool canZeroCopyReflink =
            (srcId != dstId) &&
            ((uSrcOff % clusterSize_) == 0) &&
            ((uDstOff % clusterSize_) == 0) &&
            ((uCount % clusterSize_) == 0);

        if (canZeroCopyReflink) {
            const uint64_t srcStartVcn = uSrcOff / clusterSize_;
            const uint64_t dstStartVcn = uDstOff / clusterSize_;
            const uint64_t clusterCount = uCount / clusterSize_;

            // Verify source integrity clusters before sharing
            if (sIt->second.integrityStream) {
                std::vector<uint8_t> tmp(clusterSize_);
                for (uint64_t i = 0; i < clusterCount; ++i) {
                    auto extIt = sIt->second.vcnToLcn.find(srcStartVcn + i);
                    if (extIt != sIt->second.vcnToLcn.end() && extIt->second != 0) {
                        Status rSt = readClusterLocked(*dev, extIt->second, tmp);
                        if (!IsSuccess(rSt)) return rSt;
                        auto csIt = clusterChecksums_.find(extIt->second);
                        if (csIt == clusterChecksums_.end() ||
                            RefsChecksum::compute64(tmp.data(), tmp.size()) != csIt->second.crc64) {
                            return Status::DataChecksumError;
                        }
                    }
                }
            }

            // Fill any gap clusters before dstStartVcn if extending dst past its old size
            const uint64_t oldDstClusters = (dIt->second.fileSize == 0)
                ? 0 : (((dIt->second.fileSize - 1) / clusterSize_) + 1);
            const uint64_t gapCount = (dstStartVcn > oldDstClusters) ? (dstStartVcn - oldDstClusters) : 0;
            if (gapCount > 0 && !hasDataHeadroomLocked(gapCount)) {
                return Status::DiskFull;
            }

            std::vector<uint64_t> gapLcns;
            std::vector<uint8_t> zeros;
            uint64_t zeroCsum = 0;
            if (gapCount > 0) {
                zeros.assign(clusterSize_, 0);
                zeroCsum = RefsChecksum::compute64(zeros.data(), zeros.size());
                std::unordered_set<uint64_t> protectedSet = buildProtectedSetLocked();
                for (uint64_t g = 0; g < gapCount; ++g) {
                    uint64_t lcn = 0;
                    if (!findFreeClusterLocked(allocatedBitmap_, protectedSet, lcn)) {
                        return Status::DiskFull;
                    }
                    Status wSt = writeClusterLocked(*dev, lcn, zeros);
                    if (!IsSuccess(wSt)) return wSt;
                    protectedSet.insert(lcn);
                    gapLcns.push_back(lcn);
                }
            }

            const auto savedState = snapshotMetadataLocked();
            const uint64_t now = currentFileTime();
            std::vector<uint64_t> freedOldDataLcns;

            ObjectEntry& dstObj = objects_[dstId];
            for (uint64_t g = 0; g < gapCount; ++g) {
                const uint64_t vcn = oldDstClusters + g;
                const uint64_t lcn = gapLcns[static_cast<size_t>(g)];
                dstObj.vcnToLcn[vcn] = lcn;
                clusterRefCounts_[lcn] = 1;
                clusterChecksums_[lcn] = RefsDiskClusterChecksum{
                    lcn, zeroCsum, clusterSize_, dstObj.integrityStream ? REFS_EXTENT_FLAG_INTEGRITY : 0u
                };
            }

            const ObjectEntry& srcObj = objects_[srcId];
            for (uint64_t i = 0; i < clusterCount; ++i) {
                const uint64_t dVcn = dstStartVcn + i;
                auto oldDstIt = dstObj.vcnToLcn.find(dVcn);
                if (oldDstIt != dstObj.vcnToLcn.end() && oldDstIt->second != 0) {
                    if (releaseDataClusterRefLocked(oldDstIt->second)) {
                        freedOldDataLcns.push_back(oldDstIt->second);
                    }
                }
                auto srcExtIt = srcObj.vcnToLcn.find(srcStartVcn + i);
                if (srcExtIt != srcObj.vcnToLcn.end() && srcExtIt->second != 0) {
                    const uint64_t sharedLcn = srcExtIt->second;
                    dstObj.vcnToLcn[dVcn] = sharedLcn;
                    clusterRefCounts_[sharedLcn] += 1;
                } else {
                    dstObj.vcnToLcn.erase(dVcn);
                }
            }

            if (endPos > dstObj.fileSize) {
                dstObj.fileSize = endPos;
                dstObj.allocatedSize = alignUpCluster(endPos, clusterSize_);
            }
            dstObj.lastWriteTime = now;
            dstObj.changeTime = now;
            dstObj.wholeFileChecksum = computeObjectLogicalChecksumLocked(dstObj);

            Status cSt = commitTransactionLocked(*dev, freedOldDataLcns);
            if (!IsSuccess(cSt)) {
                restoreMetadataLocked(savedState);
                return cSt;
            }
            return Status::Success;
        }

        // Sub-cluster, unaligned, or overlapping same-file clone: read source bytes then CoW-write to dst
        std::vector<uint8_t> copyBuf(static_cast<size_t>(uCount), 0);
        {
            std::vector<uint8_t> clusterBuf(clusterSize_);
            size_t copied = 0;
            while (copied < copyBuf.size()) {
                const uint64_t curOff = uSrcOff + copied;
                const uint64_t vcn = curOff / clusterSize_;
                const size_t inCluster = static_cast<size_t>(curOff % clusterSize_);
                const size_t chunk = std::min<size_t>(copyBuf.size() - copied, clusterSize_ - inCluster);

                auto extIt = sIt->second.vcnToLcn.find(vcn);
                if (extIt != sIt->second.vcnToLcn.end() && extIt->second != 0) {
                    Status rSt = readClusterLocked(*dev, extIt->second, clusterBuf);
                    if (!IsSuccess(rSt)) return rSt;
                    if (sIt->second.integrityStream) {
                        auto csIt = clusterChecksums_.find(extIt->second);
                        if (csIt == clusterChecksums_.end() ||
                            RefsChecksum::compute64(clusterBuf.data(), clusterBuf.size()) != csIt->second.crc64) {
                            return Status::DataChecksumError;
                        }
                    }
                    std::memcpy(copyBuf.data() + copied, clusterBuf.data() + inCluster, chunk);
                }
                copied += chunk;
            }
        }

        // Now perform CoW write into dstId at uDstOff (reusing exact CoW write logic under the already-held lock)
        return writeExistingObjectLocked(*dev, dstId, uDstOff, copyBuf);
    }

    Status renameFile(std::wstring_view oldPath, std::wstring_view newPath, bool replaceIfExists) {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!mounted_) return Status::VolumeNotMounted;
        IBlockDevice* dev = activeDevice();
        if (!dev) return Status::NoSuchDevice;

        std::wstring oldCanon = canonicalizePath(oldPath);
        std::wstring newCanon = canonicalizePath(newPath);
        if (oldCanon == L"\\" || newCanon == L"\\") {
            return Status::InvalidParameter;
        }

        uint64_t oldId = 0;
        if (!resolvePathLocked(oldCanon, oldId)) return Status::NoSuchFile;
        auto oldObjIt = objects_.find(oldId);
        if (oldObjIt == objects_.end()) return Status::NoSuchFile;

        if (oldCanon == newCanon) {
            return Status::Success;
        }

        // Prevent moving a directory into its own subtree
        if (oldObjIt->second.isDirectory) {
            std::wstring oldPrefix = oldCanon + L"\\";
            if (newCanon.starts_with(oldPrefix)) {
                return Status::InvalidParameter;
            }
        }

        uint64_t oldParentId = 0;
        std::wstring oldBaseName;
        Status opSt = resolveParentLocked(oldCanon, oldParentId, oldBaseName);
        if (!IsSuccess(opSt)) return opSt;

        uint64_t newParentId = 0;
        std::wstring newBaseName;
        Status npSt = resolveParentLocked(newCanon, newParentId, newBaseName);
        if (!IsSuccess(npSt)) return npSt;

        uint64_t destId = 0;
        const bool destExists = resolvePathLocked(newCanon, destId);
        if (destExists) {
            if (!replaceIfExists) return Status::ObjectNameCollision;
            auto dIt = objects_.find(destId);
            if (dIt == objects_.end()) return Status::NoSuchFile;
            if (dIt->second.isDirectory) return Status::FileIsADirectory;
        }

        const auto savedState = snapshotMetadataLocked();
        const uint64_t now = currentFileTime();
        std::vector<uint64_t> freedDataLcns;

        if (destExists) {
            auto dIt = objects_.find(destId);
            if (dIt != objects_.end()) {
                for (const auto& [vcn, lcn] : dIt->second.vcnToLcn) {
                    (void)vcn;
                    if (lcn != 0 && releaseDataClusterRefLocked(lcn)) {
                        freedDataLcns.push_back(lcn);
                    }
                }
                objects_.erase(dIt);
            }
            dirEntries_.erase({newParentId, newBaseName});
        }

        dirEntries_.erase({oldParentId, oldBaseName});
        dirEntries_[{newParentId, newBaseName}] = oldId;
        objects_[oldId].parentObjectId = newParentId;
        objects_[oldId].changeTime = now;
        touchObjectTimesLocked(oldParentId, now);
        touchObjectTimesLocked(newParentId, now);

        Status cSt = commitTransactionLocked(*dev, freedDataLcns);
        if (!IsSuccess(cSt)) {
            restoreMetadataLocked(savedState);
            return cSt;
        }
        return Status::Success;
    }

    Status setFileSize(std::wstring_view path, uint64_t newSize) {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!mounted_) return Status::VolumeNotMounted;
        IBlockDevice* dev = activeDevice();
        if (!dev) return Status::NoSuchDevice;
        if (clusterSize_ == 0) return Status::CorruptVolume;
        if (newSize > REFS_MAX_FILE_SIZE_BYTES) return Status::InvalidParameter;

        uint64_t objId = 0;
        if (!resolvePathLocked(path, objId)) return Status::NoSuchFile;
        auto it = objects_.find(objId);
        if (it == objects_.end()) return Status::NoSuchFile;
        if (it->second.isDirectory) return Status::FileIsADirectory;

        const uint64_t oldSize = it->second.fileSize;
        if (newSize == oldSize) return Status::Success;

        const uint64_t oldClusterCount = (oldSize == 0) ? 0 : (((oldSize - 1) / clusterSize_) + 1);
        const uint64_t newClusterCount = (newSize == 0) ? 0 : (((newSize - 1) / clusterSize_) + 1);

        std::unordered_set<uint64_t> reservedDuringTx = buildProtectedSetLocked();
        std::vector<std::tuple<uint64_t, uint64_t, uint64_t, uint64_t>> staged; // (vcn, newLcn, oldLcn, crc64)

        if (newSize > oldSize) {
            const uint64_t addClusters = (newClusterCount > oldClusterCount) ? (newClusterCount - oldClusterCount) : 0;
            if (!hasDataHeadroomLocked(addClusters)) {
                return Status::DiskFull;
            }
            if (addClusters > 0) {
                std::vector<uint8_t> zeros(clusterSize_, 0);
                const uint64_t zeroCsum = RefsChecksum::compute64(zeros.data(), zeros.size());
                for (uint64_t v = oldClusterCount; v < newClusterCount; ++v) {
                    uint64_t newLcn = 0;
                    if (!findFreeClusterLocked(allocatedBitmap_, reservedDuringTx, newLcn)) {
                        return Status::DiskFull;
                    }
                    Status wSt = writeClusterLocked(*dev, newLcn, zeros);
                    if (!IsSuccess(wSt)) return wSt;
                    reservedDuringTx.insert(newLcn);
                    staged.emplace_back(v, newLcn, 0ULL, zeroCsum);
                }
            }
        } else if (newSize > 0 && (newSize % clusterSize_) != 0) {
            // Shrinking inside a cluster: CoW-zero the trailing bytes of the new last cluster
            const uint64_t lastVcn = newClusterCount - 1;
            auto extIt = it->second.vcnToLcn.find(lastVcn);
            if (extIt != it->second.vcnToLcn.end() && extIt->second != 0) {
                if (!hasDataHeadroomLocked(1)) {
                    return Status::DiskFull;
                }
                std::vector<uint8_t> buf(clusterSize_, 0);
                Status rSt = readClusterLocked(*dev, extIt->second, buf);
                if (!IsSuccess(rSt)) return rSt;
                if (it->second.integrityStream) {
                    auto csIt = clusterChecksums_.find(extIt->second);
                    if (csIt == clusterChecksums_.end() ||
                        RefsChecksum::compute64(buf.data(), buf.size()) != csIt->second.crc64) {
                        return Status::DataChecksumError;
                    }
                }
                const size_t keepBytes = static_cast<size_t>(newSize % clusterSize_);
                std::memset(buf.data() + keepBytes, 0, clusterSize_ - keepBytes);
                uint64_t newLcn = 0;
                if (!findFreeClusterLocked(allocatedBitmap_, reservedDuringTx, newLcn)) {
                    return Status::DiskFull;
                }
                Status wSt = writeClusterLocked(*dev, newLcn, buf);
                if (!IsSuccess(wSt)) return wSt;
                reservedDuringTx.insert(newLcn);
                staged.emplace_back(lastVcn, newLcn, extIt->second, RefsChecksum::compute64(buf.data(), buf.size()));
            }
        }

        const auto savedState = snapshotMetadataLocked();
        const uint64_t now = currentFileTime();
        std::vector<uint64_t> freedOldDataLcns;

        ObjectEntry& obj = objects_[objId];
        for (const auto& [vcn, newLcn, oldLcn, crc] : staged) {
            if (oldLcn != 0 && releaseDataClusterRefLocked(oldLcn)) {
                freedOldDataLcns.push_back(oldLcn);
            }
            obj.vcnToLcn[vcn] = newLcn;
            clusterRefCounts_[newLcn] = 1;
            clusterChecksums_[newLcn] = RefsDiskClusterChecksum{
                newLcn, crc, clusterSize_, obj.integrityStream ? REFS_EXTENT_FLAG_INTEGRITY : 0u
            };
        }

        if (newClusterCount < oldClusterCount) {
            for (auto extIt = obj.vcnToLcn.begin(); extIt != obj.vcnToLcn.end();) {
                if (extIt->first >= newClusterCount) {
                    if (extIt->second != 0 && releaseDataClusterRefLocked(extIt->second)) {
                        freedOldDataLcns.push_back(extIt->second);
                    }
                    extIt = obj.vcnToLcn.erase(extIt);
                } else {
                    ++extIt;
                }
            }
        }

        obj.fileSize = newSize;
        obj.allocatedSize = alignUpCluster(newSize, clusterSize_);
        obj.lastWriteTime = now;
        obj.changeTime = now;
        obj.wholeFileChecksum = computeObjectLogicalChecksumLocked(obj);

        Status cSt = commitTransactionLocked(*dev, freedOldDataLcns);
        if (!IsSuccess(cSt)) {
            restoreMetadataLocked(savedState);
            return cSt;
        }
        return Status::Success;
    }

    Status setFileAttributes(std::wstring_view path, uint32_t attributes) {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!mounted_) return Status::VolumeNotMounted;
        IBlockDevice* dev = activeDevice();
        if (!dev) return Status::NoSuchDevice;

        uint64_t objId = 0;
        if (!resolvePathLocked(path, objId)) return Status::NoSuchFile;
        auto it = objects_.find(objId);
        if (it == objects_.end()) return Status::NoSuchFile;

        const auto savedState = snapshotMetadataLocked();
        const uint64_t now = currentFileTime();

        ObjectEntry& obj = it->second;
        obj.attributes = attributes;
        if (obj.isDirectory) {
            obj.attributes |= FILE_ATTR_DIRECTORY;
        } else {
            obj.attributes &= ~FILE_ATTR_DIRECTORY;
        }
        obj.integrityStream = (obj.attributes & FILE_ATTR_INTEGRITY_STREAM) != 0;
        obj.changeTime = now;

        for (const auto& [vcn, lcn] : obj.vcnToLcn) {
            (void)vcn;
            auto csIt = clusterChecksums_.find(lcn);
            if (csIt != clusterChecksums_.end()) {
                csIt->second.flags = obj.integrityStream ? REFS_EXTENT_FLAG_INTEGRITY : 0u;
            }
        }

        Status cSt = commitTransactionLocked(*dev, {});
        if (!IsSuccess(cSt)) {
            restoreMetadataLocked(savedState);
            return cSt;
        }
        return Status::Success;
    }

    Status setFileTimes(std::wstring_view path, uint64_t creationTime, uint64_t lastAccessTime,
                        uint64_t lastWriteTime, uint64_t changeTime) {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!mounted_) return Status::VolumeNotMounted;
        IBlockDevice* dev = activeDevice();
        if (!dev) return Status::NoSuchDevice;

        uint64_t objId = 0;
        if (!resolvePathLocked(path, objId)) return Status::NoSuchFile;
        auto it = objects_.find(objId);
        if (it == objects_.end()) return Status::NoSuchFile;

        const auto savedState = snapshotMetadataLocked();
        if (creationTime != 0) it->second.creationTime = creationTime;
        if (lastAccessTime != 0) it->second.lastAccessTime = lastAccessTime;
        if (lastWriteTime != 0) it->second.lastWriteTime = lastWriteTime;
        if (changeTime != 0) it->second.changeTime = changeTime;

        Status cSt = commitTransactionLocked(*dev, {});
        if (!IsSuccess(cSt)) {
            restoreMetadataLocked(savedState);
            return cSt;
        }
        return Status::Success;
    }

    // ------------------------------------------------------------------------
    // Query & Introspection Helpers
    // ------------------------------------------------------------------------

    Status getVolumeInformation(REFS_VOLUME_DATA_BUFFER& out) const {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!mounted_) return Status::VolumeNotMounted;

        out.volumeSerialNumber = volumeSerialNumber_;
        out.numberSectors = totalSectors_;
        out.totalClusters = totalClusters_;
        out.freeClusters = freeClusters_;
        out.bytesPerSector = bytesPerSector_;
        out.bytesPerCluster = clusterSize_;
        out.majorVersion = REFS_MAJOR_VERSION_3;
        out.minorVersion = REFS_MINOR_VERSION_12;
        out.rootDirectoryTableId = REFS_TABLE_ROOT_DIRECTORY;
        out.isIntegrityEnabled = 1;
        return Status::Success;
    }

    bool getFileRecord(std::wstring_view path, RefsFileRecord& outRec) const {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!mounted_) return false;

        std::wstring canon = canonicalizePath(path);
        uint64_t objId = 0;
        if (!resolvePathLocked(canon, objId)) return false;
        auto it = objects_.find(objId);
        if (it == objects_.end()) return false;

        outRec = buildPublicRecordLocked(canon, it->second);
        return true;
    }

    bool listDirectory(std::wstring_view path, std::vector<RefsFileRecord>& outRecords) const {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!mounted_) return false;

        std::wstring canon = canonicalizePath(path);
        uint64_t dirId = 0;
        if (!resolvePathLocked(canon, dirId)) return false;
        auto dIt = objects_.find(dirId);
        if (dIt == objects_.end() || !dIt->second.isDirectory) return false;

        outRecords.clear();
        const std::wstring prefix = (canon == L"\\") ? L"\\" : (canon + L"\\");

        auto lower = dirEntries_.lower_bound({dirId, L""});
        for (auto it = lower; it != dirEntries_.end() && it->first.first == dirId; ++it) {
            auto cIt = objects_.find(it->second);
            if (cIt != objects_.end()) {
                outRecords.push_back(buildPublicRecordLocked(prefix + it->first.second, cIt->second));
            }
        }
        return true;
    }

    bool fileExists(std::wstring_view path) const {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!mounted_) return false;
        uint64_t objId = 0;
        return resolvePathLocked(path, objId);
    }

    [[nodiscard]] std::wstring getVolumeLabel() const {
        std::lock_guard<std::mutex> lock(mutex_);
        return volumeLabel_;
    }

    Status setVolumeLabel(std::wstring_view label) {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!mounted_) {
            volumeLabel_ = std::wstring(label.substr(0, REFS_MAX_LABEL_CHARS));
            return Status::VolumeNotMounted;
        }
        IBlockDevice* dev = activeDevice();
        if (!dev) return Status::NoSuchDevice;

        const std::wstring prevLabel = volumeLabel_;
        volumeLabel_ = std::wstring(label.substr(0, REFS_MAX_LABEL_CHARS));

        Status cSt = commitTransactionLocked(*dev, {});
        if (!IsSuccess(cSt)) {
            volumeLabel_ = prevLabel;
            return cSt;
        }
        // Mirror updated label to Superblocks as well
        (void)writeAllSuperblocksLocked(*dev);
        dev->flush();
        return Status::Success;
    }

    [[nodiscard]] std::shared_ptr<IBlockDevice> getDevice() const noexcept {
        std::lock_guard<std::mutex> lock(mutex_);
        return device_;
    }

    [[nodiscard]] uint64_t getCheckpointSequenceNumber() const noexcept {
        std::lock_guard<std::mutex> lock(mutex_);
        return seqNo_;
    }

    [[nodiscard]] uint32_t getMetadataPageSize() const noexcept {
        std::lock_guard<std::mutex> lock(mutex_);
        return metadataPageSize_;
    }

    [[nodiscard]] RefsCheckpoint getActiveCheckpointSnapshot() const noexcept {
        std::lock_guard<std::mutex> lock(mutex_);
        return activeCheckpoint_;
    }

    [[nodiscard]] size_t getActiveMetadataPageCount() const noexcept {
        std::lock_guard<std::mutex> lock(mutex_);
        return activeMetadataLcns_.size();
    }

    [[nodiscard]] size_t getAllocatedDataClusterCount() const noexcept {
        std::lock_guard<std::mutex> lock(mutex_);
        size_t cnt = 0;
        for (const auto& [lcn, rc] : clusterRefCounts_) {
            (void)lcn;
            if (rc > 0) ++cnt;
        }
        return cnt;
    }

private:
    // ------------------------------------------------------------------------
    // Internal Metadata Structures (Hydrated Strictly From Disk)
    // ------------------------------------------------------------------------

    struct ObjectEntry {
        uint64_t objectId{0};
        uint64_t parentObjectId{0};
        uint32_t attributes{FILE_ATTR_ARCHIVE};
        uint64_t fileSize{0};
        uint64_t allocatedSize{0};
        uint64_t creationTime{0};
        uint64_t lastAccessTime{0};
        uint64_t lastWriteTime{0};
        uint64_t changeTime{0};
        uint64_t wholeFileChecksum{0};
        bool isDirectory{false};
        bool integrityStream{true};
        std::map<uint64_t, uint64_t> vcnToLcn;
    };

    struct MetadataSnapshot {
        uint64_t nextObjectId{0x600};
        std::map<uint64_t, ObjectEntry> objects;
        std::map<std::pair<uint64_t, std::wstring>, uint64_t> dirEntries;
        std::map<uint64_t, uint32_t> clusterRefCounts;
        std::map<uint64_t, RefsDiskClusterChecksum> clusterChecksums;
    };

    struct BTreeEntry {
        std::vector<uint8_t> key;
        std::vector<uint8_t> val;
    };

    [[nodiscard]] IBlockDevice* activeDevice() const noexcept {
        return device_ ? device_.get() : rawDevice_;
    }

    void clearStateLocked() {
        mounted_ = false;
        bytesPerSector_ = 4096;
        sectorsPerCluster_ = 16;
        totalSectors_ = 0;
        clusterSize_ = REFS_DEFAULT_CLUSTER_SIZE;
        metadataPageSize_ = REFS_PAGE_SIZE_64K;
        totalClusters_ = 0;
        freeClusters_ = 0;
        volumeSerialNumber_ = 0x8E21F4A0B9C371D5ULL;
        volumeFlags_ = 0;
        volumeLabel_ = L"Resilient Volume";
        volumeGuid_ = {0x54495441u, 0x4E524546u, 0x535F5356u, 0x00261001u};
        seqNo_ = 0;
        virtualClock_ = 0;
        nextObjectId_ = 0x600;
        activeCheckpoint_ = RefsCheckpoint{};
        objects_.clear();
        dirEntries_.clear();
        clusterRefCounts_.clear();
        clusterChecksums_.clear();
        allocatedBitmap_.clear();
        activeMetadataLcns_.clear();
    }

    [[nodiscard]] MetadataSnapshot snapshotMetadataLocked() const {
        return MetadataSnapshot{
            nextObjectId_,
            objects_,
            dirEntries_,
            clusterRefCounts_,
            clusterChecksums_
        };
    }

    void restoreMetadataLocked(const MetadataSnapshot& snap) {
        nextObjectId_ = snap.nextObjectId;
        objects_ = snap.objects;
        dirEntries_ = snap.dirEntries;
        clusterRefCounts_ = snap.clusterRefCounts;
        clusterChecksums_ = snap.clusterChecksums;
    }

    // ------------------------------------------------------------------------
    // Portable Encoding & Path Utilities
    // ------------------------------------------------------------------------

    [[nodiscard]] static uint32_t computeMetadataPageSize(uint32_t clusterSize) noexcept {
        return (clusterSize >= REFS_PAGE_SIZE_64K) ? REFS_PAGE_SIZE_64K : clusterSize;
    }

    static void appendBe64(std::vector<uint8_t>& dst, uint64_t v) {
        for (int shift = 56; shift >= 0; shift -= 8) {
            dst.push_back(static_cast<uint8_t>((v >> shift) & 0xFFu));
        }
    }

    [[nodiscard]] static uint64_t readBe64(const uint8_t* src) noexcept {
        uint64_t v = 0;
        for (int i = 0; i < 8; ++i) {
            v = (v << 8) | static_cast<uint64_t>(src[i]);
        }
        return v;
    }

    static void encodeLabelToU16(std::wstring_view label, uint16_t (&dst)[REFS_MAX_LABEL_CHARS], uint32_t& outLen) noexcept {
        std::memset(dst, 0, sizeof(dst));
        const size_t n = std::min(label.size(), REFS_MAX_LABEL_CHARS);
        outLen = static_cast<uint32_t>(n);
        for (size_t i = 0; i < n; ++i) {
            dst[i] = static_cast<uint16_t>(static_cast<uint32_t>(label[i]) & 0xFFFFu);
        }
    }

    [[nodiscard]] static std::wstring decodeLabelFromU16(const uint16_t (&src)[REFS_MAX_LABEL_CHARS], uint32_t len) {
        const size_t n = std::min<size_t>(len, REFS_MAX_LABEL_CHARS);
        std::wstring out;
        out.reserve(n);
        for (size_t i = 0; i < n; ++i) {
            out.push_back(static_cast<wchar_t>(src[i]));
        }
        return out;
    }

    static void appendUtf16Le(std::vector<uint8_t>& dst, std::wstring_view s) {
        for (wchar_t wc : s) {
            const uint16_t u16 = static_cast<uint16_t>(static_cast<uint32_t>(wc) & 0xFFFFu);
            dst.push_back(static_cast<uint8_t>(u16 & 0xFFu));
            dst.push_back(static_cast<uint8_t>((u16 >> 8) & 0xFFu));
        }
    }

    [[nodiscard]] static std::wstring decodeUtf16Le(const uint8_t* data, size_t codeUnits) {
        std::wstring s;
        s.reserve(codeUnits);
        for (size_t i = 0; i < codeUnits; ++i) {
            const uint16_t u16 = static_cast<uint16_t>(
                static_cast<uint16_t>(data[i * 2]) |
                (static_cast<uint16_t>(data[i * 2 + 1]) << 8)
            );
            s.push_back(static_cast<wchar_t>(u16));
        }
        return s;
    }

    [[nodiscard]] static std::wstring canonicalizePath(std::wstring_view path) {
        std::wstring s(path);
        for (auto& c : s) {
            if (c == L'/') c = L'\\';
        }
        if (s.empty() || !s.starts_with(L"\\")) {
            s = L"\\" + s;
        }
        // Collapse repeated slashes
        std::wstring collapsed;
        collapsed.reserve(s.size());
        for (wchar_t c : s) {
            if (c == L'\\' && !collapsed.empty() && collapsed.back() == L'\\') {
                continue;
            }
            collapsed.push_back(c);
        }
        while (collapsed.size() > 1 && collapsed.back() == L'\\') {
            collapsed.pop_back();
        }
        return collapsed;
    }

    static std::vector<std::wstring> splitPathComponents(const std::wstring& canon) {
        std::vector<std::wstring> parts;
        size_t pos = 1; // skip leading '\\'
        while (pos < canon.size()) {
            size_t next = canon.find(L'\\', pos);
            if (next == std::wstring::npos) {
                parts.push_back(canon.substr(pos));
                break;
            }
            if (next > pos) {
                parts.push_back(canon.substr(pos, next - pos));
            }
            pos = next + 1;
        }
        return parts;
    }

    bool resolvePathLocked(std::wstring_view path, uint64_t& outObjId) const {
        std::wstring canon = canonicalizePath(path);
        if (canon == L"\\") {
            outObjId = REFS_TABLE_ROOT_DIRECTORY;
            return objects_.find(REFS_TABLE_ROOT_DIRECTORY) != objects_.end();
        }
        const auto parts = splitPathComponents(canon);
        uint64_t curId = REFS_TABLE_ROOT_DIRECTORY;
        for (const auto& part : parts) {
            auto dIt = dirEntries_.find({curId, part});
            if (dIt == dirEntries_.end()) return false;
            curId = dIt->second;
        }
        if (objects_.find(curId) == objects_.end()) return false;
        outObjId = curId;
        return true;
    }

    Status resolveParentLocked(const std::wstring& canon, uint64_t& outParentId, std::wstring& outBaseName) const {
        if (canon == L"\\") return Status::InvalidParameter;
        const size_t slash = canon.find_last_of(L'\\');
        if (slash == std::wstring::npos) return Status::InvalidParameter;
        outBaseName = canon.substr(slash + 1);
        if (outBaseName.empty() || outBaseName.size() > REFS_MAX_COMPONENT_CHARS) {
            return Status::InvalidParameter;
        }
        std::wstring parentPath = (slash == 0) ? L"\\" : canon.substr(0, slash);
        if (!resolvePathLocked(parentPath, outParentId)) {
            return Status::ObjectNameNotFound;
        }
        auto pIt = objects_.find(outParentId);
        if (pIt == objects_.end() || !pIt->second.isDirectory) {
            return Status::NotADirectory;
        }
        return Status::Success;
    }

    bool directoryHasChildrenLocked(uint64_t dirId) const {
        auto it = dirEntries_.lower_bound({dirId, L""});
        return (it != dirEntries_.end() && it->first.first == dirId);
    }

    void collectSubtreeObjectIdsLocked(uint64_t dirId, std::vector<uint64_t>& outIds,
                                       std::unordered_set<uint64_t>& visited) const {
        if (!visited.insert(dirId).second) return;
        outIds.push_back(dirId);
        auto it = dirEntries_.lower_bound({dirId, L""});
        for (; it != dirEntries_.end() && it->first.first == dirId; ++it) {
            const uint64_t childId = it->second;
            auto cIt = objects_.find(childId);
            if (cIt != objects_.end() && cIt->second.isDirectory) {
                collectSubtreeObjectIdsLocked(childId, outIds, visited);
            } else if (visited.insert(childId).second) {
                outIds.push_back(childId);
            }
        }
    }

    void collectSubtreeObjectIdsLocked(uint64_t dirId, std::vector<uint64_t>& outIds) const {
        std::unordered_set<uint64_t> visited;
        collectSubtreeObjectIdsLocked(dirId, outIds, visited);
    }

    void touchObjectTimesLocked(uint64_t objId, uint64_t now) {
        auto it = objects_.find(objId);
        if (it != objects_.end()) {
            it->second.lastWriteTime = now;
            it->second.changeTime = now;
        }
    }

    [[nodiscard]] std::vector<RefsDiskExtentRun> coalesceExtentsLocked(const ObjectEntry& obj) const {
        std::vector<RefsDiskExtentRun> runs;
        for (const auto& [vcn, lcn] : obj.vcnToLcn) {
            uint32_t flags = obj.integrityStream ? REFS_EXTENT_FLAG_INTEGRITY : 0u;
            auto rcIt = clusterRefCounts_.find(lcn);
            if (rcIt != clusterRefCounts_.end() && rcIt->second > 1) {
                flags |= REFS_EXTENT_FLAG_SHARED;
            }
            if (!runs.empty()) {
                auto& back = runs.back();
                if (back.vcn + back.clusterCount == vcn &&
                    back.lcn + back.clusterCount == lcn &&
                    back.flags == flags) {
                    back.clusterCount += 1;
                    continue;
                }
            }
            runs.push_back(RefsDiskExtentRun{vcn, lcn, 1, flags, 0});
        }
        return runs;
    }

    [[nodiscard]] uint64_t computeObjectLogicalChecksumLocked(const ObjectEntry& obj) const {
        uint64_t acc = 0;
        for (const auto& [vcn, lcn] : obj.vcnToLcn) {
            uint64_t pair[2] = {vcn, 0};
            auto csIt = clusterChecksums_.find(lcn);
            if (csIt != clusterChecksums_.end()) {
                pair[1] = csIt->second.crc64;
            }
            acc = RefsChecksum::compute64(reinterpret_cast<const uint8_t*>(pair), sizeof(pair), acc);
        }
        return acc;
    }

    [[nodiscard]] RefsFileRecord buildPublicRecordLocked(const std::wstring& canonPath, const ObjectEntry& obj) const {
        RefsFileRecord rec;
        rec.fileName = canonPath;
        rec.fileId = obj.objectId;
        rec.attributes = obj.attributes;
        rec.size = obj.fileSize;
        rec.allocatedSize = obj.allocatedSize;
        rec.dataChecksum = obj.wholeFileChecksum;
        rec.creationTime = obj.creationTime;
        rec.lastAccessTime = obj.lastAccessTime;
        rec.lastWriteTime = obj.lastWriteTime;
        rec.changeTime = obj.changeTime;
        rec.isDirectory = obj.isDirectory;
        rec.integrityStream = obj.integrityStream;
        rec.extents = coalesceExtentsLocked(obj);
        return rec;
    }

    // ------------------------------------------------------------------------
    // Bitmap & Cluster Allocation Helpers
    // ------------------------------------------------------------------------

    static bool bitmapGet(const std::vector<uint8_t>& bm, uint64_t bit) noexcept {
        const size_t byteIdx = static_cast<size_t>(bit >> 3);
        if (byteIdx >= bm.size()) return true;
        return (bm[byteIdx] & static_cast<uint8_t>(1u << (bit & 7u))) != 0;
    }

    static void bitmapSet(std::vector<uint8_t>& bm, uint64_t bit, bool val) noexcept {
        const size_t byteIdx = static_cast<size_t>(bit >> 3);
        if (byteIdx >= bm.size()) return;
        const uint8_t mask = static_cast<uint8_t>(1u << (bit & 7u));
        if (val) {
            bm[byteIdx] |= mask;
        } else {
            bm[byteIdx] &= static_cast<uint8_t>(~mask);
        }
    }

    [[nodiscard]] uint64_t countFreeBits(const std::vector<uint8_t>& bm, uint64_t totalClusters) const noexcept {
        uint64_t freeCount = 0;
        for (uint64_t c = 0; c < totalClusters; ++c) {
            if (!bitmapGet(bm, c)) {
                ++freeCount;
            }
        }
        return freeCount;
    }

    void markSystemReservedClusters(std::vector<uint8_t>& bm, uint64_t totalClusters) const noexcept {
        for (uint64_t c = 0; c < REFS_FIRST_ALLOCATABLE_LCN && c < totalClusters; ++c) {
            bitmapSet(bm, c, true);
        }
        for (uint64_t c = (totalClusters >= 4 ? totalClusters - 4 : 0); c < totalClusters; ++c) {
            bitmapSet(bm, c, true);
        }
    }

    [[nodiscard]] std::unordered_set<uint64_t> buildProtectedSetLocked() const {
        std::unordered_set<uint64_t> s(activeMetadataLcns_.begin(), activeMetadataLcns_.end());
        return s;
    }

    bool findFreeClusterLocked(const std::vector<uint8_t>& bm,
                               const std::unordered_set<uint64_t>& protectedLcns,
                               uint64_t& outLcn) const noexcept {
        const uint64_t endLcn = (totalClusters_ >= 4) ? (totalClusters_ - 4) : 0;
        for (uint64_t c = REFS_FIRST_ALLOCATABLE_LCN; c < endLcn; ++c) {
            if (!bitmapGet(bm, c) && protectedLcns.find(c) == protectedLcns.end()) {
                outLcn = c;
                return true;
            }
        }
        return false;
    }

    [[nodiscard]] bool hasDataHeadroomLocked(uint64_t neededDataClusters) const noexcept {
        return freeClusters_ >= (neededDataClusters + REFS_METADATA_RESERVE_CLUSTERS);
    }

    // Returns true if cluster refcount dropped to 0 (meaning physical cluster is now free)
    bool releaseDataClusterRefLocked(uint64_t lcn) {
        auto it = clusterRefCounts_.find(lcn);
        if (it == clusterRefCounts_.end()) return false;
        if (it->second <= 1) {
            clusterRefCounts_.erase(it);
            clusterChecksums_.erase(lcn);
            return true;
        }
        it->second -= 1;
        return false;
    }

    // ------------------------------------------------------------------------
    // Low-Level Block Device Page & Cluster I/O
    // ------------------------------------------------------------------------

    static Status readRawPage(IBlockDevice& dev, uint64_t lcn, uint32_t secPerClus,
                              uint32_t pageSize, std::vector<uint8_t>& outBuf) {
        const uint64_t secSize = dev.getBlockSize();
        if (secSize == 0 || pageSize == 0 || (pageSize % secSize) != 0) {
            return Status::InvalidParameter;
        }
        const uint64_t secCount = pageSize / secSize;
        if (lcn > UINT64_MAX / secPerClus) return Status::InvalidParameter;
        const uint64_t startLba = lcn * secPerClus;
        if (startLba > dev.getTotalBlocks() || secCount > dev.getTotalBlocks() - startLba) {
            return Status::InvalidParameter;
        }
        outBuf.resize(pageSize);
        for (uint64_t i = 0; i < secCount; ++i) {
            std::span<uint8_t> dst(outBuf.data() + static_cast<size_t>(i * secSize), static_cast<size_t>(secSize));
            Status st = dev.readBlock(startLba + i, dst);
            if (!IsSuccess(st)) return st;
        }
        return Status::Success;
    }

    static Status writeRawPage(IBlockDevice& dev, uint64_t lcn, uint32_t secPerClus,
                               std::span<const uint8_t> buf) {
        const uint64_t secSize = dev.getBlockSize();
        if (secSize == 0 || buf.empty() || (buf.size() % secSize) != 0) {
            return Status::InvalidParameter;
        }
        const uint64_t secCount = buf.size() / secSize;
        if (lcn > UINT64_MAX / secPerClus) return Status::InvalidParameter;
        const uint64_t startLba = lcn * secPerClus;
        if (startLba > dev.getTotalBlocks() || secCount > dev.getTotalBlocks() - startLba) {
            return Status::InvalidParameter;
        }
        for (uint64_t i = 0; i < secCount; ++i) {
            std::span<const uint8_t> src(buf.data() + static_cast<size_t>(i * secSize), static_cast<size_t>(secSize));
            Status st = dev.writeBlock(startLba + i, src);
            if (!IsSuccess(st)) return st;
        }
        return Status::Success;
    }

    Status readClusterLocked(IBlockDevice& dev, uint64_t lcn, std::vector<uint8_t>& outBuf) const {
        return readRawPage(dev, lcn, sectorsPerCluster_, clusterSize_, outBuf);
    }

    Status writeClusterLocked(IBlockDevice& dev, uint64_t lcn, std::span<const uint8_t> buf) const {
        if (buf.size() != clusterSize_) return Status::InvalidParameter;
        return writeRawPage(dev, lcn, sectorsPerCluster_, buf);
    }

    static void stampPageHeader(std::vector<uint8_t>& pageBuf,
                                uint32_t signature,
                                uint64_t selfLcn,
                                uint32_t tableId,
                                uint64_t seqNo,
                                uint64_t virtualClock,
                                const std::array<uint32_t, 4>& volumeGuid) {
        RefsPageHeader hdr{};
        hdr.signature = signature;
        hdr.flags = REFS_PAGE_FLAG_CHECKSUMMED;
        hdr.virtualClock = virtualClock;
        hdr.selfLcn = selfLcn;
        hdr.seqNo = seqNo;
        hdr.tableId = tableId;
        hdr.pageSize = static_cast<uint32_t>(pageBuf.size());
        std::memcpy(hdr.volumeGuid, volumeGuid.data(), sizeof(hdr.volumeGuid));
        hdr.checksum = 0;
        std::memcpy(pageBuf.data(), &hdr, sizeof(hdr));

        hdr.checksum = computePageChecksum(pageBuf);
        std::memcpy(pageBuf.data(), &hdr, sizeof(hdr));
    }

    static bool verifyPageHeader(std::span<const uint8_t> pageBuf,
                                 uint32_t expectedSig,
                                 uint64_t expectedLcn,
                                 uint32_t expectedTableId,
                                 const uint32_t* expectedGuid,
                                 RefsPageHeader& outHdr) noexcept {
        if (pageBuf.size() < sizeof(RefsPageHeader)) return false;
        std::memcpy(&outHdr, pageBuf.data(), sizeof(outHdr));
        if (outHdr.signature != expectedSig) return false;
        if (outHdr.pageSize != pageBuf.size()) return false;
        if (outHdr.selfLcn != expectedLcn) return false;
        if (expectedTableId != UINT32_MAX && outHdr.tableId != expectedTableId) return false;
        if (expectedGuid != nullptr && std::memcmp(outHdr.volumeGuid, expectedGuid, 16) != 0) return false;
        return outHdr.checksum == computePageChecksum(pageBuf);
    }

    // ------------------------------------------------------------------------
    // VBR, Superblock & Checkpoint Validation Helpers
    // ------------------------------------------------------------------------

    static bool isRefsOemId(const char (&oem)[8]) noexcept {
        return (std::memcmp(oem, "ReFS\0\0\0\0", 8) == 0) ||
               (std::memcmp(oem, "ReFS    ", 8) == 0);
    }

    static bool isValidVbrGeometry(const RefsBootSector& vbr) noexcept {
        if (vbr.bytesPerSector == 0 ||
            (vbr.bytesPerSector != 512 && vbr.bytesPerSector != 4096) ||
            vbr.sectorsPerCluster == 0 ||
            vbr.totalSectors == 0) {
            return false;
        }
        const uint64_t clusBytes = static_cast<uint64_t>(vbr.bytesPerSector) * static_cast<uint64_t>(vbr.sectorsPerCluster);
        if (clusBytes < 4096 || clusBytes > (64ULL * 1024ULL * 1024ULL)) {
            return false;
        }
        return true;
    }

    static Status loadAndValidateVbr(IBlockDevice& dev,
                                     RefsBootSector& outVbr,
                                     bool& primaryOk,
                                     bool& backupOk) {
        primaryOk = false;
        backupOk = false;

        const uint64_t secSize = dev.getBlockSize();
        const uint64_t totalBlocks = dev.getTotalBlocks();
        if (secSize < 512 || totalBlocks == 0) return Status::InvalidParameter;

        std::vector<uint8_t> sec0(static_cast<size_t>(secSize));
        Status r0 = dev.readBlock(0, sec0);
        if (!IsSuccess(r0)) return r0;

        RefsBootSector vbr0{};
        std::memcpy(&vbr0, sec0.data(), sizeof(vbr0));
        const bool primaryHasSig = isRefsOemId(vbr0.oemId) && vbr0.signature == REFS_BOOT_SIGNATURE;

        if (primaryHasSig) {
            if (!isValidVbrGeometry(vbr0)) {
                return Status::CorruptVolume;
            }
            primaryOk = (vbr0.vbrChecksum == computeVbrChecksum(vbr0));
        }

        RefsBootSector vbrBak{};
        if (totalBlocks > 1) {
            std::vector<uint8_t> secLast(static_cast<size_t>(secSize));
            if (IsSuccess(dev.readBlock(totalBlocks - 1, secLast))) {
                std::memcpy(&vbrBak, secLast.data(), sizeof(vbrBak));
                if (isRefsOemId(vbrBak.oemId) &&
                    vbrBak.signature == REFS_BOOT_SIGNATURE &&
                    isValidVbrGeometry(vbrBak) &&
                    vbrBak.vbrChecksum == computeVbrChecksum(vbrBak)) {
                    backupOk = true;
                }
            }
        }

        if (primaryOk) {
            outVbr = vbr0;
            return Status::Success;
        }
        if (backupOk) {
            outVbr = vbrBak;
            return Status::Success;
        }
        if (primaryHasSig) {
            return Status::DataChecksumError;
        }
        return Status::VolumeNotMounted;
    }

    static bool readVerifySuperblock(IBlockDevice& dev,
                                     uint64_t lcn,
                                     uint32_t secPerClus,
                                     uint32_t pageSize,
                                     uint64_t expectedTotalClusters,
                                     uint32_t expectedClusterSize,
                                     RefsSuperblock& outSb) {
        if (lcn >= expectedTotalClusters) return false;
        std::vector<uint8_t> pageBuf;
        if (!IsSuccess(readRawPage(dev, lcn, secPerClus, pageSize, pageBuf))) return false;
        RefsPageHeader hdr{};
        if (!verifyPageHeader(pageBuf, REFS_SUPERBLOCK_SIG, lcn, UINT32_MAX, nullptr, hdr)) {
            return false;
        }
        if (pageBuf.size() < sizeof(RefsSuperblock)) return false;
        std::memcpy(&outSb, pageBuf.data(), sizeof(outSb));
        if (outSb.totalClusters != expectedTotalClusters ||
            outSb.clusterSize != expectedClusterSize ||
            outSb.metadataPageSize != pageSize ||
            outSb.majorVersion != REFS_MAJOR_VERSION_3 ||
            outSb.primaryCheckpointLcn >= expectedTotalClusters ||
            outSb.secondaryCheckpointLcn >= expectedTotalClusters) {
            return false;
        }
        return true;
    }

    static bool readVerifyCheckpoint(IBlockDevice& dev,
                                     uint64_t lcn,
                                     uint32_t secPerClus,
                                     uint32_t pageSize,
                                     const uint32_t (&expectedGuid)[4],
                                     uint64_t expectedTotalClusters,
                                     RefsCheckpoint& outCk) {
        if (lcn >= expectedTotalClusters) return false;
        std::vector<uint8_t> pageBuf;
        if (!IsSuccess(readRawPage(dev, lcn, secPerClus, pageSize, pageBuf))) return false;
        RefsPageHeader hdr{};
        if (!verifyPageHeader(pageBuf, REFS_CHECKPOINT_SIG, lcn, UINT32_MAX, expectedGuid, hdr)) {
            return false;
        }
        if (pageBuf.size() < sizeof(RefsCheckpoint)) return false;
        std::memcpy(&outCk, pageBuf.data(), sizeof(outCk));
        if (outCk.totalClusters != expectedTotalClusters ||
            outCk.seqNo == 0 ||
            outCk.seqNo != outCk.header.seqNo ||
            outCk.allocatorPageCount == 0 ||
            outCk.allocatorPageCount > expectedTotalClusters ||
            outCk.objectTableLevels > REFS_MAX_BTREE_LEVELS ||
            outCk.containerTableLevels > REFS_MAX_BTREE_LEVELS ||
            outCk.rootDirTreeLevels > REFS_MAX_BTREE_LEVELS ||
            outCk.checksumTreeLevels > REFS_MAX_BTREE_LEVELS ||
            outCk.allocatorBitmapRootLcn >= expectedTotalClusters ||
            outCk.objectTableRootLcn >= expectedTotalClusters ||
            outCk.containerTableRootLcn >= expectedTotalClusters ||
            outCk.rootDirTreeRootLcn >= expectedTotalClusters ||
            outCk.checksumTreeRootLcn >= expectedTotalClusters) {
            return false;
        }
        return true;
    }

    // ------------------------------------------------------------------------
    // CoW Multi-Level B+Tree ("MSB+") Writer, Reader & Scrubber
    // ------------------------------------------------------------------------

    Status writeBPlusTreeLocked(IBlockDevice& dev,
                                uint32_t tableId,
                                uint64_t txSeqNo,
                                uint64_t txClock,
                                const std::vector<BTreeEntry>& sortedEntries,
                                std::vector<uint8_t>& nextBitmap,
                                const std::unordered_set<uint64_t>& protectedLcns,
                                uint64_t& outRootLcn,
                                uint32_t& outLevels,
                                std::vector<uint64_t>& outAllocatedLcns) const {
        const size_t usableSpace = metadataPageSize_ - sizeof(RefsBTreeNodeHeader);

        // Partition entries into leaf buckets
        struct NodeBucket {
            size_t startIdx{0};
            size_t endIdx{0};
            uint64_t lcn{0};
        };

        std::vector<NodeBucket> leafBuckets;
        if (sortedEntries.empty()) {
            uint64_t lcn = 0;
            if (!findFreeClusterLocked(nextBitmap, protectedLcns, lcn)) return Status::DiskFull;
            bitmapSet(nextBitmap, lcn, true);
            outAllocatedLcns.push_back(lcn);
            leafBuckets.push_back(NodeBucket{0, 0, lcn});
        } else {
            size_t idx = 0;
            while (idx < sortedEntries.size()) {
                size_t used = 0;
                size_t start = idx;
                while (idx < sortedEntries.size()) {
                    const size_t recBytes = sizeof(RefsBTreeSlot) + sortedEntries[idx].key.size() + sortedEntries[idx].val.size();
                    if (recBytes > usableSpace) return Status::InvalidParameter;
                    if (idx > start && used + recBytes > usableSpace) break;
                    used += recBytes;
                    ++idx;
                }
                uint64_t lcn = 0;
                if (!findFreeClusterLocked(nextBitmap, protectedLcns, lcn)) return Status::DiskFull;
                bitmapSet(nextBitmap, lcn, true);
                outAllocatedLcns.push_back(lcn);
                leafBuckets.push_back(NodeBucket{start, idx, lcn});
            }
        }

        // Emit Level-0 Leaf Nodes with sibling links and full-page CRC64
        std::vector<BTreeEntry> parentEntries;
        parentEntries.reserve(leafBuckets.size());

        std::vector<uint8_t> pageBuf(metadataPageSize_, 0);
        for (size_t b = 0; b < leafBuckets.size(); ++b) {
            std::memset(pageBuf.data(), 0, pageBuf.size());
            const auto& bucket = leafBuckets[b];
            const uint32_t count = static_cast<uint32_t>(bucket.endIdx - bucket.startIdx);

            uint32_t tailCursor = metadataPageSize_;
            uint32_t slotCursor = static_cast<uint32_t>(sizeof(RefsBTreeNodeHeader));

            for (size_t i = bucket.startIdx; i < bucket.endIdx; ++i) {
                const auto& ent = sortedEntries[i];
                const uint32_t payloadLen = static_cast<uint32_t>(ent.key.size() + ent.val.size());
                tailCursor -= payloadLen;
                if (!ent.key.empty()) {
                    std::memcpy(pageBuf.data() + tailCursor, ent.key.data(), ent.key.size());
                }
                if (!ent.val.empty()) {
                    std::memcpy(pageBuf.data() + tailCursor + ent.key.size(), ent.val.data(), ent.val.size());
                }
                RefsBTreeSlot slot{};
                slot.recordOffset = tailCursor;
                slot.keyLength = static_cast<uint16_t>(ent.key.size());
                slot.valLength = static_cast<uint16_t>(ent.val.size());
                std::memcpy(pageBuf.data() + slotCursor, &slot, sizeof(slot));
                slotCursor += static_cast<uint32_t>(sizeof(RefsBTreeSlot));
            }

            RefsBTreeNodeHeader nh{};
            nh.level = 0;
            nh.entryCount = count;
            nh.dataStartOffset = static_cast<uint32_t>(sizeof(RefsBTreeNodeHeader));
            nh.freeSpaceBytes = tailCursor - slotCursor;
            nh.prevLeafLcn = (b > 0) ? leafBuckets[b - 1].lcn : 0;
            nh.nextLeafLcn = (b + 1 < leafBuckets.size()) ? leafBuckets[b + 1].lcn : 0;
            std::memcpy(pageBuf.data(), &nh, sizeof(nh));

            stampPageHeader(pageBuf, REFS_MSBPLUS_SIG, bucket.lcn, tableId, txSeqNo, txClock, volumeGuid_);
            Status wSt = writeRawPage(dev, bucket.lcn, sectorsPerCluster_, pageBuf);
            if (!IsSuccess(wSt)) return wSt;

            BTreeEntry pe;
            if (bucket.startIdx < bucket.endIdx) {
                pe.key = sortedEntries[bucket.startIdx].key;
            }
            pe.val.resize(sizeof(uint64_t));
            std::memcpy(pe.val.data(), &bucket.lcn, sizeof(uint64_t));
            parentEntries.push_back(std::move(pe));
        }

        // Build Interior Index Levels (Level 1, 2, ...) until a single Root Node remains
        uint32_t level = 0;
        while (parentEntries.size() > 1) {
            ++level;
            std::vector<BTreeEntry> nextLevelEntries;
            size_t idx = 0;
            while (idx < parentEntries.size()) {
                size_t used = 0;
                size_t start = idx;
                while (idx < parentEntries.size()) {
                    const size_t recBytes = sizeof(RefsBTreeSlot) + parentEntries[idx].key.size() + parentEntries[idx].val.size();
                    if (recBytes > usableSpace) return Status::InvalidParameter;
                    if (idx > start && used + recBytes > usableSpace) break;
                    used += recBytes;
                    ++idx;
                }

                uint64_t nodeLcn = 0;
                if (!findFreeClusterLocked(nextBitmap, protectedLcns, nodeLcn)) return Status::DiskFull;
                bitmapSet(nextBitmap, nodeLcn, true);
                outAllocatedLcns.push_back(nodeLcn);

                std::memset(pageBuf.data(), 0, pageBuf.size());
                uint32_t tailCursor = metadataPageSize_;
                uint32_t slotCursor = static_cast<uint32_t>(sizeof(RefsBTreeNodeHeader));

                for (size_t i = start; i < idx; ++i) {
                    const auto& ent = parentEntries[i];
                    const uint32_t payloadLen = static_cast<uint32_t>(ent.key.size() + ent.val.size());
                    tailCursor -= payloadLen;
                    if (!ent.key.empty()) {
                        std::memcpy(pageBuf.data() + tailCursor, ent.key.data(), ent.key.size());
                    }
                    if (!ent.val.empty()) {
                        std::memcpy(pageBuf.data() + tailCursor + ent.key.size(), ent.val.data(), ent.val.size());
                    }
                    RefsBTreeSlot slot{};
                    slot.recordOffset = tailCursor;
                    slot.keyLength = static_cast<uint16_t>(ent.key.size());
                    slot.valLength = static_cast<uint16_t>(ent.val.size());
                    std::memcpy(pageBuf.data() + slotCursor, &slot, sizeof(slot));
                    slotCursor += static_cast<uint32_t>(sizeof(RefsBTreeSlot));
                }

                RefsBTreeNodeHeader nh{};
                nh.level = level;
                nh.entryCount = static_cast<uint32_t>(idx - start);
                nh.dataStartOffset = static_cast<uint32_t>(sizeof(RefsBTreeNodeHeader));
                nh.freeSpaceBytes = tailCursor - slotCursor;
                nh.prevLeafLcn = 0;
                nh.nextLeafLcn = 0;
                std::memcpy(pageBuf.data(), &nh, sizeof(nh));

                stampPageHeader(pageBuf, REFS_MSBPLUS_SIG, nodeLcn, tableId, txSeqNo, txClock, volumeGuid_);
                Status wSt = writeRawPage(dev, nodeLcn, sectorsPerCluster_, pageBuf);
                if (!IsSuccess(wSt)) return wSt;

                BTreeEntry pe;
                pe.key = parentEntries[start].key;
                pe.val.resize(sizeof(uint64_t));
                std::memcpy(pe.val.data(), &nodeLcn, sizeof(uint64_t));
                nextLevelEntries.push_back(std::move(pe));
            }
            parentEntries = std::move(nextLevelEntries);
        }

        uint64_t rootLcn = 0;
        std::memcpy(&rootLcn, parentEntries[0].val.data(), sizeof(uint64_t));
        outRootLcn = rootLcn;
        outLevels = level;
        return Status::Success;
    }

    static Status readBPlusTreeNode(IBlockDevice& dev,
                                    uint64_t nodeLcn,
                                    uint32_t expectedLevel,
                                    uint32_t expectedTableId,
                                    uint32_t secPerClus,
                                    uint32_t pageSize,
                                    const uint32_t (&expectedGuid)[4],
                                    uint64_t totalClusters,
                                    std::vector<BTreeEntry>& outLeafEntries,
                                    std::unordered_set<uint64_t>& visitedLcns,
                                    uint64_t* pagesScanned,
                                    uint64_t* pageErrors) {
        if (pagesScanned) (*pagesScanned) += 1;
        if (expectedLevel > REFS_MAX_BTREE_LEVELS ||
            nodeLcn < REFS_FIRST_ALLOCATABLE_LCN || nodeLcn >= totalClusters - 4) {
            if (pageErrors) (*pageErrors) += 1;
            return Status::CorruptVolume;
        }
        if (!visitedLcns.insert(nodeLcn).second) {
            if (pageErrors) (*pageErrors) += 1;
            return Status::CorruptVolume; // Cycle detected
        }

        std::vector<uint8_t> pageBuf;
        Status rSt = readRawPage(dev, nodeLcn, secPerClus, pageSize, pageBuf);
        if (!IsSuccess(rSt)) {
            if (pageErrors) (*pageErrors) += 1;
            return rSt;
        }

        RefsPageHeader hdr{};
        if (!verifyPageHeader(pageBuf, REFS_MSBPLUS_SIG, nodeLcn, expectedTableId, expectedGuid, hdr)) {
            if (pageErrors) (*pageErrors) += 1;
            return Status::DataChecksumError;
        }

        RefsBTreeNodeHeader nh{};
        std::memcpy(&nh, pageBuf.data(), sizeof(nh));
        if (nh.level != expectedLevel || nh.dataStartOffset != sizeof(RefsBTreeNodeHeader)) {
            if (pageErrors) (*pageErrors) += 1;
            return Status::CorruptVolume;
        }

        const size_t maxEntries = (pageSize - static_cast<size_t>(nh.dataStartOffset)) / sizeof(RefsBTreeSlot);
        if (nh.entryCount > maxEntries) {
            if (pageErrors) (*pageErrors) += 1;
            return Status::CorruptVolume;
        }
        const size_t slotsEnd = static_cast<size_t>(nh.dataStartOffset) +
                                static_cast<size_t>(nh.entryCount) * sizeof(RefsBTreeSlot);

        Status worstErr = Status::Success;
        for (uint32_t i = 0; i < nh.entryCount; ++i) {
            RefsBTreeSlot slot{};
            std::memcpy(&slot, pageBuf.data() + nh.dataStartOffset + static_cast<size_t>(i) * sizeof(RefsBTreeSlot), sizeof(slot));
            const size_t recLen = static_cast<size_t>(slot.keyLength) + static_cast<size_t>(slot.valLength);
            if (slot.recordOffset < slotsEnd || slot.recordOffset > pageSize || recLen > pageSize - slot.recordOffset) {
                if (pageErrors) (*pageErrors) += 1;
                return Status::CorruptVolume;
            }
            const size_t recEnd = static_cast<size_t>(slot.recordOffset) + recLen;

            if (nh.level == 0) {
                BTreeEntry ent;
                ent.key.assign(pageBuf.data() + slot.recordOffset,
                               pageBuf.data() + slot.recordOffset + slot.keyLength);
                ent.val.assign(pageBuf.data() + slot.recordOffset + slot.keyLength,
                               pageBuf.data() + recEnd);
                outLeafEntries.push_back(std::move(ent));
            } else {
                if (slot.valLength != sizeof(uint64_t)) {
                    if (pageErrors) (*pageErrors) += 1;
                    return Status::CorruptVolume;
                }
                uint64_t childLcn = 0;
                std::memcpy(&childLcn, pageBuf.data() + slot.recordOffset + slot.keyLength, sizeof(uint64_t));
                Status cSt = readBPlusTreeNode(dev, childLcn, expectedLevel - 1, expectedTableId,
                                               secPerClus, pageSize, expectedGuid, totalClusters,
                                               outLeafEntries, visitedLcns, pagesScanned, pageErrors);
                if (!IsSuccess(cSt)) {
                    if (!pageErrors) return cSt; // Fast-fail on mount; continue full scan during scrub
                    worstErr = cSt;
                }
            }
        }
        return worstErr;
    }

    // ------------------------------------------------------------------------
    // Format Implementation
    // ------------------------------------------------------------------------

    Status formatLocked(IBlockDevice& dev, uint32_t clusterSize, std::wstring_view volumeLabel) {
        if (!dev.isOnline()) return Status::NoSuchDevice;

        const uint64_t secSize = dev.getBlockSize();
        if (secSize != 512 && secSize != 4096) {
            return Status::InvalidParameter;
        }
        if (clusterSize < 4096 || (clusterSize % secSize) != 0 || clusterSize > (64u * 1024u * 1024u)) {
            return Status::InvalidParameter;
        }

        const uint64_t totalSectors = dev.getTotalBlocks();
        if (totalSectors < 4096) {
            return Status::DiskFull;
        }

        const uint32_t secPerClus = static_cast<uint32_t>(clusterSize / secSize);
        if (secPerClus == 0) return Status::InvalidParameter;

        const uint64_t totalClusters = totalSectors / secPerClus;
        if (totalClusters < REFS_MIN_CLUSTERS) {
            return Status::DiskFull;
        }

        clearStateLocked();

        bytesPerSector_ = static_cast<uint32_t>(secSize);
        sectorsPerCluster_ = secPerClus;
        totalSectors_ = totalSectors;
        clusterSize_ = clusterSize;
        metadataPageSize_ = computeMetadataPageSize(clusterSize);
        totalClusters_ = totalClusters;
        volumeSerialNumber_ = 0x8E21F4A0B9C371D5ULL;
        volumeFlags_ = 0;
        volumeLabel_ = std::wstring(volumeLabel.substr(0, REFS_MAX_LABEL_CHARS));
        volumeGuid_ = {0x54495441u, 0x4E524546u, 0x535F5356u, 0x00261001u};
        seqNo_ = 0;
        virtualClock_ = 0;
        nextObjectId_ = 0x600;

        // 1. Write Primary VBR (Sector 0) and Backup VBR (Last Sector)
        Status vbrSt = writeBothVbrsLocked(dev);
        if (!IsSuccess(vbrSt)) return vbrSt;

        // 2. Initialize Root Directory object (ID = REFS_TABLE_ROOT_DIRECTORY = 4)
        const uint64_t now = currentFileTime();
        ObjectEntry root{};
        root.objectId = REFS_TABLE_ROOT_DIRECTORY;
        root.parentObjectId = REFS_TABLE_ROOT_DIRECTORY;
        root.attributes = FILE_ATTR_DIRECTORY;
        root.isDirectory = true;
        root.integrityStream = false;
        root.creationTime = now;
        root.lastAccessTime = now;
        root.lastWriteTime = now;
        root.changeTime = now;
        objects_[REFS_TABLE_ROOT_DIRECTORY] = std::move(root);

        // 3. Allocate & commit initial metadata B+trees, Allocator Bitmap & Dual Checkpoints (seqNo = 1)
        allocatedBitmap_.assign(static_cast<size_t>((totalClusters_ + 7) / 8), 0);
        markSystemReservedClusters(allocatedBitmap_, totalClusters_);

        Status ckSt = commitTransactionLocked(dev, {});
        if (!IsSuccess(ckSt)) {
            clearStateLocked();
            return ckSt;
        }

        // 4. Write Primary Superblock (Cluster 0x1E) and Backup Superblocks (totalClusters - 3 & -2)
        Status sbSt = writeAllSuperblocksLocked(dev);
        if (!IsSuccess(sbSt)) {
            clearStateLocked();
            return sbSt;
        }

        dev.flush();
        rawDevice_ = &dev;
        mounted_ = true;
        return Status::Success;
    }

    Status writeBothVbrsLocked(IBlockDevice& dev) const {
        RefsBootSector boot{};
        boot.bytesPerSector = bytesPerSector_;
        boot.sectorsPerCluster = sectorsPerCluster_;
        boot.totalSectors = totalSectors_;
        boot.volumeSerialNumber = volumeSerialNumber_;
        boot.majorVersion = REFS_MAJOR_VERSION_3;
        boot.minorVersion = REFS_MINOR_VERSION_12;
        boot.volumeFlags = volumeFlags_;
        boot.superblockLba1 = REFS_PRIMARY_SUPERBLOCK_LCN * sectorsPerCluster_;
        boot.superblockLba2 = (totalClusters_ - 3) * sectorsPerCluster_;
        boot.superblockLba3 = (totalClusters_ - 2) * sectorsPerCluster_;
        boot.backupVbrLba = totalSectors_ - 1;
        boot.signature = REFS_BOOT_SIGNATURE;
        boot.vbrChecksum = computeVbrChecksum(boot);

        std::vector<uint8_t> secBuf(bytesPerSector_, 0);
        std::memcpy(secBuf.data(), &boot, sizeof(boot));

        Status st = dev.writeBlock(0, secBuf);
        if (!IsSuccess(st)) return st;
        st = dev.writeBlock(boot.backupVbrLba, secBuf);
        return st;
    }

    Status writeAllSuperblocksLocked(IBlockDevice& dev) const {
        const std::array<uint64_t, 3> sbLcns = {
            REFS_PRIMARY_SUPERBLOCK_LCN,
            totalClusters_ - 3,
            totalClusters_ - 2
        };

        std::vector<uint8_t> pageBuf(metadataPageSize_, 0);
        for (uint64_t lcn : sbLcns) {
            std::memset(pageBuf.data(), 0, pageBuf.size());
            RefsSuperblock sb{};
            sb.majorVersion = REFS_MAJOR_VERSION_3;
            sb.minorVersion = REFS_MINOR_VERSION_12;
            sb.totalClusters = totalClusters_;
            sb.clusterSize = clusterSize_;
            sb.metadataPageSize = metadataPageSize_;
            sb.volumeSerialNumber = volumeSerialNumber_;
            sb.primaryCheckpointLcn = REFS_PRIMARY_CHECKPOINT_LCN;
            sb.secondaryCheckpointLcn = totalClusters_ - 4;
            sb.backupSuperblock1Lcn = totalClusters_ - 3;
            sb.backupSuperblock2Lcn = totalClusters_ - 2;
            sb.latestCheckpointSeq = seqNo_ ? seqNo_ : 1;
            encodeLabelToU16(volumeLabel_, sb.volumeLabel, sb.volumeLabelLen);
            std::memcpy(pageBuf.data(), &sb, sizeof(sb));

            stampPageHeader(pageBuf, REFS_SUPERBLOCK_SIG, lcn, REFS_TABLE_SCHEMA,
                            seqNo_ ? seqNo_ : 1, virtualClock_ ? virtualClock_ : 1, volumeGuid_);
            Status st = writeRawPage(dev, lcn, sectorsPerCluster_, pageBuf);
            if (!IsSuccess(st)) return st;
        }
        return Status::Success;
    }

    // ------------------------------------------------------------------------
    // Atomic CoW Transaction Commit (All 5 Tables + Two-Phase Dual Checkpoint)
    // ------------------------------------------------------------------------

    Status commitTransactionLocked(IBlockDevice& dev, const std::vector<uint64_t>& freedOldDataLcns) {
        const uint64_t nextSeq = seqNo_ + 1;
        const uint64_t nextClock = virtualClock_ + 1;

        // Protect all currently active metadata pages AND just-freed data clusters until
        // the new Checkpoint is durably committed (zero write-hole CoW guarantee!).
        std::unordered_set<uint64_t> protectedLcns = buildProtectedSetLocked();
        for (uint64_t lcn : freedOldDataLcns) {
            protectedLcns.insert(lcn);
        }

        // Construct clean staging bitmap containing reserved clusters + live data clusters
        std::vector<uint8_t> nextBitmap(static_cast<size_t>((totalClusters_ + 7) / 8), 0);
        markSystemReservedClusters(nextBitmap, totalClusters_);
        for (const auto& [lcn, rc] : clusterRefCounts_) {
            if (rc > 0 && lcn < totalClusters_) {
                bitmapSet(nextBitmap, lcn, true);
            }
        }

        std::vector<uint64_t> newMetaLcns;

        // 1. Serialize Object Table B+Tree (Object Metadata + Coalesced Extent Runs)
        std::vector<BTreeEntry> objectEntries;
        for (const auto& [oid, obj] : objects_) {
            const auto runs = coalesceExtentsLocked(obj);

            RefsDiskObjectRecord rec{};
            rec.objectId = obj.objectId;
            rec.parentObjectId = obj.parentObjectId;
            rec.attributes = obj.attributes;
            rec.flags = (obj.isDirectory ? REFS_OBJ_FLAG_DIRECTORY : 0u) |
                        (obj.integrityStream ? REFS_OBJ_FLAG_INTEGRITY : 0u);
            rec.fileSize = obj.fileSize;
            rec.allocatedSize = obj.allocatedSize;
            rec.creationTime = obj.creationTime;
            rec.lastAccessTime = obj.lastAccessTime;
            rec.lastWriteTime = obj.lastWriteTime;
            rec.changeTime = obj.changeTime;
            rec.wholeFileChecksum = obj.wholeFileChecksum;
            rec.extentCount = static_cast<uint32_t>(runs.size());

            BTreeEntry metaEnt;
            appendBe64(metaEnt.key, oid);
            metaEnt.key.push_back(REFS_OBJ_REC_METADATA);
            metaEnt.val.resize(sizeof(rec));
            std::memcpy(metaEnt.val.data(), &rec, sizeof(rec));
            objectEntries.push_back(std::move(metaEnt));

            for (const auto& run : runs) {
                BTreeEntry extEnt;
                appendBe64(extEnt.key, oid);
                extEnt.key.push_back(REFS_OBJ_REC_EXTENT);
                appendBe64(extEnt.key, run.vcn);
                extEnt.val.resize(sizeof(run));
                std::memcpy(extEnt.val.data(), &run, sizeof(run));
                objectEntries.push_back(std::move(extEnt));
            }
        }

        uint64_t objectRootLcn = 0;
        uint32_t objectLevels = 0;
        Status st = writeBPlusTreeLocked(dev, REFS_TABLE_OBJECT_ID, nextSeq, nextClock, objectEntries,
                                         nextBitmap, protectedLcns, objectRootLcn, objectLevels, newMetaLcns);
        if (!IsSuccess(st)) return st;

        // 2. Serialize Root Directory / Namespace B+Tree
        std::vector<BTreeEntry> dirTreeEntries;
        dirTreeEntries.reserve(dirEntries_.size());
        for (const auto& [keyPair, childId] : dirEntries_) {
            BTreeEntry ent;
            appendBe64(ent.key, keyPair.first);
            const uint16_t nameLen = static_cast<uint16_t>(std::min<size_t>(keyPair.second.size(), REFS_MAX_COMPONENT_CHARS));
            ent.key.push_back(static_cast<uint8_t>((nameLen >> 8) & 0xFFu));
            ent.key.push_back(static_cast<uint8_t>(nameLen & 0xFFu));
            appendUtf16Le(ent.key, std::wstring_view(keyPair.second).substr(0, nameLen));

            RefsDiskDirEntry de{};
            de.childObjectId = childId;
            auto cIt = objects_.find(childId);
            if (cIt != objects_.end()) {
                de.attributes = cIt->second.attributes;
                de.flags = cIt->second.isDirectory ? REFS_OBJ_FLAG_DIRECTORY : 0u;
            }
            ent.val.resize(sizeof(de));
            std::memcpy(ent.val.data(), &de, sizeof(de));
            dirTreeEntries.push_back(std::move(ent));
        }
        std::sort(dirTreeEntries.begin(), dirTreeEntries.end(),
                  [](const BTreeEntry& a, const BTreeEntry& b) { return a.key < b.key; });

        uint64_t dirRootLcn = 0;
        uint32_t dirLevels = 0;
        st = writeBPlusTreeLocked(dev, REFS_TABLE_ROOT_DIRECTORY, nextSeq, nextClock, dirTreeEntries,
                                  nextBitmap, protectedLcns, dirRootLcn, dirLevels, newMetaLcns);
        if (!IsSuccess(st)) return st;

        // 3. Serialize Container / Refcount Table B+Tree
        std::vector<BTreeEntry> containerEntries;
        containerEntries.reserve(clusterRefCounts_.size());
        for (const auto& [lcn, rc] : clusterRefCounts_) {
            if (rc == 0) continue;
            BTreeEntry ent;
            appendBe64(ent.key, lcn);
            RefsDiskRefCountEntry re{lcn, rc, 0};
            ent.val.resize(sizeof(re));
            std::memcpy(ent.val.data(), &re, sizeof(re));
            containerEntries.push_back(std::move(ent));
        }

        uint64_t containerRootLcn = 0;
        uint32_t containerLevels = 0;
        st = writeBPlusTreeLocked(dev, REFS_TABLE_CONTAINER, nextSeq, nextClock, containerEntries,
                                  nextBitmap, protectedLcns, containerRootLcn, containerLevels, newMetaLcns);
        if (!IsSuccess(st)) return st;

        // 4. Serialize Integrity Stream Checksum B+Tree
        std::vector<BTreeEntry> csumEntries;
        csumEntries.reserve(clusterChecksums_.size());
        for (const auto& [lcn, info] : clusterChecksums_) {
            BTreeEntry ent;
            appendBe64(ent.key, lcn);
            ent.val.resize(sizeof(info));
            std::memcpy(ent.val.data(), &info, sizeof(info));
            csumEntries.push_back(std::move(ent));
        }

        uint64_t csumRootLcn = 0;
        uint32_t csumLevels = 0;
        st = writeBPlusTreeLocked(dev, REFS_TABLE_CHECKSUM, nextSeq, nextClock, csumEntries,
                                  nextBitmap, protectedLcns, csumRootLcn, csumLevels, newMetaLcns);
        if (!IsSuccess(st)) return st;

        // 5. Allocate & Write Free-Space Allocator Bitmap Page(s) ("ALOC")
        const size_t bitmapBytesPerPage = metadataPageSize_ - sizeof(RefsAllocPageHeader);
        const uint64_t bitsPerPage = static_cast<uint64_t>(bitmapBytesPerPage) * 8ULL;
        const uint32_t allocPageCount = static_cast<uint32_t>((totalClusters_ + bitsPerPage - 1) / bitsPerPage);

        std::vector<uint64_t> allocPageLcns;
        allocPageLcns.reserve(allocPageCount);
        for (uint32_t p = 0; p < allocPageCount; ++p) {
            uint64_t lcn = 0;
            if (!findFreeClusterLocked(nextBitmap, protectedLcns, lcn)) return Status::DiskFull;
            bitmapSet(nextBitmap, lcn, true);
            newMetaLcns.push_back(lcn);
            allocPageLcns.push_back(lcn);
        }

        // Now nextBitmap includes ALL live data, reserved, B+tree, AND allocator pages!
        std::vector<uint8_t> allocBuf(metadataPageSize_, 0);
        for (uint32_t p = 0; p < allocPageCount; ++p) {
            std::memset(allocBuf.data(), 0, allocBuf.size());
            const uint64_t firstBit = static_cast<uint64_t>(p) * bitsPerPage;
            const uint64_t remBits = totalClusters_ - firstBit;
            const uint64_t pageBits = std::min(bitsPerPage, remBits);
            const size_t byteOff = static_cast<size_t>(firstBit / 8);
            const size_t copyBytes = static_cast<size_t>((pageBits + 7) / 8);

            RefsAllocPageHeader ah{};
            ah.firstClusterBit = firstBit;
            ah.clusterBitCount = pageBits;
            ah.nextPageLcn = (p + 1 < allocPageCount) ? allocPageLcns[p + 1] : 0;
            std::memcpy(allocBuf.data(), &ah, sizeof(ah));
            if (copyBytes > 0 && byteOff < nextBitmap.size()) {
                const size_t safeBytes = std::min(copyBytes, nextBitmap.size() - byteOff);
                std::memcpy(allocBuf.data() + sizeof(RefsAllocPageHeader), nextBitmap.data() + byteOff, safeBytes);
            }

            stampPageHeader(allocBuf, REFS_ALLOC_SIG, allocPageLcns[p], REFS_TABLE_ALLOCATOR,
                            nextSeq, nextClock, volumeGuid_);
            st = writeRawPage(dev, allocPageLcns[p], sectorsPerCluster_, allocBuf);
            if (!IsSuccess(st)) return st;
        }

        // Phase 1 barrier: all new data + metadata pages are durably on disk before Checkpoint flip!
        st = dev.flush();
        if (!IsSuccess(st)) return st;

        // 6. Two-Phase Atomic Dual Checkpoint Commit (Alternating First Slot, Then Mirror Slot)
        const uint64_t newFreeClusters = countFreeBits(nextBitmap, totalClusters_);

        RefsCheckpoint ck{};
        ck.majorVersion = REFS_MAJOR_VERSION_3;
        ck.minorVersion = REFS_MINOR_VERSION_12;
        ck.seqNo = nextSeq;
        ck.virtualClock = nextClock;
        ck.nextObjectId = nextObjectId_;
        ck.totalClusters = totalClusters_;
        ck.freeClusters = newFreeClusters;
        ck.objectTableRootLcn = objectRootLcn;
        ck.containerTableRootLcn = containerRootLcn;
        ck.allocatorBitmapRootLcn = allocPageLcns[0];
        ck.rootDirTreeRootLcn = dirRootLcn;
        ck.checksumTreeRootLcn = csumRootLcn;
        ck.schemaTableRootLcn = REFS_PRIMARY_SUPERBLOCK_LCN;
        ck.objectTableLevels = objectLevels;
        ck.containerTableLevels = containerLevels;
        ck.rootDirTreeLevels = dirLevels;
        ck.checksumTreeLevels = csumLevels;
        ck.allocatorPageCount = allocPageCount;
        ck.volumeFlags = volumeFlags_;
        encodeLabelToU16(volumeLabel_, ck.volumeLabel, ck.volumeLabelLen);

        const uint64_t slotA = REFS_PRIMARY_CHECKPOINT_LCN;
        const uint64_t slotB = totalClusters_ - 4;
        const uint64_t firstSlot = (nextSeq & 1ULL) ? slotA : slotB;
        const uint64_t secondSlot = (nextSeq & 1ULL) ? slotB : slotA;

        auto writeCheckpointSlot = [&](uint64_t slotLcn) -> Status {
            std::vector<uint8_t> ckBuf(metadataPageSize_, 0);
            std::memcpy(ckBuf.data(), &ck, sizeof(ck));
            stampPageHeader(ckBuf, REFS_CHECKPOINT_SIG, slotLcn, REFS_TABLE_SCHEMA,
                            nextSeq, nextClock, volumeGuid_);
            Status ws = writeRawPage(dev, slotLcn, sectorsPerCluster_, ckBuf);
            if (!IsSuccess(ws)) return ws;
            return dev.flush();
        };

        // Phase 2: write alternating slot first (the other slot still holds intact N-1!)
        st = writeCheckpointSlot(firstSlot);
        if (!IsSuccess(st)) return st;

        // Phase 3: mirror to secondary slot so either slot alone can recover full latest state
        st = writeCheckpointSlot(secondSlot);
        if (!IsSuccess(st)) return st;

        // Commit succeeded: update live state
        seqNo_ = nextSeq;
        virtualClock_ = nextClock;
        allocatedBitmap_ = std::move(nextBitmap);
        freeClusters_ = newFreeClusters;
        activeMetadataLcns_ = std::move(newMetaLcns);
        activeCheckpoint_ = ck;
        return Status::Success;
    }

    // ------------------------------------------------------------------------
    // Hydration From Disk Checkpoint
    // ------------------------------------------------------------------------

    Status hydrateFromCheckpointLocked(IBlockDevice& dev,
                                       const RefsBootSector& vbr,
                                       const RefsSuperblock& sb,
                                       const RefsCheckpoint& ck) {
        const uint32_t secPerClus = vbr.sectorsPerCluster;
        const uint32_t pageSize = sb.metadataPageSize;
        const uint64_t totalClusters = sb.totalClusters;

        // 1. Read & verify Allocator Bitmap pages ("ALOC")
        std::vector<uint8_t> loadedBitmap(static_cast<size_t>((totalClusters + 7) / 8), 0);
        std::unordered_set<uint64_t> metaLcns;
        {
            uint64_t curLcn = ck.allocatorBitmapRootLcn;
            uint32_t pagesRead = 0;
            uint64_t expectedStartBit = 0;
            while (curLcn != 0 && pagesRead < ck.allocatorPageCount) {
                if (curLcn < REFS_FIRST_ALLOCATABLE_LCN || curLcn >= totalClusters - 4) {
                    return Status::CorruptVolume;
                }
                if (!metaLcns.insert(curLcn).second) return Status::CorruptVolume;

                std::vector<uint8_t> buf;
                Status rSt = readRawPage(dev, curLcn, secPerClus, pageSize, buf);
                if (!IsSuccess(rSt)) return rSt;

                RefsPageHeader ph{};
                if (!verifyPageHeader(buf, REFS_ALLOC_SIG, curLcn, REFS_TABLE_ALLOCATOR,
                                      sb.header.volumeGuid, ph)) {
                    return Status::DataChecksumError;
                }
                RefsAllocPageHeader ah{};
                std::memcpy(&ah, buf.data(), sizeof(ah));
                if (ah.firstClusterBit != expectedStartBit || (ah.firstClusterBit % 8) != 0 ||
                    ah.clusterBitCount == 0 || ah.clusterBitCount > totalClusters - ah.firstClusterBit) {
                    return Status::CorruptVolume;
                }

                const size_t byteOff = static_cast<size_t>(ah.firstClusterBit / 8);
                const size_t copyBytes = static_cast<size_t>((ah.clusterBitCount + 7) / 8);
                if (sizeof(RefsAllocPageHeader) + copyBytes > pageSize || byteOff + copyBytes > loadedBitmap.size()) {
                    return Status::CorruptVolume;
                }
                std::memcpy(loadedBitmap.data() + byteOff, buf.data() + sizeof(RefsAllocPageHeader), copyBytes);
                expectedStartBit += ah.clusterBitCount;
                curLcn = ah.nextPageLcn;
                ++pagesRead;
            }
            if (pagesRead != ck.allocatorPageCount || expectedStartBit != totalClusters || curLcn != 0) {
                return Status::CorruptVolume;
            }
        }

        // 2. Read & verify Object Table B+Tree
        std::vector<BTreeEntry> objEntries;
        std::unordered_set<uint64_t> objVisited;
        Status st = readBPlusTreeNode(dev, ck.objectTableRootLcn, ck.objectTableLevels, REFS_TABLE_OBJECT_ID,
                                      secPerClus, pageSize, sb.header.volumeGuid, totalClusters,
                                      objEntries, objVisited, nullptr, nullptr);
        if (!IsSuccess(st)) return st;
        metaLcns.insert(objVisited.begin(), objVisited.end());

        std::map<uint64_t, ObjectEntry> loadedObjects;
        for (const auto& ent : objEntries) {
            if (ent.key.size() == 9 && ent.key[8] == REFS_OBJ_REC_METADATA) {
                if (ent.val.size() != sizeof(RefsDiskObjectRecord)) return Status::CorruptVolume;
                RefsDiskObjectRecord rec{};
                std::memcpy(&rec, ent.val.data(), sizeof(rec));
                ObjectEntry obj{};
                obj.objectId = rec.objectId;
                obj.parentObjectId = rec.parentObjectId;
                obj.attributes = rec.attributes;
                obj.fileSize = rec.fileSize;
                obj.allocatedSize = rec.allocatedSize;
                obj.creationTime = rec.creationTime;
                obj.lastAccessTime = rec.lastAccessTime;
                obj.lastWriteTime = rec.lastWriteTime;
                obj.changeTime = rec.changeTime;
                obj.wholeFileChecksum = rec.wholeFileChecksum;
                obj.isDirectory = (rec.flags & REFS_OBJ_FLAG_DIRECTORY) != 0;
                obj.integrityStream = (rec.flags & REFS_OBJ_FLAG_INTEGRITY) != 0;
                loadedObjects[obj.objectId] = std::move(obj);
            }
        }
        for (const auto& ent : objEntries) {
            if (ent.key.size() == 17 && ent.key[8] == REFS_OBJ_REC_EXTENT) {
                if (ent.val.size() != sizeof(RefsDiskExtentRun)) return Status::CorruptVolume;
                const uint64_t oid = readBe64(ent.key.data());
                auto oIt = loadedObjects.find(oid);
                if (oIt == loadedObjects.end()) return Status::CorruptVolume;
                RefsDiskExtentRun run{};
                std::memcpy(&run, ent.val.data(), sizeof(run));
                if (run.lcn < REFS_FIRST_ALLOCATABLE_LCN ||
                    run.clusterCount == 0 ||
                    run.lcn > totalClusters - 4 ||
                    run.clusterCount > (totalClusters - 4) - run.lcn ||
                    run.vcn > UINT64_MAX - run.clusterCount) {
                    return Status::CorruptVolume;
                }
                for (uint64_t k = 0; k < run.clusterCount; ++k) {
                    oIt->second.vcnToLcn[run.vcn + k] = run.lcn + k;
                }
            }
        }
        if (loadedObjects.find(REFS_TABLE_ROOT_DIRECTORY) == loadedObjects.end()) {
            return Status::CorruptVolume;
        }

        // 3. Read & verify Root Directory / Namespace B+Tree
        std::vector<BTreeEntry> dirLeafEntries;
        std::unordered_set<uint64_t> dirVisited;
        st = readBPlusTreeNode(dev, ck.rootDirTreeRootLcn, ck.rootDirTreeLevels, REFS_TABLE_ROOT_DIRECTORY,
                               secPerClus, pageSize, sb.header.volumeGuid, totalClusters,
                               dirLeafEntries, dirVisited, nullptr, nullptr);
        if (!IsSuccess(st)) return st;
        metaLcns.insert(dirVisited.begin(), dirVisited.end());

        std::map<std::pair<uint64_t, std::wstring>, uint64_t> loadedDirEntries;
        for (const auto& ent : dirLeafEntries) {
            if (ent.key.size() < 10 || ent.val.size() != sizeof(RefsDiskDirEntry)) {
                return Status::CorruptVolume;
            }
            const uint64_t parentId = readBe64(ent.key.data());
            const uint16_t nameLen = static_cast<uint16_t>(
                (static_cast<uint16_t>(ent.key[8]) << 8) | static_cast<uint16_t>(ent.key[9])
            );
            if (nameLen == 0 || ent.key.size() != 10 + static_cast<size_t>(nameLen) * 2) {
                return Status::CorruptVolume;
            }
            std::wstring name = decodeUtf16Le(ent.key.data() + 10, nameLen);
            RefsDiskDirEntry de{};
            std::memcpy(&de, ent.val.data(), sizeof(de));
            if (de.childObjectId == parentId || loadedObjects.find(de.childObjectId) == loadedObjects.end()) {
                return Status::CorruptVolume;
            }
            loadedDirEntries[{parentId, std::move(name)}] = de.childObjectId;
        }

        // 4. Read & verify Container / Refcount B+Tree
        std::vector<BTreeEntry> containerLeafEntries;
        std::unordered_set<uint64_t> containerVisited;
        st = readBPlusTreeNode(dev, ck.containerTableRootLcn, ck.containerTableLevels, REFS_TABLE_CONTAINER,
                               secPerClus, pageSize, sb.header.volumeGuid, totalClusters,
                               containerLeafEntries, containerVisited, nullptr, nullptr);
        if (!IsSuccess(st)) return st;
        metaLcns.insert(containerVisited.begin(), containerVisited.end());

        std::map<uint64_t, uint32_t> loadedRefCounts;
        for (const auto& ent : containerLeafEntries) {
            if (ent.key.size() != 8 || ent.val.size() != sizeof(RefsDiskRefCountEntry)) {
                return Status::CorruptVolume;
            }
            RefsDiskRefCountEntry re{};
            std::memcpy(&re, ent.val.data(), sizeof(re));
            if (re.refCount > 0) {
                loadedRefCounts[re.lcn] = re.refCount;
            }
        }

        // 5. Read & verify Integrity Stream Checksum B+Tree
        std::vector<BTreeEntry> csumLeafEntries;
        std::unordered_set<uint64_t> csumVisited;
        st = readBPlusTreeNode(dev, ck.checksumTreeRootLcn, ck.checksumTreeLevels, REFS_TABLE_CHECKSUM,
                               secPerClus, pageSize, sb.header.volumeGuid, totalClusters,
                               csumLeafEntries, csumVisited, nullptr, nullptr);
        if (!IsSuccess(st)) return st;
        metaLcns.insert(csumVisited.begin(), csumVisited.end());

        std::map<uint64_t, RefsDiskClusterChecksum> loadedChecksums;
        for (const auto& ent : csumLeafEntries) {
            if (ent.key.size() != 8 || ent.val.size() != sizeof(RefsDiskClusterChecksum)) {
                return Status::CorruptVolume;
            }
            RefsDiskClusterChecksum cs{};
            std::memcpy(&cs, ent.val.data(), sizeof(cs));
            loadedChecksums[cs.lcn] = cs;
        }

        // Commit hydrated state
        bytesPerSector_ = vbr.bytesPerSector;
        sectorsPerCluster_ = vbr.sectorsPerCluster;
        totalSectors_ = vbr.totalSectors;
        clusterSize_ = sb.clusterSize;
        metadataPageSize_ = sb.metadataPageSize;
        totalClusters_ = sb.totalClusters;
        volumeSerialNumber_ = vbr.volumeSerialNumber;
        volumeFlags_ = static_cast<uint16_t>(ck.volumeFlags);
        std::memcpy(volumeGuid_.data(), sb.header.volumeGuid, sizeof(volumeGuid_));
        seqNo_ = ck.seqNo;
        virtualClock_ = ck.virtualClock;
        uint64_t maxObjId = std::max<uint64_t>(0x600, ck.nextObjectId);
        if (!loadedObjects.empty()) {
            const uint64_t highest = loadedObjects.rbegin()->first;
            if (highest > maxObjId) maxObjId = highest;
        }
        nextObjectId_ = maxObjId;
        volumeLabel_ = (ck.volumeLabelLen > 0)
            ? decodeLabelFromU16(ck.volumeLabel, ck.volumeLabelLen)
            : decodeLabelFromU16(sb.volumeLabel, sb.volumeLabelLen);
        activeCheckpoint_ = ck;
        allocatedBitmap_ = std::move(loadedBitmap);
        freeClusters_ = countFreeBits(allocatedBitmap_, totalClusters_);
        objects_ = std::move(loadedObjects);
        dirEntries_ = std::move(loadedDirEntries);
        clusterRefCounts_ = std::move(loadedRefCounts);
        clusterChecksums_ = std::move(loadedChecksums);
        activeMetadataLcns_.assign(metaLcns.begin(), metaLcns.end());
        return Status::Success;
    }

    // ------------------------------------------------------------------------
    // Internal CoW Write Helper (Caller Holds mutex_)
    // ------------------------------------------------------------------------

    Status writeExistingObjectLocked(IBlockDevice& dev, uint64_t objId, uint64_t offset, std::span<const uint8_t> buffer) {
        auto it = objects_.find(objId);
        if (it == objects_.end()) return Status::NoSuchFile;
        if (it->second.isDirectory) return Status::FileIsADirectory;
        if (offset > UINT64_MAX - buffer.size()) return Status::InvalidParameter;
        const uint64_t endPos = offset + buffer.size();
        if (endPos > REFS_MAX_FILE_SIZE_BYTES) return Status::InvalidParameter;

        const uint64_t oldSize = it->second.fileSize;
        const uint64_t newSize = std::max(oldSize, endPos);
        const uint64_t oldClusterCount = (oldSize == 0) ? 0 : (((oldSize - 1) / clusterSize_) + 1);
        const uint64_t newClusterCount = (newSize == 0) ? 0 : (((newSize - 1) / clusterSize_) + 1);

        std::vector<uint64_t> vcnsToWrite;
        if (!buffer.empty()) {
            const uint64_t firstWriteVcn = offset / clusterSize_;
            const uint64_t lastWriteVcn = (endPos - 1) / clusterSize_;
            for (uint64_t v = oldClusterCount; v < firstWriteVcn; ++v) vcnsToWrite.push_back(v);
            for (uint64_t v = firstWriteVcn; v <= lastWriteVcn; ++v) vcnsToWrite.push_back(v);
        } else if (newClusterCount > oldClusterCount) {
            for (uint64_t v = oldClusterCount; v < newClusterCount; ++v) vcnsToWrite.push_back(v);
        }

        if (!hasDataHeadroomLocked(vcnsToWrite.size())) return Status::DiskFull;

        std::unordered_set<uint64_t> reservedDuringTx = buildProtectedSetLocked();
        struct StagedCluster { uint64_t vcn; uint64_t newLcn; uint64_t oldLcn; uint64_t crc64; };
        std::vector<StagedCluster> staged;
        std::vector<uint8_t> clusterBuf(clusterSize_);

        for (uint64_t vcn : vcnsToWrite) {
            const uint64_t clusterStart = vcn * clusterSize_;
            const uint64_t clusterEnd = clusterStart + clusterSize_;
            uint64_t oldLcn = 0;
            auto extIt = it->second.vcnToLcn.find(vcn);
            if (extIt != it->second.vcnToLcn.end()) oldLcn = extIt->second;

            const bool fullOverwrite = !buffer.empty() && (offset <= clusterStart) && (endPos >= clusterEnd);
            if (!fullOverwrite && oldLcn != 0) {
                Status rSt = readClusterLocked(dev, oldLcn, clusterBuf);
                if (!IsSuccess(rSt)) return rSt;
                if (it->second.integrityStream) {
                    auto csIt = clusterChecksums_.find(oldLcn);
                    if (csIt == clusterChecksums_.end() ||
                        RefsChecksum::compute64(clusterBuf.data(), clusterBuf.size()) != csIt->second.crc64) {
                        return Status::DataChecksumError;
                    }
                }
            } else {
                std::memset(clusterBuf.data(), 0, clusterBuf.size());
            }

            if (!buffer.empty() && endPos > clusterStart && offset < clusterEnd) {
                const uint64_t copyStart = std::max(offset, clusterStart);
                const uint64_t copyEnd = std::min(endPos, clusterEnd);
                std::memcpy(clusterBuf.data() + static_cast<size_t>(copyStart - clusterStart),
                            buffer.data() + static_cast<size_t>(copyStart - offset),
                            static_cast<size_t>(copyEnd - copyStart));
            }

            uint64_t newLcn = 0;
            if (!findFreeClusterLocked(allocatedBitmap_, reservedDuringTx, newLcn)) return Status::DiskFull;
            Status wSt = writeClusterLocked(dev, newLcn, clusterBuf);
            if (!IsSuccess(wSt)) return wSt;
            reservedDuringTx.insert(newLcn);
            staged.push_back(StagedCluster{vcn, newLcn, oldLcn, RefsChecksum::compute64(clusterBuf.data(), clusterBuf.size())});
        }

        const auto savedState = snapshotMetadataLocked();
        const uint64_t now = currentFileTime();
        std::vector<uint64_t> freedOldDataLcns;

        ObjectEntry& obj = objects_[objId];
        for (const auto& sc : staged) {
            if (sc.oldLcn != 0 && releaseDataClusterRefLocked(sc.oldLcn)) {
                freedOldDataLcns.push_back(sc.oldLcn);
            }
            obj.vcnToLcn[sc.vcn] = sc.newLcn;
            clusterRefCounts_[sc.newLcn] = 1;
            clusterChecksums_[sc.newLcn] = RefsDiskClusterChecksum{
                sc.newLcn, sc.crc64, clusterSize_, obj.integrityStream ? REFS_EXTENT_FLAG_INTEGRITY : 0u
            };
        }

        obj.fileSize = newSize;
        obj.allocatedSize = alignUpCluster(newSize, clusterSize_);
        obj.lastWriteTime = now;
        obj.changeTime = now;
        obj.wholeFileChecksum = computeObjectLogicalChecksumLocked(obj);

        Status cSt = commitTransactionLocked(dev, freedOldDataLcns);
        if (!IsSuccess(cSt)) {
            restoreMetadataLocked(savedState);
            return cSt;
        }
        return Status::Success;
    }

    // ------------------------------------------------------------------------
    // Scrub & Self-Healing Repair Engine
    // ------------------------------------------------------------------------

    static bool inspectBootSuperCheckpoints(IBlockDevice& dev,
                                            RefsScrubReport& rep,
                                            RefsBootSector* outVbr,
                                            RefsSuperblock* outSb,
                                            RefsCheckpoint* outCk) {
        RefsBootSector vbr{};
        Status vbrSt = loadAndValidateVbr(dev, vbr, rep.primaryVbrValid, rep.backupVbrValid);
        rep.metadataPagesScanned += 2;
        if (!rep.primaryVbrValid) rep.metadataErrors += 1;
        if (!rep.backupVbrValid) rep.metadataErrors += 1;
        if (!IsSuccess(vbrSt)) {
            return false;
        }
        if (outVbr) *outVbr = vbr;

        const uint32_t secPerClus = vbr.sectorsPerCluster;
        const uint64_t clusBytes = static_cast<uint64_t>(vbr.bytesPerSector) * secPerClus;
        const uint64_t totalClusters = vbr.totalSectors / secPerClus;
        if (vbr.bytesPerSector != dev.getBlockSize() ||
            vbr.totalSectors > dev.getTotalBlocks() ||
            totalClusters < REFS_MIN_CLUSTERS) {
            rep.metadataErrors += 1;
            return false;
        }
        const uint32_t pageSize = computeMetadataPageSize(static_cast<uint32_t>(clusBytes));

        RefsSuperblock sb0{}, sb1{}, sb2{};
        rep.metadataPagesScanned += 3;
        rep.primarySuperblockValid = readVerifySuperblock(dev, REFS_PRIMARY_SUPERBLOCK_LCN, secPerClus, pageSize,
                                                          totalClusters, static_cast<uint32_t>(clusBytes), sb0);
        rep.backupSuperblock1Valid = readVerifySuperblock(dev, totalClusters - 3, secPerClus, pageSize,
                                                          totalClusters, static_cast<uint32_t>(clusBytes), sb1);
        rep.backupSuperblock2Valid = readVerifySuperblock(dev, totalClusters - 2, secPerClus, pageSize,
                                                          totalClusters, static_cast<uint32_t>(clusBytes), sb2);
        if (!rep.primarySuperblockValid) rep.metadataErrors += 1;
        if (!rep.backupSuperblock1Valid) rep.metadataErrors += 1;
        if (!rep.backupSuperblock2Valid) rep.metadataErrors += 1;

        const RefsSuperblock* bestSb = nullptr;
        if (rep.primarySuperblockValid) bestSb = &sb0;
        else if (rep.backupSuperblock1Valid) bestSb = &sb1;
        else if (rep.backupSuperblock2Valid) bestSb = &sb2;

        if (!bestSb) return false;
        if (outSb) *outSb = *bestSb;

        RefsCheckpoint ckA{}, ckB{};
        rep.metadataPagesScanned += 2;
        rep.primaryCheckpointValid = readVerifyCheckpoint(dev, bestSb->primaryCheckpointLcn, secPerClus,
                                                          bestSb->metadataPageSize, bestSb->header.volumeGuid,
                                                          totalClusters, ckA);
        rep.secondaryCheckpointValid = readVerifyCheckpoint(dev, bestSb->secondaryCheckpointLcn, secPerClus,
                                                            bestSb->metadataPageSize, bestSb->header.volumeGuid,
                                                            totalClusters, ckB);
        if (!rep.primaryCheckpointValid) rep.metadataErrors += 1;
        if (!rep.secondaryCheckpointValid) rep.metadataErrors += 1;

        const RefsCheckpoint* bestCk = nullptr;
        if (rep.primaryCheckpointValid && rep.secondaryCheckpointValid) {
            bestCk = (ckA.seqNo >= ckB.seqNo) ? &ckA : &ckB;
        } else if (rep.primaryCheckpointValid) {
            bestCk = &ckA;
        } else if (rep.secondaryCheckpointValid) {
            bestCk = &ckB;
        }

        if (!bestCk) return false;
        rep.activeCheckpointSeqNo = bestCk->seqNo;
        if (outCk) *outCk = *bestCk;
        return true;
    }

    static std::wstring reconstructPathFromMap(uint64_t objId,
                                               const std::map<uint64_t, std::pair<uint64_t, std::wstring>>& childToParentName) {
        if (objId == REFS_TABLE_ROOT_DIRECTORY) return L"\\";
        std::vector<std::wstring> parts;
        uint64_t cur = objId;
        for (int depth = 0; depth < 256 && cur != REFS_TABLE_ROOT_DIRECTORY; ++depth) {
            auto it = childToParentName.find(cur);
            if (it == childToParentName.end()) break;
            parts.push_back(it->second.second);
            cur = it->second.first;
        }
        std::wstring path;
        for (auto rIt = parts.rbegin(); rIt != parts.rend(); ++rIt) {
            path += L"\\";
            path += *rIt;
        }
        return path.empty() ? (L"\\#obj_" + std::to_wstring(objId)) : path;
    }

    static Status scrubDeviceLocked(IBlockDevice& dev, RefsScrubReport& rep) {
        RefsBootSector vbr{};
        RefsSuperblock sb{};
        RefsCheckpoint ck{};

        if (!inspectBootSuperCheckpoints(dev, rep, &vbr, &sb, &ck)) {
            rep.totalErrors = rep.metadataErrors + rep.dataErrors;
            return Status::DataChecksumError;
        }

        const uint32_t secPerClus = vbr.sectorsPerCluster;
        const uint32_t pageSize = sb.metadataPageSize;
        const uint32_t clusterSize = sb.clusterSize;
        const uint64_t totalClusters = sb.totalClusters;

        // 1. Scrub Allocator Bitmap pages ("ALOC") directly on disk
        {
            uint64_t curLcn = ck.allocatorBitmapRootLcn;
            std::unordered_set<uint64_t> seen;
            uint32_t scanned = 0;
            while (curLcn != 0 && scanned < ck.allocatorPageCount) {
                rep.metadataPagesScanned += 1;
                if (curLcn < REFS_FIRST_ALLOCATABLE_LCN || curLcn >= totalClusters - 4 || !seen.insert(curLcn).second) {
                    rep.metadataErrors += 1;
                    break;
                }
                std::vector<uint8_t> buf;
                RefsPageHeader ph{};
                if (!IsSuccess(readRawPage(dev, curLcn, secPerClus, pageSize, buf)) ||
                    !verifyPageHeader(buf, REFS_ALLOC_SIG, curLcn, REFS_TABLE_ALLOCATOR, sb.header.volumeGuid, ph)) {
                    rep.metadataErrors += 1;
                    break;
                }
                RefsAllocPageHeader ah{};
                std::memcpy(&ah, buf.data(), sizeof(ah));
                curLcn = ah.nextPageLcn;
                ++scanned;
            }
            if (scanned != ck.allocatorPageCount) {
                rep.metadataErrors += 1;
            }
        }

        // 2. Scrub ALL 4 B+Trees (Object, RootDir, Container, Checksum) directly on disk
        std::vector<BTreeEntry> objEntries, dirEntries, containerEntries, csumEntries;
        {
            std::unordered_set<uint64_t> vis;
            (void)readBPlusTreeNode(dev, ck.objectTableRootLcn, ck.objectTableLevels, REFS_TABLE_OBJECT_ID,
                                    secPerClus, pageSize, sb.header.volumeGuid, totalClusters,
                                    objEntries, vis, &rep.metadataPagesScanned, &rep.metadataErrors);
        }
        {
            std::unordered_set<uint64_t> vis;
            (void)readBPlusTreeNode(dev, ck.rootDirTreeRootLcn, ck.rootDirTreeLevels, REFS_TABLE_ROOT_DIRECTORY,
                                    secPerClus, pageSize, sb.header.volumeGuid, totalClusters,
                                    dirEntries, vis, &rep.metadataPagesScanned, &rep.metadataErrors);
        }
        {
            std::unordered_set<uint64_t> vis;
            (void)readBPlusTreeNode(dev, ck.containerTableRootLcn, ck.containerTableLevels, REFS_TABLE_CONTAINER,
                                    secPerClus, pageSize, sb.header.volumeGuid, totalClusters,
                                    containerEntries, vis, &rep.metadataPagesScanned, &rep.metadataErrors);
        }
        {
            std::unordered_set<uint64_t> vis;
            (void)readBPlusTreeNode(dev, ck.checksumTreeRootLcn, ck.checksumTreeLevels, REFS_TABLE_CHECKSUM,
                                    secPerClus, pageSize, sb.header.volumeGuid, totalClusters,
                                    csumEntries, vis, &rep.metadataPagesScanned, &rep.metadataErrors);
        }

        // Reconstruct child->(parent, name) & checksum maps from disk for data cluster scrubbing
        std::map<uint64_t, std::pair<uint64_t, std::wstring>> childToParentName;
        for (const auto& ent : dirEntries) {
            if (ent.key.size() >= 10 && ent.val.size() == sizeof(RefsDiskDirEntry)) {
                const uint64_t parentId = readBe64(ent.key.data());
                const uint16_t nameLen = static_cast<uint16_t>(
                    (static_cast<uint16_t>(ent.key[8]) << 8) | static_cast<uint16_t>(ent.key[9])
                );
                if (ent.key.size() == 10 + static_cast<size_t>(nameLen) * 2) {
                    RefsDiskDirEntry de{};
                    std::memcpy(&de, ent.val.data(), sizeof(de));
                    childToParentName[de.childObjectId] = {parentId, decodeUtf16Le(ent.key.data() + 10, nameLen)};
                }
            }
        }

        std::unordered_map<uint64_t, RefsDiskClusterChecksum> diskChecksums;
        for (const auto& ent : csumEntries) {
            if (ent.key.size() == 8 && ent.val.size() == sizeof(RefsDiskClusterChecksum)) {
                RefsDiskClusterChecksum cs{};
                std::memcpy(&cs, ent.val.data(), sizeof(cs));
                diskChecksums[cs.lcn] = cs;
            }
        }

        // 3. Scrub EVERY live file's physical data clusters directly from IBlockDevice!
        std::map<uint64_t, std::vector<RefsDiskExtentRun>> fileExtents;
        for (const auto& ent : objEntries) {
            if (ent.key.size() == 17 && ent.key[8] == REFS_OBJ_REC_EXTENT &&
                ent.val.size() == sizeof(RefsDiskExtentRun)) {
                const uint64_t oid = readBe64(ent.key.data());
                RefsDiskExtentRun run{};
                std::memcpy(&run, ent.val.data(), sizeof(run));
                fileExtents[oid].push_back(run);
            }
        }

        std::vector<uint8_t> clusterBuf(clusterSize);
        std::unordered_map<uint64_t, bool> clusterCheckedOk;
        std::set<std::wstring> corruptFileSet;

        for (const auto& [oid, runs] : fileExtents) {
            bool fileHasCorruption = false;
            for (const auto& run : runs) {
                if (run.lcn < REFS_FIRST_ALLOCATABLE_LCN ||
                    run.clusterCount == 0 ||
                    run.lcn > totalClusters - 4 ||
                    run.clusterCount > (totalClusters - 4) - run.lcn) {
                    rep.metadataErrors += 1;
                    fileHasCorruption = true;
                    continue;
                }
                for (uint64_t k = 0; k < run.clusterCount; ++k) {
                    const uint64_t lcn = run.lcn + k;
                    auto cacheIt = clusterCheckedOk.find(lcn);
                    if (cacheIt != clusterCheckedOk.end()) {
                        if (!cacheIt->second) fileHasCorruption = true;
                        continue;
                    }

                    rep.dataClustersScanned += 1;
                    bool ok = false;
                    auto csIt = diskChecksums.find(lcn);
                    if (csIt != diskChecksums.end() &&
                        IsSuccess(readRawPage(dev, lcn, secPerClus, clusterSize, clusterBuf))) {
                        const uint64_t actualCsum = RefsChecksum::compute64(clusterBuf.data(), clusterBuf.size());
                        ok = (actualCsum == csIt->second.crc64);
                    }
                    clusterCheckedOk[lcn] = ok;
                    if (!ok) {
                        rep.dataErrors += 1;
                        fileHasCorruption = true;
                    }
                }
            }
            if (fileHasCorruption) {
                corruptFileSet.insert(reconstructPathFromMap(oid, childToParentName));
            }
        }

        rep.corruptedFiles.assign(corruptFileSet.begin(), corruptFileSet.end());
        rep.totalErrors = rep.metadataErrors + rep.dataErrors;
        return (rep.totalErrors == 0) ? Status::Success : Status::DataChecksumError;
    }

    static Status repairDeviceLocked(IBlockDevice& dev, RefsScrubReport& report) {
        RefsScrubReport pre{};
        RefsBootSector goodVbr{};
        RefsSuperblock goodSb{};
        RefsCheckpoint goodCk{};

        if (!inspectBootSuperCheckpoints(dev, pre, &goodVbr, &goodSb, &goodCk)) {
            report = pre;
            report.totalErrors = report.metadataErrors + report.dataErrors;
            return Status::DataChecksumError;
        }

        uint64_t fixedCount = 0;
        const uint32_t secPerClus = goodVbr.sectorsPerCluster;
        const uint32_t pageSize = goodSb.metadataPageSize;
        const uint64_t totalClusters = goodSb.totalClusters;

        // 1. Repair damaged Primary or Backup VBR from healthy mirror
        if (!pre.primaryVbrValid || !pre.backupVbrValid) {
            std::vector<uint8_t> secBuf(goodVbr.bytesPerSector, 0);
            std::memcpy(secBuf.data(), &goodVbr, sizeof(goodVbr));
            if (!pre.primaryVbrValid && IsSuccess(dev.writeBlock(0, secBuf))) {
                ++fixedCount;
            }
            if (!pre.backupVbrValid && IsSuccess(dev.writeBlock(goodVbr.backupVbrLba, secBuf))) {
                ++fixedCount;
            }
        }

        // 2. Repair any damaged Primary / Backup Superblocks from healthy mirror
        std::array<uint32_t, 4> guidArr{};
        std::memcpy(guidArr.data(), goodSb.header.volumeGuid, sizeof(guidArr));
        const std::array<std::pair<uint64_t, bool>, 3> sbTargets = {{
            {REFS_PRIMARY_SUPERBLOCK_LCN, pre.primarySuperblockValid},
            {totalClusters - 3,           pre.backupSuperblock1Valid},
            {totalClusters - 2,           pre.backupSuperblock2Valid}
        }};
        for (const auto& [lcn, valid] : sbTargets) {
            if (!valid) {
                std::vector<uint8_t> pageBuf(pageSize, 0);
                std::memcpy(pageBuf.data(), &goodSb, sizeof(goodSb));
                stampPageHeader(pageBuf, REFS_SUPERBLOCK_SIG, lcn, REFS_TABLE_SCHEMA,
                                goodCk.seqNo, goodCk.virtualClock, guidArr);
                if (IsSuccess(writeRawPage(dev, lcn, secPerClus, pageBuf))) {
                    ++fixedCount;
                }
            }
        }

        // 3. Repair damaged Primary or Secondary Checkpoint from healthy highest-seqNo Checkpoint
        const std::array<std::pair<uint64_t, bool>, 2> ckTargets = {{
            {goodSb.primaryCheckpointLcn,   pre.primaryCheckpointValid},
            {goodSb.secondaryCheckpointLcn, pre.secondaryCheckpointValid}
        }};
        for (const auto& [lcn, valid] : ckTargets) {
            if (!valid) {
                std::vector<uint8_t> pageBuf(pageSize, 0);
                std::memcpy(pageBuf.data(), &goodCk, sizeof(goodCk));
                stampPageHeader(pageBuf, REFS_CHECKPOINT_SIG, lcn, REFS_TABLE_SCHEMA,
                                goodCk.seqNo, goodCk.virtualClock, guidArr);
                if (IsSuccess(writeRawPage(dev, lcn, secPerClus, pageBuf))) {
                    ++fixedCount;
                }
            }
        }

        dev.flush();

        // Re-scrub after repair to return exact post-repair status
        report = RefsScrubReport{};
        Status postSt = scrubDeviceLocked(dev, report);
        report.repairedBlocks = fixedCount;
        return postSt;
    }

    // ------------------------------------------------------------------------
    // Member State (Metadata Index Hydrated Strictly From Disk — Zero RAM Data)
    // ------------------------------------------------------------------------

    mutable std::mutex mutex_;
    bool mounted_{false};
    std::shared_ptr<IBlockDevice> device_;
    IBlockDevice* rawDevice_{nullptr};

    uint32_t bytesPerSector_{4096};
    uint32_t sectorsPerCluster_{16};
    uint64_t totalSectors_{0};
    uint32_t clusterSize_{REFS_DEFAULT_CLUSTER_SIZE};
    uint32_t metadataPageSize_{REFS_PAGE_SIZE_64K};
    uint64_t totalClusters_{0};
    uint64_t freeClusters_{0};
    uint64_t volumeSerialNumber_{0x8E21F4A0B9C371D5ULL};
    uint16_t volumeFlags_{0};
    std::wstring volumeLabel_{L"Resilient Volume"};
    std::array<uint32_t, 4> volumeGuid_{0x54495441u, 0x4E524546u, 0x535F5356u, 0x00261001u};

    uint64_t seqNo_{0};
    uint64_t virtualClock_{0};
    uint64_t nextObjectId_{0x600};
    RefsCheckpoint activeCheckpoint_{};

    std::map<uint64_t, ObjectEntry> objects_;
    std::map<std::pair<uint64_t, std::wstring>, uint64_t> dirEntries_;
    std::map<uint64_t, uint32_t> clusterRefCounts_;
    std::map<uint64_t, RefsDiskClusterChecksum> clusterChecksums_;
    std::vector<uint8_t> allocatedBitmap_;
    std::vector<uint64_t> activeMetadataLcns_;
};

} // namespace titanrefs
