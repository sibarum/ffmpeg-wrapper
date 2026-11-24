package sibarum.ffmpeg;

import java.lang.foreign.FunctionDescriptor;
import java.lang.foreign.Linker;
import java.lang.foreign.SymbolLookup;
import java.lang.invoke.MethodHandle;

import static java.lang.foreign.ValueLayout.ADDRESS;
import static java.lang.foreign.ValueLayout.JAVA_DOUBLE;
import static java.lang.foreign.ValueLayout.JAVA_FLOAT;
import static java.lang.foreign.ValueLayout.JAVA_INT;
import static java.lang.foreign.ValueLayout.JAVA_LONG;

/**
 * Raw FFM downcalls onto {@code native/include/ffwrap.h}. Hand-written, one line per function, in the
 * header's order, which is the whole of the boundary.
 *
 * <p>{@code int64_t} is bound as {@code JAVA_LONG} and every {@code uint32_t} as {@code JAVA_INT}; a
 * frame side or sample rate that overflows a signed int is one no decoder would have produced. Lifetimes
 * belong to {@link Video} and {@link Audio}, not here: nothing in this class frees anything.
 */
final class CApi {

    private static final Linker LINKER = Linker.nativeLinker();
    private static final SymbolLookup LOOKUP;

    static {
        LOOKUP = NativeLib.load();
    }

    static final MethodHandle ffw_version = h("ffw_version", FunctionDescriptor.of(ADDRESS));

    // opening, and what was opened
    static final MethodHandle ffw_open = h("ffw_open", FunctionDescriptor.of(ADDRESS, ADDRESS));
    static final MethodHandle ffw_width = h("ffw_width", FunctionDescriptor.of(JAVA_INT, ADDRESS));
    static final MethodHandle ffw_height = h("ffw_height", FunctionDescriptor.of(JAVA_INT, ADDRESS));
    static final MethodHandle ffw_duration_us = h("ffw_duration_us", FunctionDescriptor.of(JAVA_LONG, ADDRESS));
    static final MethodHandle ffw_frame_rate = h("ffw_frame_rate", FunctionDescriptor.of(JAVA_DOUBLE, ADDRESS));
    static final MethodHandle ffw_codec = h("ffw_codec", FunctionDescriptor.of(ADDRESS, ADDRESS));
    static final MethodHandle ffw_container = h("ffw_container", FunctionDescriptor.of(ADDRESS, ADDRESS));
    static final MethodHandle ffw_has_audio = h("ffw_has_audio", FunctionDescriptor.of(JAVA_INT, ADDRESS));

    // decoding
    static final MethodHandle ffw_output =
            h("ffw_output", FunctionDescriptor.of(JAVA_INT, ADDRESS, JAVA_INT, JAVA_INT));
    static final MethodHandle ffw_next = h("ffw_next", FunctionDescriptor.of(JAVA_INT, ADDRESS));
    static final MethodHandle ffw_pts_us = h("ffw_pts_us", FunctionDescriptor.of(JAVA_LONG, ADDRESS));
    static final MethodHandle ffw_pixels = h("ffw_pixels", FunctionDescriptor.of(ADDRESS, ADDRESS));
    static final MethodHandle ffw_seek = h("ffw_seek", FunctionDescriptor.of(JAVA_INT, ADDRESS, JAVA_LONG));
    static final MethodHandle ffw_decode = h("ffw_decode", FunctionDescriptor.of(JAVA_INT, ADDRESS));
    static final MethodHandle ffw_convert =
            h("ffw_convert", FunctionDescriptor.of(JAVA_INT, ADDRESS, ADDRESS, JAVA_INT));
    /** {@code ffw_convert} into a Java array, which the downcall reaches without a copy (a critical call). */
    static final MethodHandle ffw_convert_heap = LINKER.downcallHandle(
            LOOKUP.find("ffw_convert").orElseThrow(() -> new VideoException("symbol not found: ffw_convert")),
            FunctionDescriptor.of(JAVA_INT, ADDRESS, ADDRESS, JAVA_INT), Linker.Option.critical(true));
    static final MethodHandle ffw_frame_format = h("ffw_frame_format", FunctionDescriptor.of(ADDRESS, ADDRESS));
    static final MethodHandle ffw_frame_width = h("ffw_frame_width", FunctionDescriptor.of(JAVA_INT, ADDRESS));
    static final MethodHandle ffw_frame_height = h("ffw_frame_height", FunctionDescriptor.of(JAVA_INT, ADDRESS));
    static final MethodHandle ffw_frame_planes = h("ffw_frame_planes", FunctionDescriptor.of(JAVA_INT, ADDRESS));
    static final MethodHandle ffw_plane = h("ffw_plane", FunctionDescriptor.of(ADDRESS, ADDRESS, JAVA_INT));
    static final MethodHandle ffw_plane_stride =
            h("ffw_plane_stride", FunctionDescriptor.of(JAVA_INT, ADDRESS, JAVA_INT));
    static final MethodHandle ffw_plane_rows = h("ffw_plane_rows", FunctionDescriptor.of(JAVA_INT, ADDRESS, JAVA_INT));
    static final MethodHandle ffw_frame_matrix = h("ffw_frame_matrix", FunctionDescriptor.of(JAVA_INT, ADDRESS));
    static final MethodHandle ffw_frame_full_range =
            h("ffw_frame_full_range", FunctionDescriptor.of(JAVA_INT, ADDRESS));
    static final MethodHandle ffw_close = h("ffw_close", FunctionDescriptor.ofVoid(ADDRESS));

