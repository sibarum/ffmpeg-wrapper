package sibarum.ffmpeg;

import java.lang.foreign.Arena;
import java.lang.foreign.MemorySegment;
import java.nio.file.Path;
import java.util.function.Consumer;
import java.util.function.Function;

/**
 * Frames, from any video FFmpeg can decode: H.264, HEVC, VP8, VP9, AV1, MPEG-4, ProRes and the rest, in
 * MP4, MKV, WebM, MOV, AVI and the rest.
 *
 * <pre>{@code
 * try (Video video = Ffmpeg.open(path)) {
 *     VideoInfo info = video.info();           // size, length, rate, codec
 *     video.output(640, 360);                  // every frame scaled to this from now on
 *     for (Frame f; (f = video.next()) != null; ) {
 *         upload(f.rgba(), f.width(), f.height(), f.ptsMicros());
 *     }
 * }
 * }</pre>
 *
 * <p><b>The caller never learns a codec.</b> Every file opens the same way and every frame comes out as
 * RGBA8 at the size asked for, already converted from whatever YUV layout and matrix the stream used.
 * The codec's name is in {@link VideoInfo} to be shown, never to be branched on.
 *
 * <p><b>Sound is a second handle.</b> A {@code Video} reports that its file has sound ({@link VideoInfo#audio})
 * and does not decode it; {@link #openAudio} opens the same file's sound as an {@link Audio}, which plays it
 * out of a speaker and keeps the clock a player shows its frames by.
 *
 * <p><b>Recording is not here.</b> Frames into an AV1 file are {@code ffmpeg-wrapper-record}'s, over an FFmpeg of
 * its own that holds the encoders and none of these decoders, so an application that only records carries no
 * player.
 *
 * <p>Callers need {@code --enable-native-access=ALL-UNNAMED} (or their module) on the command line.
 */
public final class Ffmpeg {

    /** FFmpeg's own version string, for a log line. */
    public static String version() {
        try {
            return string((MemorySegment) CApi.ffw_version.invokeExact());
        } catch (Throwable t) {
            throw Video.downcallFailed("ffw_version", t);
        }
    }

    /**
     * Open {@code file} and its best video stream, ready to decode from the start. Throws
     * {@link VideoException} if it will not open, holds no video, or holds one nothing here decodes.
     * Blocking: it reads enough of the file to know its streams.
     */
    public static Video open(Path file) {
        if (file == null) {
            throw new VideoException("no file to open");
        }
        MemorySegment handle;
        try (Arena arena = Arena.ofConfined()) {
            MemorySegment path = arena.allocateFrom(file.toAbsolutePath().toString());
            try {
                handle = (MemorySegment) CApi.ffw_open.invokeExact(path);
            } catch (Throwable t) {
                throw Video.downcallFailed("ffw_open", t);
            }
        }
        if (handle.address() == 0) {
            throw new VideoException("could not open " + file + ": " + Video.lastError());
        }
        return adopt(handle, h -> new Video(h, file), Ffmpeg::closeVideo);
    }

