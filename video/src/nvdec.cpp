#include "nvdec.hpp"
#include "av1_params.hpp"
#include "evq/surfaces.hpp"
#include "evq/context_source.hpp"
#include "evq/decode_limits.hpp"
#include <cstring>
#include <cstdio>
#include <dlfcn.h>
#include <string>
#include <vector>

namespace evq::video {
namespace {
using av1::require;

void check(CUresult status, const char* label) {
    if (status != CUDA_SUCCESS)
        throw std::runtime_error(std::string(label) + " failed with CUDA status " +
                                 std::to_string(status));
}

class Library {
    void* handle_;
public:
    explicit Library(const char* name) : handle_(dlopen(name, RTLD_NOW | RTLD_LOCAL)) {
        if (!handle_) throw std::runtime_error(dlerror());
    }
    Library(const Library&) = delete;
    Library& operator=(const Library&) = delete;
    ~Library() { dlclose(handle_); }
    void* handle() const noexcept { return handle_; }

    template<class T> T* get(const char* name) {
        auto symbol = dlsym(handle_, name);
        require(symbol != nullptr, name);
        return reinterpret_cast<T*>(symbol);
    }
};

struct Api {
    Library cuda{"libcuda.so.1"}, video{"libnvcuvid.so.1"};
    tcuDeviceGet* device = cuda.get<tcuDeviceGet>("cuDeviceGet");
    tcuCtxCreate_v2* create = cuda.get<tcuCtxCreate_v2>("cuCtxCreate_v2");
    tcuCtxDestroy_v2* destroy = cuda.get<tcuCtxDestroy_v2>("cuCtxDestroy_v2");
    tcuCtxPushCurrent_v2* push = cuda.get<tcuCtxPushCurrent_v2>("cuCtxPushCurrent_v2");
    tcuCtxPopCurrent_v2* pop = cuda.get<tcuCtxPopCurrent_v2>("cuCtxPopCurrent_v2");
    tcuMemcpy2D_v2* copy = cuda.get<tcuMemcpy2D_v2>("cuMemcpy2D_v2");
    // Not declared by older nv-codec-headers. The CUDA extension is optional.
    using Register = CUresult CUDAAPI(void*, std::size_t, unsigned);
    using Unregister = CUresult CUDAAPI(void*);
    Register* pin = reinterpret_cast<Register*>(dlsym(cuda.handle(), "cuMemHostRegister_v2"));
    Unregister* unpin = reinterpret_cast<Unregister*>(dlsym(cuda.handle(), "cuMemHostUnregister"));
    tcuvidGetDecoderCaps* caps =
        reinterpret_cast<tcuvidGetDecoderCaps*>(dlsym(video.handle(), "cuvidGetDecoderCaps"));
    tcuvidCtxLockCreate* create_lock = video.get<tcuvidCtxLockCreate>("cuvidCtxLockCreate");
    tcuvidCtxLockDestroy* free_lock = video.get<tcuvidCtxLockDestroy>("cuvidCtxLockDestroy");
    tcuvidCreateDecoder* allocate = video.get<tcuvidCreateDecoder>("cuvidCreateDecoder");
    tcuvidDestroyDecoder* release = video.get<tcuvidDestroyDecoder>("cuvidDestroyDecoder");
    tcuvidDecodePicture* decode = video.get<tcuvidDecodePicture>("cuvidDecodePicture");
    tcuvidMapVideoFrame64* map = video.get<tcuvidMapVideoFrame64>("cuvidMapVideoFrame64");
    tcuvidUnmapVideoFrame64* unmap = video.get<tcuvidUnmapVideoFrame64>("cuvidUnmapVideoFrame64");