    // decoding into the caller's memory
    static final MethodHandle ffw_stage_into =
            h("ffw_stage_into", FunctionDescriptor.of(JAVA_INT, ADDRESS, ADDRESS, JAVA_LONG, JAVA_INT));
    static final MethodHandle ffw_stage_block = h("ffw_stage_block", FunctionDescriptor.of(JAVA_LONG, ADDRESS));
    static final MethodHandle ffw_stage_room = h("ffw_stage_room", FunctionDescriptor.of(JAVA_INT, ADDRESS));
    static final MethodHandle ffw_stage_copies = h("ffw_stage_copies", FunctionDescriptor.of(JAVA_LONG, ADDRESS));
    static final MethodHandle ffw_keep = h("ffw_keep", FunctionDescriptor.of(ADDRESS, ADDRESS));
    static final MethodHandle ffw_kept_ref = h("ffw_kept_ref", FunctionDescriptor.of(ADDRESS, ADDRESS));
    static final MethodHandle ffw_kept_release = h("ffw_kept_release", FunctionDescriptor.ofVoid(ADDRESS));
    static final MethodHandle ffw_kept_place =
            h("ffw_kept_place", FunctionDescriptor.of(JAVA_INT, ADDRESS, ADDRESS, ADDRESS));

    // decoding on the GPU: optional, so natives built before it (2026-11-23) load as before and decode on the CPU only
    static final MethodHandle ffw_open_gpu = optional("ffw_open_gpu", FunctionDescriptor.of(ADDRESS, ADDRESS, ADDRESS));
    static final MethodHandle ffw_gpu = optional("ffw_gpu", FunctionDescriptor.of(JAVA_INT, ADDRESS));
    static final MethodHandle ffw_gpu_image = optional("ffw_gpu_image", FunctionDescriptor.of(JAVA_INT, ADDRESS));
    static final MethodHandle ffw_gpu_value = optional("ffw_gpu_value", FunctionDescriptor.of(JAVA_LONG, ADDRESS));
    static final MethodHandle ffw_gpu_layout = optional("ffw_gpu_layout", FunctionDescriptor.of(JAVA_INT, ADDRESS));
    static final MethodHandle ffw_gpu_oldest = optional("ffw_gpu_oldest", FunctionDescriptor.of(JAVA_INT, ADDRESS));
    static final MethodHandle ffw_gpu_describe =
            optional("ffw_gpu_describe", FunctionDescriptor.of(JAVA_INT, ADDRESS, ADDRESS, ADDRESS, JAVA_INT));

    // sound
    static final MethodHandle ffw_audio_open =
            h("ffw_audio_open", FunctionDescriptor.of(ADDRESS, ADDRESS, JAVA_INT));
    static final MethodHandle ffw_audio_codec = h("ffw_audio_codec", FunctionDescriptor.of(ADDRESS, ADDRESS));
    static final MethodHandle ffw_audio_channels = h("ffw_audio_channels", FunctionDescriptor.of(JAVA_INT, ADDRESS));
    static final MethodHandle ffw_audio_rate = h("ffw_audio_rate", FunctionDescriptor.of(JAVA_INT, ADDRESS));
    /**
     * Null where the natives predate it (added 2026-11-15; a platform's natives not rebuilt since): the length is then
     * unknown, rather than every function failing to load for want of one.
     */
    static final MethodHandle ffw_audio_duration_us =
            optional("ffw_audio_duration_us", FunctionDescriptor.of(JAVA_LONG, ADDRESS));
    static final MethodHandle ffw_audio_play = h("ffw_audio_play", FunctionDescriptor.of(JAVA_INT, ADDRESS));
    static final MethodHandle ffw_audio_pause = h("ffw_audio_pause", FunctionDescriptor.of(JAVA_INT, ADDRESS));
    static final MethodHandle ffw_audio_seek =
            h("ffw_audio_seek", FunctionDescriptor.of(JAVA_INT, ADDRESS, JAVA_LONG));
    static final MethodHandle ffw_audio_volume =
            h("ffw_audio_volume", FunctionDescriptor.ofVoid(ADDRESS, JAVA_FLOAT));
    static final MethodHandle ffw_audio_compression =
            h("ffw_audio_compression", FunctionDescriptor.ofVoid(ADDRESS, JAVA_FLOAT));
    static final MethodHandle ffw_audio_heard =
            h("ffw_audio_heard", FunctionDescriptor.of(JAVA_INT, ADDRESS, ADDRESS, JAVA_INT));
    static final MethodHandle ffw_audio_clock_us = h("ffw_audio_clock_us", FunctionDescriptor.of(JAVA_LONG, ADDRESS));
    static final MethodHandle ffw_audio_ended = h("ffw_audio_ended", FunctionDescriptor.of(JAVA_INT, ADDRESS));
    static final MethodHandle ffw_audio_close = h("ffw_audio_close", FunctionDescriptor.ofVoid(ADDRESS));

    static final MethodHandle ffw_last_error = h("ffw_last_error", FunctionDescriptor.of(ADDRESS));

    private static MethodHandle h(String name, FunctionDescriptor desc) {
        return LINKER.downcallHandle(
                LOOKUP.find(name).orElseThrow(() -> new VideoException("symbol not found: " + name)),
                desc);
    }

    /** A function newer than some natives may be: its handle, or null where they do not have it. */
    private static MethodHandle optional(String name, FunctionDescriptor desc) {
        return LOOKUP.find(name).map(symbol -> LINKER.downcallHandle(symbol, desc)).orElse(null);
    }

    private CApi() {
    }
}
