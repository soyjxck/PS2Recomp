#pragma once

#include "runtime/gs/gs_backend.h"
#include "runtime/gs/gs_texture_page_cache.h"

#include <algorithm>
#include <array>
#include <memory>
#include <mutex>
#include <unordered_map>
#include <vector>

namespace GSMem
{
    struct SurfaceLayout;
}

namespace GSGpu
{
    struct Pipeline;
}

// A depth held or interpolated as a number (GSVertex::z is a double, which
// holds all 32 bits of a Z; a float does not), as the GS's 32 bits. Past
// either end it is that end. A cast alone leaves that to the processor: one
// saturates, another answers 0 for 2^32. The largest Z there is, sent packed,
// was once stored through a float and so became 2^32: a sprite at it then
// passed its depth test everywhere on arm64 and nowhere on x86. (Without a
// branch, for the triangle's lanes; in this order something that is not a
// number is 0.)
inline uint32_t gsDepthBits(double z)
{
    return static_cast<uint32_t>(std::min(4294967295.0, std::max(0.0, z)));
}

class GSCpuBackend final : public GSRasterBackend
{
public:
    GSCpuBackend();

    void Initialize(uint8_t *vram, uint32_t vramSize) override;
    void Reset() override;

    void Submit(const GSPrimitiveBatch &batch) override;
    void LoadClut(const GSTex0Reg &tex0, const GSTexClutReg &texclut) override;
    void BeginTransfer(const GSTransferCommand &command) override;
    void UploadImage(const uint8_t *data, uint32_t sizeBytes) override;

    void Flush() override;
    void TextureFlush() override;
    void Sync(GSSyncReason reason) override;
    PresentationFrame Present(const GSPresentationRequest &request) override;

    bool ClearFramebuffer(const GSContext &context, uint32_t rgba) override;
    uint32_t ConsumeLocalToHostBytes(uint8_t *dst, uint32_t maxBytes) override;

    uint32_t ReadVram(uint32_t psm, uint32_t base, uint32_t bw, uint32_t x, uint32_t y) const override;
    void WriteVram(uint32_t psm, uint32_t base, uint32_t bw, uint32_t x, uint32_t y, uint32_t value) override;
    void SnapshotVram(std::vector<uint8_t> &out) const override;
    GSTransferSnapshot GetTransferSnapshot() const override;

private:
    void ResetUnlocked();
    void LoadClutUnlocked(const GSTex0Reg &tex0, const GSTexClutReg &texclut);
    uint32_t ReadVramUnlocked(uint32_t psm, uint32_t base, uint32_t bw, uint32_t x, uint32_t y) const;
    uint32_t ReadTextureVramUnlocked(uint32_t psm, uint32_t base, uint32_t bw, uint32_t x, uint32_t y);
    void WriteVramUnlocked(uint32_t psm, uint32_t base, uint32_t bw, uint32_t x, uint32_t y, uint32_t value);

