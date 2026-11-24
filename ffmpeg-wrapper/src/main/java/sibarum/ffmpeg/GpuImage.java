package sibarum.ffmpeg;

/**
 * How to import one image a video decodes into on the GPU ({@link Video#describe}): what another process needs to make
 * an image of the same parameters on the same GPU and bind it to the very memory decoded into, which is Vulkan's rule for
 * an opaque handle, plus the image's timeline semaphore. Vulkan's own values throughout; the native header's
 * {@code FFW_GPU_*} numbers say which is which.
 *
 * <p>The handles are the decoding process's ({@code HANDLE}s on Windows, which the importer duplicates out of that
 * process; file descriptors elsewhere), and stay open there until the video is closed or the image's pool is no longer
 * used ({@link Video#gpuOldest}). Nothing here is checked: an importer in another process checks all of it against its
 * own device before it makes anything.
 *
 * @param format              the {@code VkFormat}: multi-planar, one image ({@code G8_B8R8_2PLANE_420_UNORM}, ...)
 * @param width               the image's extent: the coded size, at least the frame's
 * @param height              the image's extent
 * @param flags               its {@code VkImageCreateFlags}
 * @param usage               its {@code VkImageUsageFlags}
 * @param tiling              its {@code VkImageTiling}
 * @param layers              its array layers
 * @param families            the queue families it is shared among, concurrently when more than one
 * @param memoryBytes         the allocation's size
 * @param memoryType          the allocation's memory type index
 * @param dedicated           whether the allocation is the image's alone
 * @param memoryHandle        the decoding process's handle to the memory
 * @param semaphoreHandle     the decoding process's handle to the timeline semaphore
 * @param memoryHandleType    a {@code VkExternalMemoryHandleTypeFlagBits}: opaque Win32 or opaque fd
 * @param semaphoreHandleType a {@code VkExternalSemaphoreHandleTypeFlagBits}
 * @param codecOperation      the video profile's {@code videoCodecOperation}
 * @param chroma              its {@code chromaSubsampling}
 * @param lumaDepth           its {@code lumaBitDepth}
 * @param chromaDepth         its {@code chromaBitDepth}
 * @param usageHints          the profile's decode usage hints, or -1 when it chains none
 * @param codecProfile        H.264's and HEVC's {@code stdProfileIdc}, AV1's and VP9's {@code stdProfile}
 * @param codecDetail         H.264's {@code pictureLayout}, AV1's {@code filmGrainSupport}; 0 for the others
 */
public record GpuImage(int format, int width, int height, int flags, int usage, int tiling, int layers, int[] families,
                       long memoryBytes, int memoryType, boolean dedicated, long memoryHandle, long semaphoreHandle,
                       int memoryHandleType, int semaphoreHandleType, int codecOperation, int chroma, int lumaDepth,
                       int chromaDepth, int usageHints, int codecProfile, int codecDetail) {

    /** The numbers the native header lays out ({@code FFW_GPU_FIELDS}). */
    static final int FIELDS = 30;

    public GpuImage {
        families = families.clone();
    }

    @Override
    public int[] families() {
        return families.clone();
    }

    /** From the native header's numbers, in its order. */
    static GpuImage of(long[] f) {
        int count = (int) f[7];
        if (count < 1 || count > 8) {
            throw new VideoException("an image shared among " + count + " queue families");
        }
        int[] families = new int[count];
        for (int i = 0; i < count; i++) {
            families[i] = (int) f[8 + i];
        }
        return new GpuImage((int) f[0], (int) f[1], (int) f[2], (int) f[3], (int) f[4], (int) f[5], (int) f[6],
                families, f[16], (int) f[17], f[18] != 0, f[19], f[20], (int) f[21], (int) f[22], (int) f[23],
                (int) f[24], (int) f[25], (int) f[26], (int) f[27], (int) f[28], (int) f[29]);
    }
}
