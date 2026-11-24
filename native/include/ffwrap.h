/*
 * ffwrap — one C ABI over every video FFmpeg can decode, and the sound that goes with it. Recording is
 * ../record/ffrecord.h's, over an FFmpeg of its own.
 *
 * Hand-written, not generated: this header is the contract, and the C in ../ffwrap/ (ffwrap.c for
 * pictures, audio.c for sound) and the Java downcalls in
 * ../../src/main/java/sibarum/ffmpeg/CApi.java are all written against it. Fifty-six functions, no
 * structs crossing the boundary, two opaque handles. FFmpeg's own structs change layout between major versions; they stay on this side of the
 * line, so the Java never learns one.
 *
 * Pixels are always straight RGBA8, sRGB, tightly packed, top row first: what imagelib gives a picture,
 * so a video frame uploads the way a picture does. Sound never crosses on its way out: it goes from the
 * decoder to the speaker on this side, and only its clock, and a copy of the last of it for a meter, come
 * back.
 *
 * Failure is uniform: a function returning a pointer returns NULL, one returning a status returns 0 (or
 * -1 where 0 already means something), and ffw_last_error() then says why on this thread.
 *
 * An FfwVideo is used from one thread at a time; an FfwAudio from any. Different handles on different
 * threads do not interact.
 */
#ifndef FFWRAP_H
#define FFWRAP_H

#include <stddef.h>
#include <stdint.h>

#ifdef _WIN32
#define FFW_API __declspec(dllexport)
#else
#define FFW_API __attribute__((visibility("default")))
#endif