    // gs_cpu_raster.cpp: the same pixels as DrawTriangle/DrawSprite from a
    // pipeline resolved once per primitive. Return false to fall back.
    struct FastPipeline;
    // An uploaded image as RGBA, keyed by what was uploaded rather than where
    // (see DecodedTextureFor). It is decoded once and never again, so nothing
    // has to wait for the primitives that use it.
    struct DecodedTexture
    {
        uint64_t lastUsed = 0;
        int width = 0;  // of a row: the texture's
        int height = 0; // rows it has: the image's
        std::vector<uint32_t> pixels; // RGBA, row major
        uint32_t gpuTexture = 0; // the same as a texture of the graphics card's, once it has drawn with it
        uint8_t gpuMaxAlpha = 0; // ...and the largest alpha in it
    };
    struct PreparedPrimitive;
    // What a Rasterise call covered, for PS2X_GS_STATS.
    struct RasterTally
    {
        uint64_t pixels = 0, rows = 0, blocks = 0;
    };
    struct RasterQueue;
    struct RasterQueueDeleter
    {
        void operator()(RasterQueue *queue) const;
    };
    static bool UseReferenceRasteriser();
    enum class FastKind
    {
        Triangle,
        Sprite,
        Line,
    };
    bool DrawFast(const GSPrimitiveBatch &batch, FastKind kind);
    // ps2x::setFlatLayer: the primitive made narrower (m_flatBatch), if it
    // is of that layer.
    bool NarrowFlat(const GSPrimitiveBatch &batch);
    // The vertical blank the frame being presented is of: what NarrowFlat
    // remembers from one frame to the next is forgotten by it.
    static void NoteFlatFrame(uint64_t vsyncTick);
    bool PrepareTriangle(const GSPrimitiveBatch &batch, PreparedPrimitive &primitive);
    bool PrepareSprite(const GSPrimitiveBatch &batch, PreparedPrimitive &primitive);
    bool PrepareLine(const GSPrimitiveBatch &batch, PreparedPrimitive &primitive);
    static void Rasterise(const PreparedPrimitive &primitive, int yFirst, int yLast);
    static void RasteriseRows(const PreparedPrimitive &primitive, int yFirst, int yLast, RasterTally *tally);
    static void RasteriseRowsScalar(const PreparedPrimitive &primitive, int yFirst, int yLast, RasterTally *tally);
    // Draw what is queued: all of it, or only if it involves these pixels of
    // a surface (anything that reads or writes VRAM outside the queue asks).
    void FlushPrimitives(const char *why = "sync");
    void SubmitPrimitives();
    void QueueImage(const GSMem::SurfaceLayout &layout, uint8_t dpsm, uint32_t streamBits, uint32_t dsax, uint32_t dsay,
                    uint32_t rrw, uint32_t rrh, const uint8_t *data, size_t bytes);
    static uint32_t StoreImagePixels(uint8_t *vram, const GSMem::SurfaceLayout &layout, uint8_t dpsm, uint32_t streamBits,
                                     uint32_t dsax, uint32_t dsay, uint32_t rrw, uint32_t pixel, uint32_t endPixel,
                                     const uint8_t *data, size_t sizeBytes, uint32_t streamPixel);
    uint64_t LastBatchTouching(const GSMem::SurfaceLayout &layout, int x0, int y0, int x1, int y1, bool writes, const char *why);
    void WaitForBatch(uint64_t batch);
    void SubmitPrimitivesWriting(const GSMem::SurfaceLayout &layout, int x0, int y0, int x1, int y1, const char *why);
    void FlushPrimitivesTouching(const GSMem::SurfaceLayout &layout, int x0, int y0, int x1, int y1, bool writes,
                                 const char *why = "upload");
    bool HasQueuedPrimitives() const;
    const DecodedTexture *DecodedTextureFor(FastPipeline &pipeline);
    const DecodedTexture *DecodedFromBlocks(FastPipeline &pipeline, bool &decodedNow);
    const DecodedTexture *BlocksCopy(FastPipeline &pipeline, int x0, int y0, int x1, int y1, bool &decodedNow, uint32_t mostDecodes = 0);
    uint64_t BlocksKey(const GSMem::SurfaceLayout &layout, int x0, int y0, int x1, int y1) const;
    void ForgetOldDecodedTextures();
    uint64_t ConversionKey(const FastPipeline &pipeline);
    const uint32_t *ClutSnapshotFor(FastPipeline &pipeline);
    bool PagesWrittenSince(const GSMem::SurfaceLayout &layout, int x0, int y0, int x1, int y1, uint64_t serial) const;

    // Texture cache bookkeeping: every writer says which VRAM pages it touched.
    static constexpr uint32_t kVramPages = 512u;
    // `inVram` false: drawn by the graphics card alone (see m_cardOnly).
    void MarkWritten(const GSMem::SurfaceLayout &layout, int x0, int y0, int x1, int y1, bool inVram = true);
    // `content`: a number for the whole image (its hash, with what places
    // its pixels), 0 when only part of it is being stored. `everyBit`: the
    // image has all the bits of the pixels it writes.
    void MarkUploaded(const GSMem::SurfaceLayout &layout, int x0, int y0, int x1, int y1, uint64_t content = 0,
                      bool everyBit = false);
    void NoteBlocksOfPieces(const GSMem::SurfaceLayout &layout, int x0, int y0, int x1, int y1, uint64_t content);
    bool DrawnSince(const GSMem::SurfaceLayout &layout, int x0, int y0, int x1, int y1, uint64_t serial) const;
    bool UploadedSince(const GSMem::SurfaceLayout &layout, int x0, int y0, int x1, int y1, uint64_t serial) const;
    void MarkAllWritten();