    /**
     * Open {@code file} to decode its video on the GPU whose Vulkan device and driver UUIDs are {@code uuids} (32 bytes:
     * {@code VkPhysicalDeviceIDProperties}' {@code deviceUUID}, then its {@code driverUUID}), through Vulkan Video: H.264,
     * HEVC, AV1 or VP9. Each frame is then an image on that GPU, never memory here: kept ({@link Video#keep}), it is
     * described for another process to import and sample ({@link Video#describe}, {@link Kept#gpuImage}).
     *
     * <p>Throws {@link VideoException}, with the reason, when the file's video is not decoded on that GPU: the natives
     * have no GPU decoding, no GPU has those UUIDs, it has no video decode queue or cannot share its images, or the
     * codec is not one of the four. The caller then {@linkplain #open opens} it on the CPU. A stream the GPU's decoder
     * will not take after all (a 4:2:2 profile, a size beyond it) fails at the first {@link Video#decode} instead, and
     * an error mid-stream at the frame it happens on.
     */
    public static Video openOnGpu(Path file, byte[] uuids) {
        if (file == null) {
            throw new VideoException("no file to open");
        }
        if (uuids == null || uuids.length != 32) {
            throw new VideoException("a GPU is named by its device and driver UUIDs, 32 bytes");
        }
        if (CApi.ffw_open_gpu == null) {
            throw new VideoException("these natives decode nothing on the GPU (built before 2026-11-23)");
        }
        MemorySegment handle;
        try (Arena arena = Arena.ofConfined()) {
            MemorySegment path = arena.allocateFrom(file.toAbsolutePath().toString());
            MemorySegment ids = arena.allocate(32);
            MemorySegment.copy(uuids, 0, ids, java.lang.foreign.ValueLayout.JAVA_BYTE, 0, 32);
            try {
                handle = (MemorySegment) CApi.ffw_open_gpu.invokeExact(path, ids);
            } catch (Throwable t) {
                throw Video.downcallFailed("ffw_open_gpu", t);
            }
        }
        if (handle.address() == 0) {
            throw new VideoException("could not open " + file + " on the GPU: " + Video.lastError());
        }
        return adopt(handle, h -> new Video(h, file), Ffmpeg::closeVideo);
    }

    /** {@link #openAudio(Path, Audio.Output) Open} {@code file}'s sound, to play out of the system's speakers. */
    public static Audio openAudio(Path file) {
        return openAudio(file, Audio.Output.SPEAKERS);
    }

    /**
     * Open {@code file}'s sound (the stream that goes with its best video, if it has one) and {@code output},
     * paused at the start. Throws {@link VideoException} if the file will not open, holds no sound or none
     * anything here decodes, or the output will not open (no sound device). Blocking: it reads enough of the
     * file to know its streams, and opens the device.
     */
    public static Audio openAudio(Path file, Audio.Output output) {
        if (file == null) {
            throw new VideoException("no file to open");
        }
        int where = output == Audio.Output.NOWHERE ? 1 : 0;
        MemorySegment handle;
        try (Arena arena = Arena.ofConfined()) {
            MemorySegment path = arena.allocateFrom(file.toAbsolutePath().toString());
            try {
                handle = (MemorySegment) CApi.ffw_audio_open.invokeExact(path, where);
            } catch (Throwable t) {
                throw Video.downcallFailed("ffw_audio_open", t);
            }
        }
        if (handle.address() == 0) {
            throw new VideoException("could not open the sound of " + file + ": " + Video.lastError());
        }
        return adopt(handle, h -> new Audio(h, file), Ffmpeg::closeAudio);
    }

    /**
     * {@code wrap} a handle that has just opened, or, if wrapping it throws anything (a downcall failing while
     * the stream's facts are read, no memory left), {@code free} it before the throw goes on. The caller has
     * nothing to close until the wrapper exists, so until then this is the only place that can.
     */
    static <T> T adopt(MemorySegment handle, Function<MemorySegment, T> wrap, Consumer<MemorySegment> free) {
        try {
            return wrap.apply(handle);
        } catch (Throwable t) {
            try {
                free.accept(handle);
            } catch (Throwable u) {
                t.addSuppressed(u);
            }
            throw t;
        }
    }

    static void closeVideo(MemorySegment handle) {
        try {
            CApi.ffw_close.invokeExact(handle);
        } catch (Throwable t) {
            throw Video.downcallFailed("ffw_close", t);
        }
    }

    static void closeAudio(MemorySegment handle) {
        try {
            CApi.ffw_audio_close.invokeExact(handle);
        } catch (Throwable t) {
            throw Video.downcallFailed("ffw_audio_close", t);
        }
    }

    static String string(MemorySegment s) {
        return s == null || s.address() == 0 ? "" : s.reinterpret(Long.MAX_VALUE).getString(0);
    }

    private Ffmpeg() {
    }
}