#ifdef __cplusplus
extern "C" {
#endif

/* An open file and its best video stream, decoding forward from wherever it was last sought. */
typedef struct FfwVideo FfwVideo;

/* FFmpeg's own version string, for a log line. Never NULL. */
FFW_API const char *ffw_version(void);

/* Open the file at a UTF-8 path and pick its best video stream. NULL if it will not open, has no video
 * stream, or no decoder for it. Close with ffw_close. */
FFW_API FfwVideo *ffw_open(const char *path);

/* The size a frame is shown at, in px: the coded size with the sample aspect applied to the width. */
FFW_API uint32_t ffw_width(const FfwVideo *v);
FFW_API uint32_t ffw_height(const FfwVideo *v);

/* The whole file's length in microseconds, or -1 where the container does not say. */
FFW_API int64_t ffw_duration_us(const FfwVideo *v);

/* Frames per second as the stream declares it, or 0 where it does not (a variable rate may still say). */
FFW_API double ffw_frame_rate(const FfwVideo *v);

/* The video codec's and the container's short names ("h264", "mov,mp4,m4a,3gp,3g2,mj2"). Owned by v. */
FFW_API const char *ffw_codec(const FfwVideo *v);
FFW_API const char *ffw_container(const FfwVideo *v);

/* 1 if the file also holds an audio stream, else 0. An FfwVideo does not decode it; ffw_audio_open does. */
FFW_API int32_t ffw_has_audio(const FfwVideo *v);

/* Scale every frame from now on to width x height px. The default is ffw_width x ffw_height.
 * Returns 1 on success, 0 on failure. */
FFW_API int32_t ffw_output(FfwVideo *v, uint32_t width, uint32_t height);

/* Decode the next frame and convert it into v's own buffer: ffw_decode then ffw_convert. 1 if there is
 * one (read it with ffw_pixels and ffw_pts_us), 0 at the end of the stream, -1 on failure. */
FFW_API int32_t ffw_next(FfwVideo *v);

/* The frame ffw_next last produced: its time from the stream's start in microseconds, and its
 * output_width * output_height * 4 bytes, owned by v and valid until the next call on v. */
FFW_API int64_t ffw_pts_us(const FfwVideo *v);
FFW_API const uint8_t *ffw_pixels(const FfwVideo *v);

/* Decode the next frame and hold it as decoded, converting nothing: 1 if there is one, 0 at the end of the
 * stream, -1 on failure. Its time is ffw_pts_us. A frame that will be dropped costs only its decoding this
 * way; one that will be shown is converted with ffw_convert, or read as it is through ffw_plane. Held until
 * the next ffw_decode, ffw_next or ffw_seek on v. */
FFW_API int32_t ffw_decode(FfwVideo *v);

/* Scale and convert the held frame to RGBA at the output size (ffw_output) in one pass, straight into dst,
 * whose rows are `stride` bytes apart (at least output_width * 4): the caller's memory, a texture's or a
 * Java array's, so nothing is copied after. Threaded. 1, or 0 on failure (no frame held, say). */
FFW_API int32_t ffw_convert(FfwVideo *v, uint8_t *dst, int32_t stride);

/* The held frame as the decoder made it, for a converter elsewhere (a GPU's): its pixel format by FFmpeg's
 * name ("yuv420p", "nv12", "yuv420p10le"; NULL when none is held), its coded size, how many planes it has,
 * and each plane's first byte, row stride and rows (valid while it is held). Its YUV matrix, as converting
 * it would use: 601, 709 or 2020, 0 for RGB or other; and whether its range is full (1) or limited (0). */
FFW_API const char *ffw_frame_format(const FfwVideo *v);
FFW_API uint32_t ffw_frame_width(const FfwVideo *v);
FFW_API uint32_t ffw_frame_height(const FfwVideo *v);
FFW_API int32_t ffw_frame_planes(const FfwVideo *v);
FFW_API const uint8_t *ffw_plane(const FfwVideo *v, int32_t i);
FFW_API int32_t ffw_plane_stride(const FfwVideo *v, int32_t i);
FFW_API int32_t ffw_plane_rows(const FfwVideo *v, int32_t i);
FFW_API int32_t ffw_frame_matrix(FfwVideo *v);
FFW_API int32_t ffw_frame_full_range(FfwVideo *v);

/* Go to `us` from the stream's start: the next ffw_next gives the first frame shown at or after it.
 * Returns 1 on success, 0 on failure. */
FFW_API int32_t ffw_seek(FfwVideo *v, int64_t us);

FFW_API void ffw_close(FfwVideo *v);

/* --- decoding into the caller's memory -------------------------------------------------------------
 *
 * Memory the caller lends, mapped and shared with whatever reads the frames next (a GPU's staging, which it copies
 * from), so a decoded frame is already where it is read and nothing copies it. The caller lends it in chunks, each
 * named by an id of its choosing; the decoder is given a block of one for each frame it decodes, laid out as it
 * wants (the planes and strides ffw_kept_place reports), and the block is free again once nothing refers to its
 * frame. A decoder that cannot decode into memory it is given, or one that asks while no block is free, decodes
 * into its own, and a frame kept from it is copied into a block once (ffw_stage_copies counts them).
 *
 * The chunks must stay mapped until the FfwVideo is closed and every kept frame released: nothing writes into a
 * chunk after the close, and a release only marks its block free. */

/* A decoded frame kept in the staging: a reference, released with ffw_kept_release, from any thread. */
typedef struct FfwFrame FfwFrame;

/* Lend `bytes` at `base` (aligned to 64), named `chunk`. 1, or 0 if it cannot be taken (64 chunks at most). */
FFW_API int32_t ffw_stage_into(FfwVideo *v, uint8_t *base, int64_t bytes, int32_t chunk);
/* The bytes one frame's block takes, 0 until the frames' layout is known (the first frame decoded). */
FFW_API int64_t ffw_stage_block(FfwVideo *v);
/* How many blocks can still be had, free or not yet cut from a chunk; -1 until the layout is known. */
FFW_API int32_t ffw_stage_room(FfwVideo *v);
/* How many frames were kept by copying them into a block, rather than decoded there. */
FFW_API int64_t ffw_stage_copies(FfwVideo *v);
/* The held frame (ffw_decode), kept in the staging: decoded there, or copied there now. NULL, with the reason, when
 * no block is free or no frame is held. */
FFW_API FfwFrame *ffw_keep(FfwVideo *v);
/* Another reference to a kept frame, released on its own. */
FFW_API FfwFrame *ffw_kept_ref(const FfwFrame *f);
FFW_API void ffw_kept_release(FfwFrame *f);
/* The chunk a kept frame is in, and each of its four planes' offset into it and stride, in bytes (0 past the
 * last plane). -1 if it is in none. */
FFW_API int32_t ffw_kept_place(const FfwFrame *f, int64_t *offsets, int32_t *strides);

/* --- decoding on the GPU ---------------------------------------------------------------------------------
 *
 * H.264, HEVC, AV1 and VP9 decoded by a GPU's own video decoder, through Vulkan Video (FFmpeg's hwaccels), into images
 * another process imports and samples where they are: no copy on the CPU or the GPU. The GPU is the caller's, named by
 * its Vulkan device and driver UUIDs (VkPhysicalDeviceIDProperties), so the importer draws on the very GPU decoding.
 *
 * A video opened so decodes with ffw_decode as any other; what it holds is an image, not memory: ffw_plane gives
 * nothing, and ffw_frame_format names the image's planes ("nv12", "p010le"). The caller keeps each frame it shows
 * (ffw_keep) and hands its reference elsewhere: the image's id (ffw_gpu_image), the semaphore value its decode signals
 * (ffw_gpu_value), and, the first time an id is met, how to import it (ffw_gpu_describe). The importer waits for the
 * value and samples the image in the layout it is in (ffw_gpu_layout: VK_IMAGE_LAYOUT_GENERAL), changing nothing of it,
 * since the decoder may go on reading the picture as a reference; once nothing of its own reads it, the caller releases
 * the frame (ffw_kept_release). The decoder writes the image again only once every frame kept from it is released and no
 * picture refers to it.
 *
 * Every failure is the caller's to recover from on the CPU: ffw_open_gpu returning NULL (no such GPU, no video queue on
 * it, no sharing of images, no unified image layouts for video, not one of the four codecs), or ffw_decode -1 at the
 * first frame (the GPU's decoder does not take the stream: a 4:4:4 profile, a size beyond it) or later (an error
 * mid-stream). ffw_last_error says why. */

/* The bytes of the UUIDs ffw_open_gpu takes: the device's, then the driver's. */
#define FFW_GPU_UUID_BYTES 32

/* Open as ffw_open does, to decode on the GPU named by `uuids` (FFW_GPU_UUID_BYTES). NULL, with the reason, when it
 * cannot: the caller then opens it with ffw_open. Not for a still or a poster: a frame is never in memory here. */
FFW_API FfwVideo *ffw_open_gpu(const char *path, const uint8_t *uuids);

/* 1 if v decodes on the GPU (ffw_open_gpu), else 0. */
FFW_API int32_t ffw_gpu(const FfwVideo *v);

/* A kept frame decoded on the GPU: its image's id, 0 and up, rising and never reused for the video's life; -1 for a
 * frame kept in memory. */
FFW_API int32_t ffw_gpu_image(const FfwFrame *f);

/* The value the frame's image's timeline semaphore reaches when its decode is done; -1 for a frame kept in memory. */
FFW_API int64_t ffw_gpu_value(const FfwFrame *f);

/* The layout the decode leaves the frame's image in (a VkImageLayout), which the importer moves it from; -1 for a frame
 * kept in memory. */
FFW_API int32_t ffw_gpu_layout(const FfwFrame *f);

/* Images with an id below this are of a pool the decoder no longer uses (it made a new one, at a change of size):
 * none is decoded into again, and their importer may let them go once it reads none of them. */
FFW_API int32_t ffw_gpu_oldest(const FfwVideo *v);

/* How to import the kept frame's image, as FFW_GPU_FIELDS numbers into out (n at least that): its creation, so the
 * importer makes an image of the same parameters on the same GPU (Vulkan's rule for an opaque handle), its memory and
 * timeline semaphore as handles of this process (HANDLEs on Windows, which the importer duplicates out of it; file
 * descriptors elsewhere), and its one video profile. The handles stay this process's, and open, until the video
 * closes or the image's pool is no longer used (ffw_gpu_oldest). FFW_GPU_FIELDS, or 0 on failure. */
FFW_API int32_t ffw_gpu_describe(FfwVideo *v, const FfwFrame *f, int64_t *out, int32_t n);

/* Where each of ffw_gpu_describe's numbers is. Vulkan's own values throughout (VkFormat, VkImageCreateFlags, ...). */
#define FFW_GPU_FORMAT                 0   /* VkFormat: multi-planar, one image (G8_B8R8_2PLANE_420_UNORM, ...) */
#define FFW_GPU_WIDTH                  1   /* the image's extent: the coded size, at least the frame's */
#define FFW_GPU_HEIGHT                 2
#define FFW_GPU_FLAGS                  3   /* VkImageCreateFlags */
#define FFW_GPU_USAGE                  4   /* VkImageUsageFlags */
#define FFW_GPU_TILING                 5   /* VkImageTiling */
#define FFW_GPU_LAYERS                 6   /* array layers */
#define FFW_GPU_FAMILIES               7   /* queue families shared among, concurrently when more than one */
#define FFW_GPU_FAMILY0                8   /* ... those families, FFW_GPU_MAX_FAMILIES places */
#define FFW_GPU_MAX_FAMILIES           8
#define FFW_GPU_MEMORY_SIZE           16   /* the allocation's bytes */
#define FFW_GPU_MEMORY_TYPE           17   /* its memory type index */
#define FFW_GPU_DEDICATED             18   /* 1 if allocated for this image alone (VkMemoryDedicatedAllocateInfo) */
#define FFW_GPU_MEMORY_HANDLE         19   /* this process's handle to the memory */
#define FFW_GPU_SEMAPHORE_HANDLE      20   /* this process's handle to the timeline semaphore */
#define FFW_GPU_MEMORY_HANDLE_TYPE    21   /* VkExternalMemoryHandleTypeFlagBits: opaque Win32, or opaque fd */
#define FFW_GPU_SEMAPHORE_HANDLE_TYPE 22   /* VkExternalSemaphoreHandleTypeFlagBits */
#define FFW_GPU_CODEC_OPERATION       23   /* VkVideoProfileInfoKHR: videoCodecOperation */
#define FFW_GPU_CHROMA                24   /*   chromaSubsampling */
#define FFW_GPU_LUMA_DEPTH            25   /*   lumaBitDepth */
#define FFW_GPU_CHROMA_DEPTH          26   /*   chromaBitDepth */
#define FFW_GPU_USAGE_HINTS           27   /* VkVideoDecodeUsageInfoKHR's hints, chained to the profile; -1 for none */
#define FFW_GPU_CODEC_PROFILE         28   /* H.264's and HEVC's stdProfileIdc, AV1's and VP9's stdProfile */
#define FFW_GPU_CODEC_DETAIL          29   /* H.264's pictureLayout, AV1's filmGrainSupport; 0 for the others */
#define FFW_GPU_FIELDS                30

/* --- sound -------------------------------------------------------------------------------------------
 *
 * A file's sound, decoded and played out of a speaker: a second handle on the same file, independent of
 * any FfwVideo on it, so a video's exact, frame-numbered seeking is never at the sound's mercy.
 *
 * An FfwAudio decodes on a thread of its own, a little ahead, into a buffer the output device drains;
 * its calls only steer that, and may come from any thread. Its clock is the time of the sound being
 * heard now, which is what a player shows its pictures by. */
typedef struct FfwAudio FfwAudio;

/* Where an FfwAudio plays to. */
#define FFW_AUDIO_SPEAKERS 0    /* the system's default output, following it when that changes */
#define FFW_AUDIO_NOWHERE  1    /* no device: the sound is drained in real time and dropped (for tests) */

/* Open the sound of the file at a UTF-8 path (the stream that goes with its best video, if it has one)
 * and an output, paused at the start. NULL if the file will not open, has no sound or no decoder for
 * it, or the output will not open. Close with ffw_audio_close. */
FFW_API FfwAudio *ffw_audio_open(const char *path, int32_t output);

/* The sound's codec's short name ("aac"), owned by a; its channels and samples per second as stored. */
FFW_API const char *ffw_audio_codec(const FfwAudio *a);
FFW_API uint32_t ffw_audio_channels(const FfwAudio *a);
FFW_API uint32_t ffw_audio_rate(const FfwAudio *a);
/* The whole file's length in microseconds, as ffw_duration_us reads it: the container's, else the stream's; -1 where
 * neither says. */
FFW_API int64_t ffw_audio_duration_us(const FfwAudio *a);

/* Start and stop the output. Paused, the clock holds and the device is given back. 1, or 0 on failure. */
FFW_API int32_t ffw_audio_play(FfwAudio *a);
FFW_API int32_t ffw_audio_pause(FfwAudio *a);

/* Go to `us` from the stream's start, exactly: the clock says `us` at once and holds there until the
 * sound from `us` on has been decoded and starts to be heard. Playing or paused, it stays so. 1, or 0. */
FFW_API int32_t ffw_audio_seek(FfwAudio *a, int64_t us);

/* Loudness, from 0 (silent) to 1 (as stored); clamped to that. */
FFW_API void ffw_audio_volume(FfwAudio *a, float volume);

/* Dynamic range compression on one knob, from 0 (as stored, the default) to 1; clamped to that. The knob
 * moves every setting together: at 0.25 only the extremes are tamed, at 0.5 it is night mode (3:1, quiet
 * raised up to 12 dB, peaks to -6 dBFS), and at 1 it is deliberately too much, everything pulled to one
 * loudness and pumping, so the effect cannot be missed. Each sample is measured with the decoded sound after
 * it in view, so the gain comes down before a loud passage or a bang arrives, not after. At any setting
 * above 0 no sample is played above that setting's ceiling, which is never above 0 dBFS. The clock is
 * unchanged by it, and a change takes effect at once. */
FFW_API void ffw_audio_compression(FfwAudio *a, float amount);

/* Copy the last `frames` stereo sample frames given to the output, oldest first, as float pairs, into dst
 * (2 * frames floats): what is being heard, compressed but before the volume. Up to a quarter of a second
 * is kept. The number copied: fewer when less has been played since the open. */
FFW_API uint32_t ffw_audio_heard(FfwAudio *a, float *dst, uint32_t frames);

/* The time of the sound being heard now, in microseconds from the stream's start: smooth between the
 * device's periods, and allowing for what the device holds but has not played yet. */
FFW_API int64_t ffw_audio_clock_us(FfwAudio *a);

/* 1 once all the sound has been played (until the next seek), else 0. */
FFW_API int32_t ffw_audio_ended(FfwAudio *a);

/* Stop the output, end the decoding thread and free everything. NULL does nothing. */
FFW_API void ffw_audio_close(FfwAudio *a);

/* Why the last call on this thread failed, or NULL. Valid until the next failing call on it. */
FFW_API const char *ffw_last_error(void);

#ifdef __cplusplus
}
#endif

#endif /* FFWRAP_H */