    void DrawPrimitive(const GSPrimitiveBatch &batch);
    void DrawSprite(const GSPrimitiveBatch &batch);
    void DrawTriangle(const GSPrimitiveBatch &batch);
    void DrawLine(const GSPrimitiveBatch &batch);
    void WritePixel(const GSDrawState &state, int x, int y, int z, uint8_t r, uint8_t g, uint8_t b, uint8_t a, uint8_t fog);
    uint32_t SampleTexture(const GSDrawState &state, float s, float t, float q, uint16_t u, uint16_t v);
    uint32_t LookupCLUT(const GSDrawState &state, uint8_t index, uint8_t cpsm, uint8_t csm, uint8_t csa, uint8_t sourcePsm);

    void PerformLocalToLocalTransfer();
    void PerformLocalToHostTransfer();
    PresentationFrame PresentFromLocalMemory(const GSPresentationRequest &request);
    void SnapshotFrames(const GSFrameReg *frames, const uint32_t *heights, const bool *baseIsPages, size_t count,
                        std::vector<uint8_t> &out);
    bool CopyFrameToHostRgba(const GSFrameReg &frame,
                             uint32_t width,
                             uint32_t height,
                             std::vector<uint8_t> &outPixels,
                             bool preserveAlpha,
                             bool useLocalMemoryLayout,
                             bool frameBaseIsPages,
                             uint32_t sourceOriginX,
                             uint32_t sourceOriginY) const;

    using WriteVramFunc = void (*)(uint8_t *, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t);
    using ReadVramFunc = uint32_t (*)(uint8_t *, uint32_t, uint32_t, uint32_t, uint32_t);

