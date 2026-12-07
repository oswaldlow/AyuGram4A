#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace tg3ds::app::upload {

constexpr std::int64_t kSmallFileLimit = 10LL * 1024LL * 1024LL;
constexpr std::int64_t kMaximumFileSize = 64LL * 1024LL * 1024LL;
constexpr std::int32_t kPartSize = 128 * 1024;
constexpr std::size_t kMaximumSources = 96;

struct SourceFile {
    std::string path;
    std::string name;
    std::string mime_type;
    std::int64_t size = 0;
    std::int64_t modified = 0;
    bool photo = false;
};

enum class StageStep {
    InProgress,
    Complete,
    Failed,
};

// Incremental private-copy builder for the durable outbox. A controller calls
// step() with a bounded byte budget from its frame pump, so copying a large
// camera file and calculating InputFile's MD5 never freezes the UI. The
// destination only appears after a complete flush and atomic rename.
class StagingJob {
public:
    StagingJob();
    ~StagingJob();
    StagingJob(const StagingJob&) = delete;
    StagingJob& operator=(const StagingJob&) = delete;

    bool begin(const std::string& source, const std::string& destination,
               std::int64_t expected_size, bool calculate_md5,
               std::string& error);
    StageStep step(std::size_t byte_budget, std::string& error);
    void cancel();

    bool active() const;
    std::int64_t copied_bytes() const;
    std::int64_t total_bytes() const;
    const std::string& md5_digest() const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

// Incremental integrity pass over the private staged object. Upload resume
// and final message creation both use this so a same-size SD mutation cannot
// mix bytes from different versions, while the frame loop stays responsive.
class ChecksumJob {
public:
    ChecksumJob();
    ~ChecksumJob();
    ChecksumJob(const ChecksumJob&) = delete;
    ChecksumJob& operator=(const ChecksumJob&) = delete;

    bool begin(const std::string& path, std::int64_t expected_size,
               std::string& error);
    StageStep step(std::size_t byte_budget, std::string& error);
    void cancel();

    bool active() const;
    std::int64_t processed_bytes() const;
    std::int64_t total_bytes() const;
    const std::string& md5_digest() const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

// Reads metadata and a short signature. A source must be a non-empty regular
// file whose complete upload fits the product's bounded 3DS queue.
bool inspect(const std::string& path, SourceFile& result, std::string& error);

// Camera folders contain one level of numbered Nintendo subdirectories. The
// scanner therefore descends at most two levels, stays bounded, and sorts
// newest first. Unsupported/oversized entries are simply omitted.
std::vector<SourceFile> scan(const std::vector<std::string>& roots,
                             std::size_t maximum = kMaximumSources);

// Copies through destination.part and renames only after a complete flush.
// The destination is owned by the outbox from this point onward.
bool stage(const std::string& source, const std::string& destination,
           std::string& error);

// Reads exactly the requested upload window, except for the final short part.
bool read_part(const std::string& path, std::int64_t offset,
               std::size_t maximum, std::vector<std::uint8_t>& bytes,
               std::string& error);

// Lowercase MD5 of the complete staged object. Telegram requires it for
// InputFile; InputFileBig omits it on the wire but retains it locally so a
// same-size SD mutation cannot resume as the original upload.
bool md5_hex(const std::string& path, std::string& digest,
             std::string& error);

std::int32_t part_count(std::int64_t size);

}  // namespace tg3ds::app::upload