    Api() { check(cuda.get<tcuInit>("cuInit")(0), "cuInit"); }
    static const Api& get() {
        static const Api api;
        return api;
    }
};

struct Binding {
    const Api& api;
    Binding(const Api& api, CUcontext context) : api(api) {
        check(api.push(context), "cuCtxPushCurrent");
    }
    Binding(const Binding&) = delete;
    Binding& operator=(const Binding&) = delete;
    ~Binding() {
        CUcontext previous{};
        api.pop(&previous);
    }
};

constexpr std::size_t max_tiles = 256;
constexpr std::size_t max_bytes = 4u << 20;
} // namespace

void Packet::validate() const {
    require(data && picture_bytes == sizeof(DXVA_PicParams_AV1) &&
            tile_count && tile_count <= max_tiles && bit_bytes && bit_bytes <= max_bytes,
            "invalid DXVA lengths");
    require(picture_bytes + tile_count * sizeof(DXVA_Tile_AV1) + bit_bytes <= capacity,
            "truncated DXVA packet");
}

struct Nvdec::Context {
    const Api& api = Api::get();
    CUvideoctxlock lock{};
    CUcontext context{};

    DecodeLimits limits{};

    explicit Context(int id, bool shared = false, bool query = false) {
        CUdevice ordinal{};
        check(api.device(&ordinal, id), "cuDeviceGet");
        check(api.create(&context, 0, ordinal), "cuCtxCreate");
        // Query while already current. Missing or incomplete information
        // simply leaves the first OPEN on the synchronous validation path.
        if (query && api.caps) {
            CUVIDDECODECAPS info{};
            info.eCodecType = cudaVideoCodec_AV1;
            info.eChromaFormat = cudaVideoChromaFormat_420;
            info.nBitDepthMinus8 = 0;
            if (api.caps(&info) == CUDA_SUCCESS && info.bIsSupported &&
                (info.nOutputFormatMask & (1u << cudaVideoSurfaceFormat_NV12))) {
                limits = {info.nMinWidth, info.nMinHeight, info.nMaxWidth,
                          info.nMaxHeight, info.nMaxMBCount};
                std::fprintf(stderr, "device=%d av1_nv12 min=%ux%u max=%ux%u blocks=%u\n",
                             id, limits.min_width, limits.min_height, limits.max_width,
                             limits.max_height, limits.max_blocks);
            }
        }
        CUcontext popped{};
        const auto rc = api.pop(&popped);
        if (rc != CUDA_SUCCESS || popped != context) {
            api.destroy(context);
            throw std::runtime_error("could not detach CUDA context");
        }
        if (shared) {
            const auto result = api.create_lock(&lock, context);
            if (result != CUDA_SUCCESS) {
                api.destroy(context);
                check(result, "cuvidCtxLockCreate");
            }
        }
    }
    ~Context() {
        if (lock) api.free_lock(lock);
        api.destroy(context);
    }
};

struct Nvdec::Impl {
    std::shared_ptr<Context> gpu;
    const Api& api;
    CUvideodecoder decoder{};
    Av1Stream stream{};
    Av1Surfaces mapping;
    std::array<int, av1::surface_count> hints{};
    std::array<unsigned, 2 * max_tiles> offsets{};
    std::vector<std::uint8_t> payload;

    explicit Impl(std::shared_ptr<Context> device) : gpu(std::move(device)), api(gpu->api) {}
    ~Impl() {
        if (!decoder) return;
        if (api.push(gpu->context) == CUDA_SUCCESS) {
            api.release(decoder);
            CUcontext popped{};
            api.pop(&popped);
        }
    }