    static constexpr size_t kPsmHandlerCount = 1u << 6u;
    mutable std::mutex m_mutex;
    uint8_t *m_vram = nullptr;
    uint32_t m_vramSize = 0;
    std::array<ReadVramFunc, kPsmHandlerCount> m_readVramFuncs{};
    std::array<WriteVramFunc, kPsmHandlerCount> m_writeVramFuncs{};
    std::array<uint16_t, 512> m_clut{};
    std::array<uint32_t, 2> m_clutCbp{};
    // CLUT entries converted to RGBA for the fast paths, filled on first use.
    // A stamp other than m_fastClutKey marks an entry stale.
    // What each sixteen-entry stretch of the CLUT buffer was last loaded with
    // (the load's parameters) and when (m_writeSerial).
    struct ClutHeld
    {
        uint64_t key = 0;
        uint64_t serial = 0;
    };
    std::array<ClutHeld, 32> m_clutHeld{};
    uint64_t m_clutLoads = 0;
    uint64_t m_fastClutLoad = ~0ull;
    uint64_t m_fastClutConversion = ~0ull;
    uint32_t m_fastClutKey = 1;
    std::array<uint32_t, 256> m_fastClut{};
    std::array<uint32_t, 256> m_fastClutStamp{};
    uint64_t m_writeSerial = 1;
    std::array<uint64_t, kVramPages> m_pageSerial{};     // last write of any kind
    std::array<uint64_t, kVramPages> m_pageDrawSerial{}; // ...other than an image transfer
    std::array<uint64_t, kVramPages> m_pageVramDrawSerial{}; // ...and into VRAM itself, not on the graphics card alone
    // Image transfers, by 256-byte block.
    std::array<uint64_t, 16384> m_blockUploadSerial{};
    uint64_t m_lastUploadSerial = 0;
    // What the transfers left in each block, as a number that comes out the
    // same whenever the same images are stored the same way (0: not known).
    // It stands for the block's bytes while nothing has been drawn there
    // since (see BlocksKey).
    std::array<uint64_t, 16384> m_blockContent{};
    // The blocks of a texture as one number, by where and how the texture
    // is looked at, and when that was worked out.
    struct BlocksView
    {
        uint64_t key = 0; // 0: not all of it is uploaded images
        uint64_t serial = 0;
        uint64_t epoch = 0;   // m_watchEpoch when its pages were last looked at
        uint32_t decodes = 0; // copies made of it: how often it was something new
    };
    std::unordered_map<uint64_t, BlocksView> m_blocksViews;
    // Looking a texture's copy up is asking whether any of its pages has
    // been written since, page by page, for every primitive. Most primitives
    // have the texture of the one before and nothing was written to it in
    // between. So the pages a copy was found good for are watched: a write
    // to one of them starts a new epoch (and stops watching it), and what
    // was found in this epoch is still good without a look at any page.
    std::array<uint8_t, kVramPages> m_pageWatched{};
    uint64_t m_watchEpoch = 1;
    void WatchPages(const GSMem::SurfaceLayout &layout, int x0, int y0, int x1, int y1);
    void PageWritten(uint32_t page)
    {
        if (m_pageWatched[page] != 0u)
        {
            m_pageWatched[page] = 0u;
            ++m_watchEpoch;
        }
    }
    // The last few textures a copy was found for, with the texels the copy
    // has: the answer for the next primitive that samples inside them.
    struct LastTexture
    {
        uint64_t view = 0;       // base, width, format and size
        uint64_t conversion = 0; // ConversionKey
        uint64_t epoch = 0;      // m_watchEpoch it was found in
        uint64_t forgotten = 0;  // m_copiesForgotten then
        DecodedTexture *copy = nullptr;
        int u0 = 0, v0 = 0, u1 = -1, v1 = -1;
        int originU = 0, originV = 0;
        bool blocks = false;
    };
    std::array<LastTexture, 8> m_lastTextures{};
    uint32_t m_lastTextureNext = 0;
    uint64_t m_copiesForgotten = 0; // goes up whenever copies are dropped
    // An image that arrives in pieces: the pieces so far as one number.
    uint64_t m_piecesHash = 0;
    bool m_piecesFromStart = false;
    // The last image each host-to-local transfer wrote, to recognise one
    // that would write what VRAM already holds.
    struct UploadRecord
    {
        uint64_t hash = 0;
        uint64_t bytes = 0;
        uint64_t rect = 0;   // position and size
        uint64_t target = 0; // base, width and format
        uint64_t serial = 0; // m_writeSerial once it was written
        uint64_t checkedUpload = 0; // m_lastUploadSerial when its blocks were last found untouched
        // The image itself when it is small enough to be a CLUT, so that
        // loading the CLUT need not wait for it to reach VRAM.
        std::vector<uint8_t> pixels;
    };
    std::unordered_map<uint64_t, UploadRecord> m_uploads;
    // The latest whole image written at each base pointer, from (0, 0).
    std::unordered_map<uint64_t, UploadRecord> m_uploadAt;
    // A CLUT that is not an image of its own but lies inside a larger one
    // (a page of textures sent whole, with their CLUTs in it): where such
    // CLUTs have been loaded from, and for each its texels as the last whole
    // image that covered it brought them, taken from that image's data as
    // it was sent. Loading the CLUT then need not wait for the image to
    // reach VRAM, as it need not for a CLUT sent by itself.
    struct ClutPlace
    {
        uint64_t key = 0; // base, format, 16 or 256 entries
        uint32_t cbp = 0;
        uint8_t cpsm = 0;
        bool fourBit = false;
        uint8_t blockCount = 0;
        std::array<uint16_t, 4> blocks{}; // the blocks its texels are in
        bool have = false;  // until an upload changes some of its texels
        UploadRecord image; // 16 texels wide; `serial` is when it was taken
    };
    std::vector<ClutPlace> m_clutPlaces;
    std::array<uint8_t, 16384> m_blockHasClutPlace{};
    // From MarkUploaded: the blocks of such places the image has a part in,
    // and the pixel of the image each starts at (which may lie outside it).
    struct ClutBlockHit
    {
        uint16_t block = 0;
        int x = 0, y = 0;
    };
    std::vector<ClutBlockHit> m_clutBlocksHit;
    uint32_t m_clutPlacesUnfilled = 0; // places that do not have their texels
    ClutPlace *ClutPlaceFor(const GSTex0Reg &tex0, bool fourBit);
    void NoteClutBlocksIn(const GSMem::SurfaceLayout &layout, int x0, int y0, int x1, int y1);
    void TakeClutsFrom(const GSMem::SurfaceLayout &layout, uint32_t dpsm, uint32_t streamBits, int left, int top, int right, int bottom,
                       const uint8_t *data, size_t bytes, bool stored);
    std::unordered_map<uint64_t, std::unique_ptr<std::array<uint32_t, 256>>> m_clutSnapshots;
    uint64_t m_clutHashLoad = ~0ull; // m_clutLoads the hash below is of
    uint64_t m_clutHash = 0;
    uint64_t m_decodedBytes = 0;
    std::unordered_map<uint64_t, DecodedTexture> m_decodedTextures;
    uint64_t m_decodedUseClock = 0;
    std::unique_ptr<RasterQueue, RasterQueueDeleter> m_rasterQueue;
    GSMem::TexturePageCache m_texturePageCache;

