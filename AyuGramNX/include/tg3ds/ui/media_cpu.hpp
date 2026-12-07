#pragma once

#include "tg3ds/profile_photo.hpp"
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>
#include "tg3ds/ui/animated_sticker.hpp"

namespace tg3ds::ui {
// One bounded CPU worker serializes bitmap decoders and all playback/validation
// ThorVG scenes. Jobs own their bytes; results never contain a GPU resource.
enum class MediaCpuKind {
    DecodeMemory, DecodeFile, DecodePhotoFile,
    ValidateImageMemory, ValidateImageFile, ValidateTgs, RenderTgs,
    AppendFile, ValidateAudioFile,
    DecodeImageFileRange, RenderGif, DecodeAvatarFile, DecodeAvatarMemory,
};
struct MediaCpuJob {
    MediaCpuKind kind = MediaCpuKind::DecodeMemory;
    std::vector<std::uint8_t> bytes;
    std::string path;
    int dimension = 320;
    std::size_t tgs_slot = 0;
    std::uint64_t tgs_generation = 0;
    float frame = 0;
    std::int64_t offset = 0;
    std::size_t length = 0;
    std::uint64_t gif_generation = 0;
    AvatarKey avatar_key;
};
struct MediaCpuResult {
    bool ok = false;
    std::string error;
    DecodedImage image;
    TgsMetadata metadata;
    bool tgs_loaded = false;
    std::uint64_t load_us = 0, render_us = 0;
    int frame_delay_ms = 0;
    bool avatar_saved = false;
};
// Zero means busy/unavailable. At most four jobs, including unread results,
// are retained; at most three may be presentation jobs. Validation/append can
// use the reserved fourth slot and precedes queued presentation work.
std::uint64_t submit_media_cpu_job(MediaCpuJob job);
// Moves bytes/path only after acceptance. On zero the caller keeps its job
// unchanged for a later retry without copying media buffers every frame.
std::uint64_t try_submit_media_cpu_job(MediaCpuJob& job);
bool take_media_cpu_result(std::uint64_t token, MediaCpuResult& result);
// Cancelling never waits for a decoder. A running result is discarded by its
// owner worker, and cannot become visible after a slot/chat/account changes.
// An AppendFile already running can finish writing: join before deleting or
// repurposing its path. Cancellation does not undo filesystem side effects.
void cancel_media_cpu_job(std::uint64_t token);
// Controller-only barrier before deleting/reusing an AppendFile path. Cancels
// this token and waits for its active operation only; other jobs stay valid.
void cancel_media_cpu_job_and_wait(std::uint64_t token);
void release_media_cpu_tgs(std::size_t slot, std::uint64_t generation);
void release_media_cpu_gif(std::uint64_t generation);
// Stops submissions, cancels queued work and joins the current operation.
// Call before closing the SD/ROMFS/services used by decoding.
void shutdown_media_cpu();
} // namespace tg3ds::ui