    // Snapshot each tile once, including offsets, before calling the driver.
    // Never hold an address into the guest input while decoding or mapping.
    void read_tiles(Packet packet, const DXVA_PicParams_AV1& p, CUVIDPICPARAMS& picture) {
        require(packet.tile_count == unsigned(p.tiles.rows * p.tiles.cols), "invalid tile count");
        const auto blocks = packet.data + packet.picture_bytes;
        const auto input = blocks + packet.tile_count * sizeof(DXVA_Tile_AV1);
        payload.clear();
        payload.reserve(packet.bit_bytes);
        for (unsigned i = 0; i < packet.tile_count; ++i) {
            DXVA_Tile_AV1 tile{};
            std::memcpy(&tile, blocks + i * sizeof(tile), sizeof(tile));
            require(tile.DataOffset <= packet.bit_bytes && tile.DataSize &&
                    tile.DataSize <= packet.bit_bytes - tile.DataOffset &&
                    tile.DataSize <= packet.bit_bytes - payload.size(), "invalid tile span");
            require(tile.row == i / p.tiles.cols && tile.column == i % p.tiles.cols &&
                    tile.anchor_frame == 0xff, "unexpected tile position");
            offsets[2*i] = static_cast<unsigned>(payload.size());
            payload.insert(payload.end(), input + tile.DataOffset,
                           input + tile.DataOffset + tile.DataSize);
            offsets[2*i+1] = static_cast<unsigned>(payload.size());
        }
        picture.nNumSlices = packet.tile_count;
        picture.pSliceDataOffsets = offsets.data();
        picture.nBitstreamDataLen = static_cast<unsigned>(payload.size());
        picture.pBitstreamData = payload.data();
    }
};

Nvdec::Nvdec() : Nvdec(std::make_shared<Context>(0)) {}
Nvdec::Nvdec(std::shared_ptr<Context> gpu) : impl_(std::make_unique<Impl>(std::move(gpu))) {}

bool Nvdec::supported(const Nvdec& idle, const Av1Stream& key) noexcept {
    return key.output() && idle.impl_->gpu->limits.permits(key.width, key.height);
}

std::function<std::unique_ptr<Nvdec>()> Nvdec::factory(bool shared, int ordinal, bool query) {
    auto source = context_source<Context>(shared, [ordinal, shared, query] {
        return std::make_shared<Context>(ordinal, shared, query);
    });
    return [source] { return std::unique_ptr<Nvdec>(new Nvdec(source())); };
}
Nvdec::~Nvdec() = default;

void Nvdec::prepare(Av1Stream stream) {
    auto& d = *impl_;
    require(!d.decoder && stream.output(), "decoder already active or unsupported layout");
    Binding scope(d.api, d.gpu->context);
    CUVIDDECODECREATEINFO config{};
    config.ulWidth = config.ulMaxWidth = config.ulTargetWidth = stream.width;
    config.ulHeight = config.ulMaxHeight = config.ulTargetHeight = stream.height;
    config.CodecType = cudaVideoCodec_AV1;
    config.ChromaFormat = cudaVideoChromaFormat_420;
    config.OutputFormat = cudaVideoSurfaceFormat_NV12;
    config.DeinterlaceMode = cudaVideoDeinterlaceMode_Weave;
    config.ulNumDecodeSurfaces = stream.compact ? Av1Surfaces::count : av1::surface_count;
    config.ulNumOutputSurfaces = 1;
    // Bind the context to this thread for the sink. Leave synchronization
    // of the decoder's CUDA work to the CUVID context lock, without holding
    // a process-wide mutex over a blocking map or a host transfer.
    config.vidLock = d.gpu->lock;
    config.ulCreationFlags = cudaVideoCreate_PreferCUVID;
    config.display_area.right = config.target_rect.right = static_cast<short>(stream.width);
    config.display_area.bottom = config.target_rect.bottom = static_cast<short>(stream.height);
    check(d.api.allocate(&d.decoder, &config), "cuvidCreateDecoder");
    d.stream = stream;
    d.hints.fill(-1);
    d.mapping = Av1Surfaces{};
}

void Nvdec::clear() {
    auto& d = *impl_;
    if (!d.decoder) return;
    Binding scope(d.api, d.gpu->context);
    check(d.api.release(std::exchange(d.decoder, nullptr)), "cuvidDestroyDecoder");
    d.stream = {};
    d.payload.clear();
    d.hints.fill(-1);
    d.mapping = Av1Surfaces{};
}

std::unique_ptr<Nvdec::Registration> Nvdec::try_register(HostView view, PageBudget& budget) {
    auto& d = *impl_;
    if (!d.decoder || !d.api.pin || !d.api.unpin) return {};
    auto charge = budget.take(view, d.stream.output()->bytes);
    if (!charge) return {};
    auto region = std::unique_ptr<Registration>(new Registration(d.gpu, std::move(*charge)));
    Binding scope(d.api, d.gpu->context);
    const auto status = d.api.pin(view.data, region->bytes(), 0);
    if (status != CUDA_SUCCESS) {
        // Some file-backed mappings cannot be page-locked. Keep the same
        // synchronous output path and make no further attempts this session.
        std::fprintf(stderr, "optional registration skipped cuda=%d\n", int(status));
        return {};
    }
    region->base_ = view.data;
    return region;
}

Nvdec::Registration::~Registration() {
    if (!base_) return;
    const auto& api = gpu_->api;
    auto status = api.push(gpu_->context);
    if (status == CUDA_SUCCESS) {
        status = api.unpin(base_);
        CUcontext popped{};
        api.pop(&popped);
    }
    if (status != CUDA_SUCCESS) {
        charge_.forfeit();
        std::fprintf(stderr, "could not unregister output cuda=%d\n", int(status));
    }
}

void Nvdec::decode(Packet packet, Nv12Sink& sink) {
    auto& d = *impl_;
    packet.validate();
    DXVA_PicParams_AV1 p{};
    std::memcpy(&p, packet.data, sizeof(p));
    require(d.decoder && p.width == d.stream.width && p.height == d.stream.height,
            "coded extent differs from OPEN");
    auto next = d.mapping;
    if (d.stream.compact) {
        Av1Surfaces::References refs{};
        std::copy_n(p.RefFrameMapTextureIndex, refs.size(), refs.begin());
        const auto map = next.assign(p.CurrPicTextureIndex, refs);
        p.CurrPicTextureIndex = map.current;
        std::copy(map.refs.begin(), map.refs.end(), p.RefFrameMapTextureIndex);
    }
    auto picture = av1::translate(p, d.hints);
    d.read_tiles(packet, p, picture);
    Binding scope(d.api, d.gpu->context);
    check(d.api.decode(d.decoder, &picture), "cuvidDecodePicture");
    d.mapping = next;
    d.hints[p.CurrPicTextureIndex] = p.order_hint;

    CUVIDPROCPARAMS params{};
    params.progressive_frame = 1;
    unsigned long long address{};
    unsigned pitch{};
    check(d.api.map(d.decoder, p.CurrPicTextureIndex, &address, &pitch, &params),
          "cuvidMapVideoFrame");
    try {
        require(address && pitch >= d.stream.width, "invalid NVDEC pitch");
        sink.consume({address, pitch, *d.stream.output(), d.api.copy});
    } catch (...) {
        d.api.unmap(d.decoder, address);
        throw;
    }
    check(d.api.unmap(d.decoder, address), "cuvidUnmapVideoFrame");
}

void Download::consume(const MappedNv12& source) {
    writer_.write(source.frame, target_, [&](std::uint8_t* dst, const FrameLayout& f) {
        CUDA_MEMCPY2D transfer{};
        transfer.srcMemoryType = CU_MEMORYTYPE_DEVICE;
        transfer.srcDevice = source.pointer;
        transfer.srcPitch = source.pitch;
        transfer.dstMemoryType = CU_MEMORYTYPE_HOST;
        transfer.dstHost = dst;
        transfer.dstPitch = f.pitch;
        transfer.WidthInBytes = f.row_bytes;
        transfer.Height = f.rows;
        check(source.copy(&transfer), "cuMemcpy2D");
    });
}
} // namespace evq::video