    // Set while presenting from a snapshot that lacks the context frames.
    bool m_presentWantsContextFrames = false;

    // A larger copy of the frame and depth buffers, drawn alongside VRAM
    // and shown in its place. Two things use it:
    //
    // - A higher internal resolution (display.resolution in the settings
    //   file, PS2X_GS_SCALE): everything is drawn m_scale times as large.
    // - A display buffer the game fills a field at a time (m_fieldFbp). A
    //   game made for an interlaced television may draw each frame whole
    //   and then squeeze it into a buffer half as high, a different half
    //   of its lines each field, which is what the display shows. Shown
    //   field after field on a screen that is not interlaced that is half
    //   the detail, and it shakes. Whatever is drawn into such a buffer is
    //   drawn twice as tall as well, so the copy holds the whole frame the
    //   field was made of, and what the game then draws over the field
    //   (its subtitles).
    //
    // Every primitive the fast paths draw into a surface with a copy is
    // drawn a second time, scaled, into m_shadow (see DrawFast). VRAM
    // itself is drawn as ever, so whatever reads it (a texture taken from
    // the frame buffer, a transfer back to the game) sees what it always
    // did.
    //
    // The shadow is laid out like VRAM with room for the largest copy of
    // every page: a surface's base page is multiplied by that and its
    // width in pages by the scale across, and the same page table then
    // places the pixels (see ShadowLayout). A page of it is good while the
    // last thing written to the VRAM page was a primitive drawn into both;
    // anything else that writes the page (an image, a clear, a move, the
    // reference rasteriser) leaves m_pageSerial ahead of m_shadowSerial,
    // and the page is filled from VRAM again, each pixel repeated, before
    // it is next drawn into or shown.
    struct SurfaceScale
    {
        int x = 1, y = 1;
        bool larger() const { return x > 1 || y > 1; }
    };
    int m_scale = 0; // 0 until the first primitive asks
    uint32_t m_fieldFbp = ~0u, m_fieldFbw = 0; // from Present
    std::unique_ptr<uint8_t[]> m_shadow;
    uint32_t m_shadowMask = 0;
    std::array<uint64_t, kVramPages> m_shadowSerial{};
    std::array<uint64_t, kVramPages> m_shadowKey{}; // which surface the page was filled as, and how large
    static int ScaleSetting();
    static bool WholeFramesSetting();
    SurfaceScale ScaleOf(uint32_t fbp, uint32_t fbw) const;
    GSMem::SurfaceLayout ShadowLayout(const GSMem::SurfaceLayout &layout, SurfaceScale scale) const;
    bool ShadowStale(const GSMem::SurfaceLayout &layout, SurfaceScale scale, int x0, int y0, int x1, int y1) const;
    void FillShadow(const GSMem::SurfaceLayout &layout, SurfaceScale scale, int x0, int y0, int x1, int y1);
    void MarkShadowDrawn(const GSMem::SurfaceLayout &layout, SurfaceScale scale, int x0, int y0, int x1, int y1);
    void ScaleUp(PreparedPrimitive &primitive, SurfaceScale scale) const;
    bool PrepareBlit(PreparedPrimitive &scaled, const GSContext &context);
    static void BlitRows(const PreparedPrimitive &primitive, int yFirst, int yLast);
    bool CopyScaledFrame(const GSFrameReg &frame, SurfaceScale scale, uint32_t originX, uint32_t originY, uint32_t width, uint32_t height,
                         std::vector<uint8_t> &outPixels);
    bool PageGood(uint32_t page, uint64_t key);
    bool PagesStale(const GSMem::SurfaceLayout &layout, uint64_t key, int x0, int y0, int x1, int y1);
    void MarkPages(const GSMem::SurfaceLayout &layout, uint64_t key, int x0, int y0, int x1, int y1);

