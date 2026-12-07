#include "tg3ds/app/upload.hpp"

#include <algorithm>
#include <array>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <dirent.h>
#include <fstream>
#include <memory>
#include <new>
#include <sys/stat.h>
#include <utility>

#if defined(__3DS__) || defined(TG3DS_CRYPTO_MBEDTLS)
#include <mbedtls/md5.h>
#else
#include <CommonCrypto/CommonDigest.h>

#endif

// Horizon's filesystem does not implement POSIX rename-over-existing: renaming
// onto a path that already exists fails with "already exists" rather than
// replacing it. Every atomic save in this tree is written to a temporary file
// and renamed into place, so all of them fail on this console until the
// destination is unlinked first.
//
// The cost is the atomicity the two-step write existed to provide: a crash in
// the gap between the unlink and the rename leaves neither file. That window is
// narrow and unavoidable here, and losing a cache or runtime-state file is
// recoverable — the client rebuilds it. The 3DS path is untouched.
namespace {
int tg3ds_replace_file(const char* from, const char* to) {
    if (std::rename(from, to) == 0) return 0;
#ifdef __SWITCH__
    std::remove(to);
    return std::rename(from, to);
#else
    return -1;
#endif
}
}  // namespace

namespace tg3ds::app::upload {
namespace {

constexpr std::size_t kIoBufferSize = 32U * 1024U;

std::string file_name_from_path(const std::string& path) {
    const std::size_t slash = path.find_last_of("/\\");
    std::string name = slash == std::string::npos ? path : path.substr(slash + 1);
    if (name.empty() || name == "." || name == "..") return "attachment.bin";
    if (name.size() > 240) name.resize(240);
    return name;
}

std::string lowercase_extension(const std::string& name) {
    const std::size_t dot = name.find_last_of('.');
    if (dot == std::string::npos) return {};
    std::string extension = name.substr(dot);
    std::transform(extension.begin(), extension.end(), extension.begin(),
                   [](unsigned char value) {
                       return static_cast<char>(
                           value >= 'A' && value <= 'Z' ? value + ('a' - 'A')
                                                        : value);
                   });
    return extension;
}

std::string mime_for(const std::string& name, bool jpeg, bool png) {
    if (jpeg) return "image/jpeg";
    if (png) return "image/png";
    const std::string extension = lowercase_extension(name);
    if (extension == ".gif") return "image/gif";
    if (extension == ".webp") return "image/webp";
    if (extension == ".pdf") return "application/pdf";
    if (extension == ".txt") return "text/plain";
    if (extension == ".json") return "application/json";
    if (extension == ".zip") return "application/zip";
    if (extension == ".mp3") return "audio/mpeg";
    if (extension == ".ogg" || extension == ".opus") return "audio/ogg";
    if (extension == ".mp4") return "video/mp4";
    return "application/octet-stream";
}

bool inspect_impl(const std::string& path, SourceFile& result,
                  std::string& error) {
    result = {};
    struct stat metadata {};
    if (path.empty() || stat(path.c_str(), &metadata) != 0 ||
        !S_ISREG(metadata.st_mode)) {
        error = "Attachment is no longer available";
        return false;
    }
    if (metadata.st_size <= 0 || metadata.st_size > kMaximumFileSize) {
        error = metadata.st_size > kMaximumFileSize
                    ? "Files larger than 64 MB are not supported on this console"
                    : "The selected file is empty";
        return false;
    }
    std::ifstream input(path, std::ios::binary);
    std::array<std::uint8_t, 8> signature{};
    input.read(reinterpret_cast<char*>(signature.data()),
               static_cast<std::streamsize>(signature.size()));
    const std::streamsize read = input.gcount();
    if (read < 3) {
        error = "The selected file could not be read";
        return false;
    }
    const bool jpeg = signature[0] == 0xffU && signature[1] == 0xd8U &&
                      signature[2] == 0xffU;
    const bool png = read >= 8 && signature[0] == 0x89U &&
                     signature[1] == 0x50U && signature[2] == 0x4eU &&
                     signature[3] == 0x47U && signature[4] == 0x0dU &&
                     signature[5] == 0x0aU && signature[6] == 0x1aU &&
                     signature[7] == 0x0aU;
    result.path = path;
    result.name = file_name_from_path(path);
    result.size = static_cast<std::int64_t>(metadata.st_size);
    result.modified = static_cast<std::int64_t>(metadata.st_mtime);
    result.photo = jpeg || png;
    result.mime_type = mime_for(result.name, jpeg, png);
    error.clear();
    return true;
}

void scan_directory(const std::string& path, int depth,
                    std::vector<SourceFile>& output,
                    std::size_t maximum) {
    if (depth < 0 || output.size() >= maximum) return;
    DIR* directory = opendir(path.c_str());
    if (directory == nullptr) return;
    while (dirent* entry = readdir(directory)) {
        if (output.size() >= maximum) break;
        const std::string name = entry->d_name;
        if (name.empty() || name == "." || name == ".." || name[0] == '.') {
            continue;
        }
        const std::string child = path + (path.back() == '/' ? "" : "/") + name;
        struct stat metadata {};
        if (stat(child.c_str(), &metadata) != 0) continue;
        if (S_ISDIR(metadata.st_mode)) {
            scan_directory(child, depth - 1, output, maximum);
            continue;
        }
        SourceFile source;
        std::string ignored;
        if (inspect_impl(child, source, ignored)) {
            output.push_back(std::move(source));
        }
    }
    closedir(directory);
}

char hex_digit(std::uint8_t value) {
    return static_cast<char>(value < 10 ? '0' + value : 'a' + value - 10);
}

}  // namespace

struct StagingJob::Impl {
    std::string source;
    std::string destination;
    std::string temporary;
    std::ifstream input;
    std::ofstream output;
    std::unique_ptr<unsigned char[]> buffer;
    std::int64_t copied = 0;
    std::int64_t total = 0;
    bool calculate_md5 = false;
    bool md5_initialized = false;
    bool running = false;
    bool complete = false;
    std::string digest;
#if defined(__3DS__) || defined(TG3DS_CRYPTO_MBEDTLS)
    mbedtls_md5_context md5_context{};
#else
    CC_MD5_CTX md5_context{};
#endif
};

StagingJob::StagingJob() = default;

StagingJob::~StagingJob() { cancel(); }

bool StagingJob::begin(const std::string& source,
                       const std::string& destination,
                       std::int64_t expected_size, bool calculate_md5,
                       std::string& error) {
    cancel();
    error.clear();
    if (source.empty() || destination.empty() || source == destination ||
        expected_size <= 0 || expected_size > kMaximumFileSize) {
        error = "Attachment preparation request is invalid";
        return false;
    }
    SourceFile metadata;
    if (!inspect_impl(source, metadata, error)) return false;
    if (metadata.size != expected_size) {
        error = "The selected attachment changed before it was queued";
        return false;
    }

    impl_.reset(new (std::nothrow) Impl());
    if (!impl_) {
        error = "Not enough memory to prepare the attachment";
        return false;
    }
    impl_->source = source;
    impl_->destination = destination;
    impl_->temporary = destination + ".part";
    impl_->total = expected_size;
    impl_->calculate_md5 = calculate_md5;
    (void)std::remove(impl_->temporary.c_str());
    // A previous process can have completed the rename before persisting the
    // outbox transition. The durable record still says "preparing", so the
    // source remains authoritative and a clean copy is safer than guessing.
    (void)std::remove(impl_->destination.c_str());
    impl_->input.open(source, std::ios::binary);
    impl_->output.open(impl_->temporary,
                       std::ios::binary | std::ios::trunc);
    if (!impl_->input || !impl_->output) {
        error = "Could not prepare the attachment on the SD card";
        cancel();
        return false;
    }
    impl_->buffer.reset(new (std::nothrow) unsigned char[kIoBufferSize]);
    if (!impl_->buffer) {
        error = "Not enough memory to prepare the attachment";
        cancel();
        return false;
    }
    if (calculate_md5) {
#if defined(__3DS__) || defined(TG3DS_CRYPTO_MBEDTLS)
        mbedtls_md5_init(&impl_->md5_context);
        impl_->md5_initialized =
            mbedtls_md5_starts_ret(&impl_->md5_context) == 0;
#else
        impl_->md5_initialized = CC_MD5_Init(&impl_->md5_context) != 0;
#endif
        if (!impl_->md5_initialized) {
            error = "Could not checksum the queued attachment";
            cancel();
            return false;
        }
    }
    impl_->running = true;
    return true;
}

StageStep StagingJob::step(std::size_t byte_budget, std::string& error) {
    error.clear();
    if (!impl_ || !impl_->running || byte_budget == 0) {
        error = "Attachment preparation is not running";
        return StageStep::Failed;
    }

    const auto fail = [this, &error](const char* detail) {
        error = detail;
        cancel();
        return StageStep::Failed;
    };
    std::size_t processed = 0;
    while (processed < byte_budget && impl_->copied < impl_->total) {
        const std::size_t count = static_cast<std::size_t>(
            std::min<std::int64_t>(
                static_cast<std::int64_t>(
                    std::min(kIoBufferSize, byte_budget - processed)),
                impl_->total - impl_->copied));
        impl_->input.read(reinterpret_cast<char*>(impl_->buffer.get()),
                          static_cast<std::streamsize>(count));
        if (impl_->input.gcount() != static_cast<std::streamsize>(count)) {
            return fail("The selected attachment changed while it was prepared");
        }
        impl_->output.write(
            reinterpret_cast<const char*>(impl_->buffer.get()),
            static_cast<std::streamsize>(count));
        if (!impl_->output) {
            return fail("Could not prepare the attachment on the SD card");
        }
        if (impl_->calculate_md5) {
#if defined(__3DS__) || defined(TG3DS_CRYPTO_MBEDTLS)
            if (mbedtls_md5_update_ret(&impl_->md5_context,
                                       impl_->buffer.get(), count) != 0) {
                return fail("Could not checksum the queued attachment");
            }
#else
            if (CC_MD5_Update(&impl_->md5_context, impl_->buffer.get(),
                              static_cast<CC_LONG>(count)) == 0) {
                return fail("Could not checksum the queued attachment");
            }
#endif
        }
        impl_->copied += static_cast<std::int64_t>(count);
        processed += count;
    }
    if (impl_->copied < impl_->total) return StageStep::InProgress;

    impl_->output.flush();
    if (!impl_->output) {
        return fail("Could not finish preparing the attachment");
    }
    impl_->input.close();
    impl_->output.close();

    std::array<std::uint8_t, 16> raw{};
    if (impl_->calculate_md5) {
        bool checksum_ok = false;
#if defined(__3DS__) || defined(TG3DS_CRYPTO_MBEDTLS)
        checksum_ok =
            mbedtls_md5_finish_ret(&impl_->md5_context, raw.data()) == 0;
        mbedtls_md5_free(&impl_->md5_context);
#else
        checksum_ok = CC_MD5_Final(raw.data(), &impl_->md5_context) != 0;
#endif
        impl_->md5_initialized = false;
        if (!checksum_ok) {
            return fail("Could not checksum the queued attachment");
        }
        impl_->digest.resize(raw.size() * 2);
        for (std::size_t index = 0; index < raw.size(); ++index) {
            impl_->digest[index * 2] =
                hex_digit(static_cast<std::uint8_t>(raw[index] >> 4));
            impl_->digest[index * 2 + 1] = hex_digit(
                static_cast<std::uint8_t>(raw[index] & 15));
        }
    }
    if (std::rename(impl_->temporary.c_str(),
                    impl_->destination.c_str()) != 0) {
        return fail("Could not finish preparing the attachment");
    }
    impl_->temporary.clear();
    impl_->running = false;
    impl_->complete = true;
    impl_->buffer.reset();
    return StageStep::Complete;
}

void StagingJob::cancel() {
    if (!impl_) return;
    if (impl_->input.is_open()) impl_->input.close();
    if (impl_->output.is_open()) impl_->output.close();
#if defined(__3DS__) || defined(TG3DS_CRYPTO_MBEDTLS)
    if (impl_->md5_initialized) {
        mbedtls_md5_free(&impl_->md5_context);
    }
#endif
    impl_->md5_initialized = false;
    if (!impl_->temporary.empty()) {
        (void)std::remove(impl_->temporary.c_str());
    }
    impl_->running = false;
}

bool StagingJob::active() const { return impl_ && impl_->running; }

std::int64_t StagingJob::copied_bytes() const {
    return impl_ ? impl_->copied : 0;
}

std::int64_t StagingJob::total_bytes() const {
    return impl_ ? impl_->total : 0;
}

const std::string& StagingJob::md5_digest() const {
    static const std::string empty;
    return impl_ ? impl_->digest : empty;
}

struct ChecksumJob::Impl {
    std::string path;
    std::FILE* input = nullptr;
    std::unique_ptr<unsigned char[]> buffer;
    std::int64_t processed = 0;
    std::int64_t total = 0;
    bool md5_initialized = false;
    bool running = false;
    std::string digest;
#if defined(__3DS__) || defined(TG3DS_CRYPTO_MBEDTLS)
    mbedtls_md5_context md5_context{};
#else
    CC_MD5_CTX md5_context{};
#endif
};

ChecksumJob::ChecksumJob() = default;

ChecksumJob::~ChecksumJob() { cancel(); }

bool ChecksumJob::begin(const std::string& path,
                        std::int64_t expected_size,
                        std::string& error) {
    cancel();
    error.clear();
    if (path.empty() || expected_size <= 0 ||
        expected_size > kMaximumFileSize) {
        error = "Attachment verification request is invalid";
        return false;
    }
    SourceFile metadata;
    if (!inspect_impl(path, metadata, error)) return false;
    if (metadata.size != expected_size) {
        error = "Queued attachment changed on the SD card";
        return false;
    }

    impl_.reset(new (std::nothrow) Impl());
    if (!impl_) {
        error = "Not enough memory to verify the queued attachment";
        return false;
    }
    impl_->path = path;
    impl_->total = expected_size;
    // Integrity checks deliberately avoid stream read-ahead. Otherwise a
    // small file can be cached in full on the first bounded step and a later
    // same-size overwrite or append remains invisible until after upload.
    impl_->input = std::fopen(path.c_str(), "rb");
    if (impl_->input) {
        (void)std::setvbuf(impl_->input, nullptr, _IONBF, 0);
    }
    impl_->buffer.reset(new (std::nothrow) unsigned char[kIoBufferSize]);
    if (!impl_->input || !impl_->buffer) {
        error = !impl_->buffer
                    ? "Not enough memory to verify the queued attachment"
                    : "Queued attachment could not be opened";
        cancel();
        return false;
    }
#if defined(__3DS__) || defined(TG3DS_CRYPTO_MBEDTLS)
    mbedtls_md5_init(&impl_->md5_context);
    impl_->md5_initialized =
        mbedtls_md5_starts_ret(&impl_->md5_context) == 0;
#else
    impl_->md5_initialized = CC_MD5_Init(&impl_->md5_context) != 0;
#endif
    if (!impl_->md5_initialized) {
        error = "Could not checksum the queued attachment";
        cancel();
        return false;
    }
    impl_->running = true;
    return true;
}

StageStep ChecksumJob::step(std::size_t byte_budget, std::string& error) {
    error.clear();
    if (!impl_ || !impl_->running || byte_budget == 0) {
        error = "Attachment verification is not running";
        return StageStep::Failed;
    }
    const auto fail = [this, &error](const char* detail) {
        error = detail;
        cancel();
        return StageStep::Failed;
    };

    std::size_t processed_now = 0;
    while (processed_now < byte_budget && impl_->processed < impl_->total) {
        const std::size_t count = static_cast<std::size_t>(
            std::min<std::int64_t>(
                static_cast<std::int64_t>(
                    std::min(kIoBufferSize, byte_budget - processed_now)),
                impl_->total - impl_->processed));
        const std::size_t read =
            std::fread(impl_->buffer.get(), 1, count, impl_->input);
        if (read != count) {
            return fail("Queued attachment changed while it was verified");
        }
#if defined(__3DS__) || defined(TG3DS_CRYPTO_MBEDTLS)
        if (mbedtls_md5_update_ret(&impl_->md5_context,
                                   impl_->buffer.get(), count) != 0) {
            return fail("Could not checksum the queued attachment");
        }
#else
        if (CC_MD5_Update(&impl_->md5_context, impl_->buffer.get(),
                          static_cast<CC_LONG>(count)) == 0) {
            return fail("Could not checksum the queued attachment");
        }
#endif
        impl_->processed += static_cast<std::int64_t>(count);
        processed_now += count;
    }
    if (impl_->processed < impl_->total) return StageStep::InProgress;

    // A file that grew after begin() is no longer the staged object we hashed.
    // Check the namespace entry too: a buffered EOF alone is not evidence
    // that the path still names an object of the expected size.
    struct stat metadata {};
    if (stat(impl_->path.c_str(), &metadata) != 0 ||
        !S_ISREG(metadata.st_mode) ||
        static_cast<std::int64_t>(metadata.st_size) != impl_->total) {
        return fail("Queued attachment changed while it was verified");
    }
    const int trailing = std::fgetc(impl_->input);
    if (trailing != EOF || std::ferror(impl_->input) != 0) {
        return fail("Queued attachment changed while it was verified");
    }
    std::fclose(impl_->input);
    impl_->input = nullptr;

    std::array<std::uint8_t, 16> raw{};
    bool checksum_ok = false;
#if defined(__3DS__) || defined(TG3DS_CRYPTO_MBEDTLS)
    checksum_ok =
        mbedtls_md5_finish_ret(&impl_->md5_context, raw.data()) == 0;
    mbedtls_md5_free(&impl_->md5_context);
#else
    checksum_ok = CC_MD5_Final(raw.data(), &impl_->md5_context) != 0;
#endif
    impl_->md5_initialized = false;
    if (!checksum_ok) {
        return fail("Could not checksum the queued attachment");
    }
    impl_->digest.resize(raw.size() * 2);
    for (std::size_t index = 0; index < raw.size(); ++index) {
        impl_->digest[index * 2] =
            hex_digit(static_cast<std::uint8_t>(raw[index] >> 4));
        impl_->digest[index * 2 + 1] =
            hex_digit(static_cast<std::uint8_t>(raw[index] & 15));
    }
    impl_->running = false;
    impl_->buffer.reset();
    return StageStep::Complete;
}

void ChecksumJob::cancel() {
    if (!impl_) return;
    if (impl_->input) {
        std::fclose(impl_->input);
        impl_->input = nullptr;
    }
#if defined(__3DS__) || defined(TG3DS_CRYPTO_MBEDTLS)
    if (impl_->md5_initialized) {
        mbedtls_md5_free(&impl_->md5_context);
    }
#endif
    impl_->md5_initialized = false;
    impl_->running = false;
}

bool ChecksumJob::active() const { return impl_ && impl_->running; }

std::int64_t ChecksumJob::processed_bytes() const {
    return impl_ ? impl_->processed : 0;
}

std::int64_t ChecksumJob::total_bytes() const {
    return impl_ ? impl_->total : 0;
}

const std::string& ChecksumJob::md5_digest() const {
    static const std::string empty;
    return impl_ ? impl_->digest : empty;
}

bool inspect(const std::string& path, SourceFile& result, std::string& error) {
    return inspect_impl(path, result, error);
}

std::vector<SourceFile> scan(const std::vector<std::string>& roots,
                             std::size_t maximum) {
    std::vector<SourceFile> result;
    maximum = std::min(maximum, kMaximumSources);
    if (maximum == 0) return result;
    const std::size_t gather_limit = 512;
    result.reserve(std::min(gather_limit, maximum * 4));
    for (const std::string& root : roots) {
        if (root.empty() || result.size() >= gather_limit) continue;
        scan_directory(root, 2, result, gather_limit);
    }
    std::sort(result.begin(), result.end(),
              [](const SourceFile& left, const SourceFile& right) {
                  if (left.modified != right.modified) {
                      return left.modified > right.modified;
                  }
                  if (left.name != right.name) return left.name < right.name;
                  return left.path < right.path;
              });
    result.erase(std::unique(result.begin(), result.end(),
                             [](const SourceFile& left,
                                const SourceFile& right) {
                                 return left.path == right.path;
                             }),
                 result.end());
    if (result.size() > maximum) result.resize(maximum);
    return result;
}

bool stage(const std::string& source, const std::string& destination,
           std::string& error) {
    error.clear();
    SourceFile metadata;
    if (destination.empty() || !inspect_impl(source, metadata, error)) {
        return false;
    }
    const std::string temporary = destination + ".part";
    (void)std::remove(temporary.c_str());
    std::ifstream input(source, std::ios::binary);
    std::ofstream output(temporary, std::ios::binary | std::ios::trunc);
    if (!input || !output) {
        error = "Could not prepare the attachment on the SD card";
        (void)std::remove(temporary.c_str());
        return false;
    }
    // A 32 KiB automatic array consumes almost the complete 3DS application
    // stack and used to crash here before the first upload RPC was sent.
    // Keep bulk I/O storage on the heap; the same rule applies to MD5 below.
    const std::unique_ptr<char[]> buffer(
        new (std::nothrow) char[kIoBufferSize]);
    if (!buffer) {
        error = "Not enough memory to prepare the attachment";
        (void)std::remove(temporary.c_str());
        return false;
    }
    std::int64_t written = 0;
    while (input) {
        input.read(buffer.get(), static_cast<std::streamsize>(kIoBufferSize));
        const std::streamsize count = input.gcount();
        if (count <= 0) break;
        output.write(buffer.get(), count);
        written += count;
        if (!output) break;
    }
    output.flush();
    const bool complete = input.eof() && output && written == metadata.size;
    input.close();
    output.close();
    if (!complete || tg3ds_replace_file(temporary.c_str(), destination.c_str()) != 0) {
        error = "Could not finish preparing the attachment";
        (void)std::remove(temporary.c_str());
        return false;
    }
    return true;
}

bool read_part(const std::string& path, std::int64_t offset,
               std::size_t maximum, std::vector<std::uint8_t>& bytes,
               std::string& error) {
    bytes.clear();
    error.clear();
    if (offset < 0 || maximum == 0 || maximum > 512U * 1024U) {
        error = "Upload part is invalid";
        return false;
    }
    std::ifstream input(path, std::ios::binary | std::ios::ate);
    if (!input) {
        error = "Queued attachment is missing from the SD card";
        return false;
    }
    const std::streamoff length = input.tellg();
    if (length <= 0 || offset >= length) {
        error = "Queued attachment has changed on the SD card";
        return false;
    }
    const std::size_t count = static_cast<std::size_t>(
        std::min<std::int64_t>(static_cast<std::int64_t>(maximum),
                               static_cast<std::int64_t>(length) - offset));
    bytes.resize(count);
    input.seekg(static_cast<std::streamoff>(offset), std::ios::beg);
    input.read(reinterpret_cast<char*>(bytes.data()),
               static_cast<std::streamsize>(bytes.size()));
    if (!input || input.gcount() != static_cast<std::streamsize>(bytes.size())) {
        bytes.clear();
        error = "Could not read the queued attachment";
        return false;
    }
    return true;
}

bool md5_hex(const std::string& path, std::string& digest,
             std::string& error) {
    digest.clear();
    error.clear();
    std::ifstream input(path, std::ios::binary);
    if (!input) {
        error = "Could not checksum the queued attachment";
        return false;
    }
    std::array<std::uint8_t, 16> raw{};
    const std::unique_ptr<unsigned char[]> buffer(
        new (std::nothrow) unsigned char[kIoBufferSize]);
    if (!buffer) {
        error = "Not enough memory to checksum the queued attachment";
        return false;
    }
#if defined(__3DS__) || defined(TG3DS_CRYPTO_MBEDTLS)
    mbedtls_md5_context context;
    mbedtls_md5_init(&context);
    bool ok = mbedtls_md5_starts_ret(&context) == 0;
#else
    CC_MD5_CTX context;
    bool ok = CC_MD5_Init(&context) != 0;
#endif
    while (ok && input) {
        input.read(reinterpret_cast<char*>(buffer.get()),
                   static_cast<std::streamsize>(kIoBufferSize));
        const std::streamsize count = input.gcount();
        if (count <= 0) break;
#if defined(__3DS__) || defined(TG3DS_CRYPTO_MBEDTLS)
        ok = mbedtls_md5_update_ret(
                 &context, buffer.get(), static_cast<std::size_t>(count)) == 0;
#else
        ok = CC_MD5_Update(&context, buffer.get(),
                           static_cast<CC_LONG>(count)) != 0;
#endif
    }
    ok = ok && input.eof();
#if defined(__3DS__) || defined(TG3DS_CRYPTO_MBEDTLS)
    ok = ok && mbedtls_md5_finish_ret(&context, raw.data()) == 0;
    mbedtls_md5_free(&context);
#else
    ok = ok && CC_MD5_Final(raw.data(), &context) != 0;
#endif
    if (!ok) {
        error = "Could not checksum the queued attachment";
        return false;
    }
    digest.resize(raw.size() * 2);
    for (std::size_t index = 0; index < raw.size(); ++index) {
        digest[index * 2] = hex_digit(static_cast<std::uint8_t>(raw[index] >> 4));
        digest[index * 2 + 1] = hex_digit(static_cast<std::uint8_t>(raw[index] & 15));
    }
    return true;
}

std::int32_t part_count(std::int64_t size) {
    if (size <= 0 || size > kMaximumFileSize) return 0;
    return static_cast<std::int32_t>((size + kPartSize - 1) / kPartSize);
}

}  // namespace tg3ds::app::upload