    // The larger copy kept by the graphics card (display.renderer in the
    // settings file, PS2X_GS_RENDERER) rather than in m_shadow, and drawn
    // by it: gs_cpu_raster_gpu.inl. The pages are accounted for in the same
    // way, with m_shadowSerial and m_shadowKey; a surface of the card's
    // stands for each frame or depth buffer where the shadow has room for
    // every page. `depthKind` is -1 for a frame buffer.
    struct GpuState;
    struct GpuStateDeleter
    {
        void operator()(GpuState *state) const;
    };
    std::unique_ptr<GpuState, GpuStateDeleter> m_gpu;
    bool m_gpuAsked = false;
    // With display.renderer = gpu the card draws alone: a primitive it
    // draws is not drawn into VRAM at all, and the pages it wrote are VRAM's
    // to catch up on (m_cardAhead) should anything read them there: a
    // texture in a format the card's surface is no use for, a transfer, a
    // primitive only the software path can draw. GpuDownload brings them.
    // (display.renderer = hybrid keeps both drawing, as a check.)
    bool m_cardOnly = false;
    // GpuShuffle: the sprite being drawn is a piece of a channel shuffle, and
    // which halves it reads and writes (GSGpu::Pipeline::shuffle).
    uint8_t m_shuffle = 0;
    // NarrowFlat: the primitive being drawn is one of its sprites, and the
    // run of primitives at one depth it last saw (where it narrows them about).
    bool m_flatSprite = false;
    GSPrimitiveBatch m_flatBatch;
    struct
    {
        bool set = false;
        double depth = 0.0;
        float about = 0.0f;
    } m_flatRun;
    // And the cluster it is in the middle of: what its pieces cover so far
    // and the side of the frame they keep to.
    struct FlatCluster
    {
        bool set = false;
        float x0 = 0.0f, y0 = 0.0f, x1 = 0.0f, y1 = 0.0f;
        float about = 0.0f;
    };
    FlatCluster m_flatCluster, m_flatText;
    // FlatLayer::pictures: the clusters and the runs of text there have
    // been of late, with the vertical blank each was drawn in, for text to
    // find a picture drawn some clusters before it and a picture the text
    // it was in the frame before.
    struct FlatSeen
    {
        FlatCluster box;
        float line = 0.0f; // of a text: how tall its letters are
        uint64_t tick = 0;
    };
    std::array<FlatSeen, 16> m_flatClusters{}, m_flatTexts{};
    uint32_t m_flatClustersAt = 0, m_flatTextsAt = 0;
    float m_flatLine = 0.0f; // m_flatText's letters
    // FlatLayer::screens: what each layer (the pieces at one depth) covers
    // in the two vertical blanks from m_flatCoverFrom on, and how much of
    // the scene was drawn in them; the depths of the layers that covered
    // the whole frame over a scene in the two before.
    struct FlatCover
    {
        double depth = 0.0;
        float x0 = 0.0f, y0 = 0.0f, x1 = 0.0f, y1 = 0.0f;
        bool whole = false;
    };
    std::array<FlatCover, 16> m_flatCovers{};
    uint32_t m_flatCoverCount = 0;
    uint64_t m_flatCoverFrom = 0;
    uint32_t m_flatSceneDraws = 0;
    std::array<double, 4> m_flatWhole{};
    uint32_t m_flatWholeCount = 0;
    std::array<uint8_t, kVramPages> m_cardAhead{};
    // The last image transfer that stored anything in each page, and what
    // kind of pixels it was (GpuAdopt).
    std::array<uint64_t, kVramPages> m_pageUploadSerial{};
    std::array<uint32_t, kVramPages> m_pageUploadShape{};
    void NoteUploadShape(const GSMem::SurfaceLayout &layout, uint32_t block);
    uint32_t m_cardAheadCount = 0;
    void SetCardAhead(const GSMem::SurfaceLayout &layout, int x0, int y0, int x1, int y1);
    void GpuAdopt(const GSMem::SurfaceLayout &layout, uint64_t key, int depthKind, int x0, int y0, int x1, int y1, bool overwritten);
    void GpuDownload(const GSMem::SurfaceLayout &layout, int x0, int y0, int x1, int y1, int why, uint64_t exceptKey = 0,
                     bool sameShapeOnly = false);
    void GpuDownloadAll();
    bool GpuDownloadFrames(const GSFrameReg *frames, const uint32_t *heights, const bool *baseIsPages, size_t count);
    void GpuDownloadPages(std::vector<uint32_t> &pages);
    void GpuUploading(const GSMem::SurfaceLayout &layout, int x0, int y0, int x1, int y1);
    // An image sent over pages the card alone has drawn in is not stored
    // when VRAM still holds its bytes (the card's drawing never reached
    // them), and the pages stay the card's. Which 32-bit words of each
    // block such an image covered, and when: what is brought back from the
    // card later leaves those words as VRAM has them, unless the card has
    // drawn in the page again since (m_pageDrawSerial).
    std::array<uint64_t, 16384> m_blockKeptWords{};
    std::array<uint64_t, 16384> m_blockKeptSerial{};
    void GpuKeepImage(const GSMem::SurfaceLayout &layout, int x0, int y0, int x1, int y1);
    // FlushPrimitives for whoever is about to read or write VRAM anywhere.
    void FlushForVram(const char *why);
    static bool GpuSetting();
    static bool GpuOnlySetting();
    bool GpuReady();
    uint64_t GpuKey(const GSMem::SurfaceLayout &layout, SurfaceScale scale, int depthKind) const;
    uint32_t GpuSurface(const GSMem::SurfaceLayout &layout, SurfaceScale scale, int depthKind, int rows);
    void GpuFill(const GSMem::SurfaceLayout &layout, SurfaceScale scale, int depthKind, int x0, int y0, int x1, int y1, bool overwritten);
    void GpuDraw(const GSPrimitiveBatch &batch, PreparedPrimitive &primitive, SurfaceScale scale);
    bool GpuShuffle(const GSPrimitiveBatch &batch, const PreparedPrimitive &primitive);
    void GpuTexture(PreparedPrimitive &primitive, const GSContext &context, GSGpu::Pipeline &state);
    void GpuTextureFromVram(FastPipeline &pipeline, GSGpu::Pipeline &state);
    void GpuForgetTexture(uint32_t texture);
    void GpuForgetTextures();
    void GpuFlush();
    void GpuCompare();
    bool GpuCopyFrame(const GSFrameReg &frame, SurfaceScale scale, uint32_t originX, uint32_t originY, uint32_t width, uint32_t height,
                      std::vector<uint8_t> &outPixels);

    GSTransferCommand m_transfer{};
    GSTransferSnapshot m_transferState{};
    std::vector<uint8_t> m_localToHostBuffer;
    size_t m_localToHostReadPos = 0;
};

// A GS on its own draws each primitive before the call that sent it returns:
// whoever holds its memory can look at it right away. The runtime, which
// reads that memory only through Sync and Present, names its GS's memory
// here to let the raster pool draw in the background (nullptr: no GS does).
void ps2xSetGsBackgroundDrawing(const uint8_t *vram);
// Whether the backend that draws into this VRAM is that one.
bool ps2xGsDrawsInBackground(const uint8_t *vram);
