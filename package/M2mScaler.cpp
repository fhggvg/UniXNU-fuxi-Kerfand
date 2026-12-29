/* SPDX-License-Identifier: MIT */
/* The M2M scaler service: what IOSurfaceAccelerator.framework opens as AppleM2ScalerCSCDriver, with the work done by compute shaders on the
 * A740 (M2mPlan.h, scripts/m2m/).
 *
 * Interface: the framework's requests as the 24A446 framework sends them and the 24A446 kext's method table takes them (addresses in
 * the M2M report): selector 1 the transform (0x1b0 bytes), 4 a custom filter, 5 the accelerator's ID, 10 the client's priority. A request
 * this backend cannot do exactly answers kIOReturnUnsupported and touches neither surface; VideoToolbox then takes another path itself.
 *
 * Identity: the original kext is loaded in this kernel (IOMobileGraphicsFamily links against it) and matches no hardware, so its class
 * exists and has no instance. IOServiceMatching finds services by class, so this service's metaclass names the original's as its parent;
 * the C++ object is a plain IOService. Nothing in the kernel looks the scaler up: IOMobileGraphicsFamily uses only its scheduler and
 * fixed-point helpers.
 *
 * GPU: one connection of the kernel's own (native_adreno_open_service_client) with its own address space and queue range. Every submission
 * goes through the driver's one submission path with the processes', under its lock, with its fences, preemption and recovery. The
 * requesting threads submit and wait themselves, up to kSlots at a time; the service's thread opens and closes the connection.
 *
 * Surfaces: their buffers cycle through a few surfaces, so an imported one stays wired and mapped until it has been idle for a second. An
 * entry holds the surface's memory descriptor, which cannot be reused for other memory meanwhile, and is made anew when its first page or
 * length differs. The connection itself outlives the last client by kLingerNs: VideoToolbox opens a client per frame.
 *
 * Counters: M2m* properties, made when the registry entry is read (ioreg -p AppleM2ScalerCSCDriver).
 *
 * Boot arguments: m2m=1 (default) publishes the service to cameracaptured; m2m=2 to every process; m2m=0 publishes nothing. m2m-vt=0 keeps
 * VideoToolbox from registering the scaler for its pixel transfers (see refusesVideoToolbox). */
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <IOKit/IOPlatformExpert.h>
#include <IOKit/IOService.h>
#include <IOKit/IOUserClient.h>
#include <kern/clock.h>
#include <kern/thread.h>
#include <libkern/c++/OSDictionary.h>
#include <libkern/c++/OSMetaClass.h>
#include <libkern/c++/OSNumber.h>
#include <libkern/c++/OSString.h>
#include <mach/kmod.h>
#include <pexpert/pexpert.h>
#include <string.h>
#include <sys/systm.h>
#include "NativeAdrenoABI.h"
#include "M2mPlan.h"

extern "C" {
extern kmod_info_t g_kernel_kmod_info;
uint64_t mach_absolute_time(void);
void proc_selfname(char *, int);
/* The board's IOSurface binding (build-fuxi-legacy-display-27.py) */
OSObject *native_legacy_surface_lookup(OSObject *root, uint32_t surface_id, task_t task);
IOMemoryDescriptor *native_legacy_surface_descriptor(OSObject *surface);
uint64_t native_legacy_surface_width(OSObject *surface);
uint64_t native_legacy_surface_height(OSObject *surface);
uint64_t native_legacy_surface_stride(OSObject *surface);
uint32_t native_legacy_surface_format(OSObject *surface);
uint32_t native_legacy_surface_planes(OSObject *surface);
uint64_t fuxi_surface_plane_offset(OSObject *surface, uint32_t plane);
uint64_t fuxi_surface_plane_stride(OSObject *surface, uint32_t plane);
uint64_t fuxi_surface_plane_width(OSObject *surface, uint32_t plane);
uint64_t fuxi_surface_plane_height(OSObject *surface, uint32_t plane);
void fuxi_surface_attachments(OSObject *surface, void *out, size_t *bytes);   /* IOSurface::getBulkAttachments */
/* drivers/Adreno740: a kernel service's GPU connection, memory for it, and the writers of a surface on either ring */
IOReturn native_adreno_open_service_client(IOUserClient **handler) __attribute__((weak_import));
IOReturn native_adreno_service_import(IOUserClient *client, IOMemoryDescriptor *descriptor, uint64_t *handle) __attribute__((weak_import));
IOReturn native_adreno_service_writer_fence(IOUserClient *client, const uint64_t *first_pa, unsigned count, uint64_t *fence) __attribute__((weak_import));
/* The GPU's frequency governor (GpuPowerProbe.cpp): [1] is the level it runs at. */
extern volatile uint32_t native_gpu_dcvs[15] __attribute__((weak_import));
void fuxi_m2m_probe(void);
}

namespace {
/* IOSurfaceAccelerator.framework's transform record. */
struct Transform {
    uint32_t src, dst;                      /* IOSurface IDs */
    uint64_t callback, refcon, argument;    /* asynchronous when callback is set */
    uint64_t flags;
    uint64_t sx, sy, sw, sh;                /* 16.16 */
    uint32_t srcWidth, srcHeight;
    uint64_t zero[2];
    uint32_t dx, dy, dw, dh, dstWidth, dstHeight;
    uint32_t srcEvent, pad0; uint64_t srcWait, srcSignal;
    uint32_t dstEvent, pad1; uint64_t dstWait, dstSignal;
    uint32_t alphaOverride, border[8];      /* X, Y, width, height, then alpha, red or luma, green or Cb, blue or Cr */
    uint16_t fill[4];                       /* write-only mode: alpha, red or luma, green or Cb, blue or Cr */
    uint32_t pad2[2], histogram[13];
    struct {uint32_t type, pad; uint64_t data; uint32_t bytes, outType; uint64_t out; uint32_t outBytes, pad1;} comm[4];
};
static_assert(sizeof(Transform) == 0x1b0 && __builtin_offsetof(Transform, flags) == 0x20 && __builtin_offsetof(Transform, sx) == 0x28 &&
              __builtin_offsetof(Transform, dx) == 0x60 && __builtin_offsetof(Transform, srcEvent) == 0x78 && __builtin_offsetof(Transform, dstEvent) == 0x90 &&
              __builtin_offsetof(Transform, alphaOverride) == 0xa8 && __builtin_offsetof(Transform, fill) == 0xcc &&
              __builtin_offsetof(Transform, histogram) == 0xdc && __builtin_offsetof(Transform, comm) == 0x110, "transform record");
struct FilterArgs {uint32_t vRatio, vTaps, vPhases, hRatio, hTaps, hPhases; uint64_t coefficients;};   /* ratios: destination / source, 17.15 */
static_assert(sizeof(FilterArgs) == 0x20, "filter record");

/* The flags whose work this backend does, and those that ask for nothing here (power, priority, dithering of a deeper pipe, hints). */
constexpr uint64_t kTransformBits = 7, kCustomFilter = 0x40, kWriteOnly = 0x2000000000000ull;
constexpr uint64_t kHints = 0x100 /* OptOutBlitClip */ | 0x200 /* LockInScaler */ | 0x400 /* SkipAsyncCallback */ | 0x1000 /* FixUpscaling */ |
    0x6000 /* DitherControl */ | 0x38000 /* chroma siting, from the destination's attachments */ | 0x80000000ull /* DisablePseudoLinearScaling */ |
    0x800000000ull /* UnwireSurface */ | 0x100000000000ull /* HtpcLargeHeaders */ | 0x400000000000ull /* NoPowerEarlyBail */ |
    0x1000000000000ull /* ITUVariantCSCEnable */ | 0x8000000000000ull /* ReducedPrecisionFractionalOffsets */ |
    0x10000000000000ull /* NoCoalesceAsyncIOFenceWrites */ | 0x20000000000000ull /* DestinationSurfaceDisplayBound */ |
    0x80000000000000ull /* DefaultChromaDownsample */ | 0x200000000000000ull /* LegacyOddSizeYCbCrPixelExtension */;

constexpr const char *kDictKey = "IOSurfaceAcceleratorCapabilitiesDict";
constexpr uint32_t kFilters = 8, kSlots = 8, kImports = 32, kKinds = 24, kWindow = 256;
/* The connection's one buffer: the shaders, then a slot per request in flight: coefficients of two planes, two timestamps, commands. */
constexpr uint32_t kCodeStride = 0x4000, kSlotsAt = M2mShaderCount * kCodeStride, kSlotStride = 0x4000, kStampAt = 2 * M2mTableBytes, kCmdAt = kStampAt + 64,
    kBoBytes = kSlotsAt + kSlots * kSlotStride;
constexpr uint64_t kVaStride = 0x10000000ull;        /* the buffer's address range and each imported surface's */
constexpr uint64_t kWaitNs = 1000000000ull, kWritersNs = 500000000ull, kIdleNs = 1000000000ull, kLingerNs = 5000000000ull, kImportBytes = 0x20000000ull;
constexpr uint32_t kPriorityNormal = 1, kTickMs = 500;

unsigned gMode = 1, gVideoToolbox = 1;
const OSMetaClass *gServiceMeta, *gClientMeta;

struct Filter {uint32_t v, h, used; uint32_t c[M2mFilterWords];};
/* Where a request's time goes. Gpu is the part of Wait the shaders ran, by the GPU's counter; the rest of Wait is other work ahead on the
 * ring and the way back to the thread. */
enum Stage {Lookup, Import, Writers, Submit, Wait, Run, Total, Open, Stages};
constexpr const char *kStageNames[Stages] = {"lookup", "import", "writers", "submit", "wait", "gpu", "total", "open"};
struct Colour {uint8_t matrix, primaries, transfer;};      /* H.273 code points; 0 and 2 unspecified */
struct Request {const Transform *t; const M2mFormat *format, *from; OSObject *src, *dst; const uint32_t *filter; uint32_t us[Stages]; Colour colour[2];};

Colour colourOf(OSObject *surface)
{
    uint8_t all[0x84] = {};
    size_t bytes = sizeof all;
    fuxi_surface_attachments(surface, all, &bytes);
    return {all[0x3a], all[0x3b], all[0x3c]};      /* IOSurfaceColorAndSpatialKeysStruct */
}
/* Whether Apple's scaler leaves the colours alone between two surfaces: it converts when the primaries or the transfer function differ, and passes
 * the samples of another matrix. VideoToolbox names all three on both surfaces before it asks. */
bool sameColours(const Colour &a, const Colour &b)
{
    const auto curve = [](uint8_t t) {return t == 6 || t == 14 || t == 15 ? uint8_t(1) : t;};      /* one curve under four numbers */
    const auto same = [](uint8_t x, uint8_t y) {return !x || !y || x == 2 || y == 2 || x == y;};
    return same(a.primaries, b.primaries) && same(curve(a.transfer), curve(b.transfer));
}

char letter(uint32_t fourcc, unsigned i) {const char v = char(fourcc >> (24 - 8 * i)); return v > 31 && v < 127 ? v : '.';}
uint32_t distance(uint32_t a, uint32_t b) {return a > b ? a - b : b - a;}
uint32_t microseconds(uint64_t from, uint64_t to)
{
    uint64_t ns = 0;
    absolutetime_to_nanoseconds(to - from, &ns);
    return uint32_t(ns / 1000);
}
bool passed(uint64_t since, uint64_t ns)
{
    uint64_t spent = 0;
    absolutetime_to_nanoseconds(mach_absolute_time() - since, &spent);
    return spent >= ns;
}

/* The service's one GPU connection. open(), close(), acquire() and trim() run under the service's lock, close() with nothing in flight; run()
 * works on a slot and on imports its caller holds and takes no lock of the service's. */
class Gpu {
public:
    struct Import {IOMemoryDescriptor *memory; uint64_t first, bytes, handle, used; uint32_t held; bool write;};
    struct Slot {NativeAdrenoAbiSubmitScoped submit; M2mBank bank[2];};
private:
    IOUserClient *client_ = nullptr;
    IOMemoryMap *map_ = nullptr;
    uint8_t *cpu_ = nullptr;
    Slot *slots_ = nullptr;
    uint64_t bo_ = 0, base_ = 0;
    Import imports_[kImports] = {};
    IOReturn call(uint32_t method, const void *in, size_t inBytes, void *out, size_t outBytes) {
        IOExternalMethodArguments a{};
        a.version = kIOExternalMethodArgumentsCurrentVersion;
        a.selector = method;
        a.structureInput = in; a.structureInputSize = uint32_t(inBytes);
        a.structureOutput = out; a.structureOutputSize = uint32_t(outBytes);
        return client_->externalMethod(method, &a, nullptr, nullptr, nullptr);
    }
    uint64_t address(const Import &in) const {return base_ + (1 + uint64_t(&in - imports_)) * kVaStride;}
    static uint64_t firstPage(IOMemoryDescriptor *memory) {IOByteCount run = 0; return memory->getPhysicalSegment(0, &run, kIOMemoryMapperNone) & ~4095ull;}
    bool drop(Import *in) {
        const NativeAdrenoAbiBoFree ask{in->handle};
        if (call(NativeAdrenoMethodBoFree, &ask, sizeof ask, nullptr, 0)) return false;   /* the pages stay wired with the connection */
        bytes -= in->bytes; --live;
        in->memory->release();
        *in = Import{};
        return true;
    }
    IOReturn map(Import *in, bool write) {
        /* Read-only imports are coherent with the CPU caches by themselves. A written one is when asked for, and needs no cache maintenance
         * then; the driver refuses that for memory its owner maps uncached and with gpu-import-rw-coherent=0. */
        const NativeAdrenoAbiBoMap coherent{in->handle, address(*in), 3, 1, 3, 0}, plain{in->handle, address(*in), write ? 3u : 1u, 0, 2, 0};
        NativeAdrenoAbiBoMapReply at{};
        if (write && !call(NativeAdrenoMethodBoMap, &coherent, sizeof coherent, &at, sizeof at)) return kIOReturnSuccess;
        const IOReturn s = call(NativeAdrenoMethodBoMap, &plain, sizeof plain, &at, sizeof at);
        if (write && !s) ++maintained;
        return s;
    }
public:
    bool dead = false;      /* a connection that could not be closed: its work may still run, so nothing of it is reused or released */
    uint32_t hits = 0, misses = 0, maintained = 0, live = 0, opens = 0;
    uint64_t bytes = 0;
    bool isOpen() const {return client_;}
    IOReturn open() {
        if (dead) return kIOReturnNotReady;
        if (!native_adreno_open_service_client || !native_adreno_service_import || !native_adreno_service_writer_fence) return kIOReturnUnsupported;
        IOReturn s = native_adreno_open_service_client(&client_);
        if (s || !client_) {client_ = nullptr; return s ? s : kIOReturnNotReady;}
        const NativeAdrenoAbiPriority priority{kPriorityNormal, kPriorityNormal};
        NativeAdrenoAbiDeviceInfo info{};
        NativeAdrenoAbiBoAllocReply made{};
        const NativeAdrenoAbiBoAlloc alloc{kBoBytes, 14, 0};
        NativeAdrenoAbiBoCpuMapReply cpu{};
        IOMemoryDescriptor *memory = nullptr;
        IOOptionBits options = 0;
        slots_ = IONewZeroData(Slot, kSlots);
        s = slots_ ? call(NativeAdrenoMethodGetDeviceInfo, nullptr, 0, &info, sizeof info) : kIOReturnNoMemory;
        if (!s && (info.chip_id != 0x43050a01u || info.va_size < (1 + kImports) * kVaStride)) s = kIOReturnUnsupported;
        if (!s) s = call(NativeAdrenoMethodSetPriority, &priority, sizeof priority, nullptr, 0);
        if (!s) s = call(NativeAdrenoMethodBoAlloc, &alloc, sizeof alloc, &made, sizeof made);
        if (!s) {
            base_ = info.va_start; bo_ = made.handle;
            const NativeAdrenoAbiBoMap map{bo_, base_, 3, 0, 2, 0};
            NativeAdrenoAbiBoMapReply at{};
            s = call(NativeAdrenoMethodBoMap, &map, sizeof map, &at, sizeof at);
        }
        if (!s) {const NativeAdrenoAbiBoCpuMap ask{bo_}; s = call(NativeAdrenoMethodBoCpuMap, &ask, sizeof ask, &cpu, sizeof cpu);}
        if (!s) s = client_->clientMemoryForType(cpu.token, &options, &memory);
        if (!s) {
            map_ = memory ? memory->createMappingInTask(kernel_task, 0, options) : nullptr;
            cpu_ = map_ && map_->getLength() >= kBoBytes ? reinterpret_cast<uint8_t *>(map_->getVirtualAddress()) : nullptr;
            if (!cpu_) s = kIOReturnVMError;
        }
        if (memory) memory->release();
        if (s) {close(); return s;}
        for (unsigned i = 0; i < M2mShaderCount; ++i) memcpy(cpu_ + i * kCodeStride, m2m_shaders[i].code, m2m_shaders[i].codeBytes);
        ++opens;
        return kIOReturnSuccess;
    }
    /* Waits for the connection's work, then unmaps and frees everything. */
    void close() {
        if (map_) {map_->release(); map_ = nullptr;}
        cpu_ = nullptr;
        if (!client_ || dead) return;
        if (client_->clientClose()) {dead = true; IOLog("[m2m] GPU connection did not close; the scaler stays off until reboot\n"); return;}
        client_->release();
        client_ = nullptr; bo_ = 0;
        for (Import &i : imports_) if (i.memory) {i.memory->release(); i = Import{};}
        live = 0; bytes = 0;
        if (slots_) {IODeleteData(slots_, Slot, kSlots); slots_ = nullptr;}
    }
    /* Lets go of the imports idle for `ns`, or of the longest idle one alone. False when there was none. */
    bool trim(uint64_t ns, bool oldest = false) {
        Import *old = nullptr;
        bool any = false;
        for (Import &i : imports_) {
            if (!i.memory || i.held) continue;
            if (oldest) {if (!old || i.used < old->used) old = &i;}
            else if (passed(i.used, ns)) any = drop(&i) || any;
        }
        return old ? drop(old) : any;
    }
    /* The surface's import, held until release(); its GPU address in *gpu. kIOReturnBusy: another request holds it in a form this one cannot use. */
    IOReturn acquire(IOMemoryDescriptor *memory, bool write, Import **out, uint64_t *gpu) {
        const uint64_t length = memory->getLength();
        if (!length || (length & 4095) || length > kVaStride) return kIOReturnUnsupported;
        Import *in = nullptr;
        for (Import &i : imports_) if (i.memory == memory) in = &i;
        if (in && (in->bytes != length || in->first != firstPage(memory) || (write && !in->write))) {
            if (in->held) return kIOReturnBusy;
            if (!drop(in)) return kIOReturnNotReady;
            in = nullptr;
        }
        if (in) ++hits;
        else {
            while (live && bytes + length > kImportBytes && trim(0, true)) {}
            for (;;) {
                for (Import &i : imports_) if (!i.memory) {in = &i; break;}
                if (in) break;
                if (!trim(0, true)) return kIOReturnBusy;
            }
            uint64_t handle = 0;
            IOReturn s = native_adreno_service_import(client_, memory, &handle);
            if (s) return s;
            memory->retain();
            *in = Import{memory, firstPage(memory), length, handle, 0, 0, write};
            ++live; bytes += length; ++misses;
            s = in->first ? map(in, write) : kIOReturnVMError;
            if (s) return drop(in) ? s : kIOReturnNotReady;
        }
        ++in->held;
        *out = in; *gpu = address(*in);
        return kIOReturnSuccess;
    }
    static void release(Import *in) {if (in) {--in->held; in->used = mach_absolute_time();}}
    /* The last work on the other ring that may write the surfaces; this connection's own ring keeps the order by itself. */
    IOReturn waitWriters(const Import *src, const Import *dst) {
        uint64_t first[2] = {dst->first, src ? src->first : 0}, fence = 0;
        const IOReturn s = native_adreno_service_writer_fence(client_, first, src ? 2 : 1, &fence);
        if (s || !fence) return s;
        const NativeAdrenoAbiWaitFence wait{fence, kWritersNs};
        return call(NativeAdrenoMethodWaitFence, &wait, sizeof wait, nullptr, 0) == kIOReturnTimeout ? kIOReturnBusy : kIOReturnSuccess;
    }
    static size_t stamp(uint32_t *out, uint64_t at) {
        const size_t n = sizeof m2m_stamp / 4;
        memcpy(out, m2m_stamp, sizeof m2m_stamp);
        out[n - 2] = uint32_t(at); out[n - 1] = uint32_t(at >> 32);
        return n;
    }
    IOReturn run(const M2mJob &j, unsigned slot, const Import *src, const Import *dst, uint32_t us[Stages]) {
        const uint64_t began = mach_absolute_time(), base = base_ + kSlotsAt + slot * kSlotStride;
        uint8_t *cpu = cpu_ + kSlotsAt + slot * kSlotStride;
        uint32_t *cmd = reinterpret_cast<uint32_t *>(cpu + kCmdAt);
        volatile uint64_t *stamps = reinterpret_cast<volatile uint64_t *>(cpu + kStampAt);
        const size_t room = (kSlotStride - kCmdAt) / 4 - sizeof m2m_stamp / 4;
        Slot &own = slots_[slot];
        stamps[0] = 0; stamps[1] = 0;
        memcpy(cmd, m2m_preamble, sizeof m2m_preamble);
        size_t at = sizeof m2m_preamble / 4;
        at += stamp(cmd + at, base + kStampAt);
        for (unsigned p = 0; p < j.format->planes; ++p) {
            uint32_t k[M2mParamDwords], shader = 0;
            const uint32_t coef = p * M2mTableBytes;
            size_t n = 0;
            if (m2mPlan(j, p, own.bank, reinterpret_cast<int16_t (*)[M2mTableTaps]>(cpu + coef), base + coef, k, &shader))
                n = m2mEmit(m2m_shaders[shader], base_ + shader * kCodeStride, k, cmd + at, room - at);
            if (!n) return kIOReturnUnsupported;
            at += n;
        }
        at += stamp(cmd + at, base + kStampAt + 8);
        __asm__ volatile("dsb sy" ::: "memory");
        NativeAdrenoAbiSubmitScoped &submit = own.submit;
        unsigned imports = 0;
        submit.buffer_count = 1;
        submit.buffers[0] = {bo_, base + kCmdAt, at * 4};
        if (src) submit.buffers[1 + imports++] = {src->handle, 0, NativeAdrenoScopedImportRead};
        submit.buffers[1 + imports++] = {dst->handle, 0, NativeAdrenoScopedImportReadWrite};
        submit.reserved = NativeAdrenoSubmitScopedImports | imports;
        NativeAdrenoAbiSubmitReply reply{};
        IOReturn s = call(NativeAdrenoMethodSubmit, &submit, sizeof submit, &reply, sizeof reply);
        const uint64_t submitted = mach_absolute_time();
        us[Submit] = microseconds(began, submitted);
        if (s) return s;
        const NativeAdrenoAbiWaitFence wait{reply.fence, kWaitNs};
        s = call(NativeAdrenoMethodWaitFence, &wait, sizeof wait, nullptr, 0);
        us[Wait] = microseconds(submitted, mach_absolute_time());
        const uint64_t from = stamps[0], to = stamps[1];
        if (!s && from && to > from) us[Run] = uint32_t((to - from) * 10 / 192);     /* 19.2 MHz */
        return s;
    }
};
/* What the requests of one shape cost. */
struct Kind {uint32_t from, format, sw, sh, dw, dh, flags, count, failures, maxUs; uint64_t us, gpuUs;};
struct Window {uint32_t count, max[Stages]; uint64_t sum[Stages], mhz;};
} // namespace

class FuxiM2mClient;
class FuxiM2mScaler : public IOService {
    friend class FuxiM2mClient;
    IOLock *lock_ = nullptr;      /* everything below but the counters */
    uint32_t clients_ = 0, inFlight_ = 0, slotsUsed_ = 0;
    bool wantOpen_ = false;       /* a request waits for the connection */
    bool broken_ = false;         /* the connection starts over once nothing is in flight */
    bool ticking_ = false;        /* the service's thread looks again by itself */
    IOReturn openStatus_ = kIOReturnSuccess;
    uint32_t openTries_ = 0;
    uint64_t usedAt_ = 0;
    thread_t reader_ = nullptr, opener_ = nullptr;   /* who last read the capabilities with no open just before, and who last opened */
    uint64_t readAt_ = 0, openAt_ = 0;
    IOLock *stats_ = nullptr;     /* the counters */
    uint32_t transforms_ = 0, failures_ = 0, lastStatus_ = 0, lastUs_ = 0, opened_ = 0, unlisted_ = 0, peak_[Stages] = {};
    uint64_t openSum_ = 0;
    Window now_ = {}, last_ = {};
    Kind kinds_[kKinds] = {};
    OSObject *root_ = nullptr;
    Gpu gpu_;

    static void threadMain(void *self, wait_result_t) {static_cast<FuxiM2mScaler *>(self)->work();}
    [[noreturn]] void work();
    IOReturn begin(IOMemoryDescriptor *src, IOMemoryDescriptor *dst, Gpu::Import **from, Gpu::Import **to, M2mJob *j, unsigned *slot);
    void end(Gpu::Import *from, Gpu::Import *to, unsigned slot, IOReturn status);
    static bool describe(OSObject *surface, const M2mFormat &f, uint64_t bytes, uint64_t gpu, M2mSurface *out);
    OSObject *surfaceRoot();
    void noteRead() const;
    bool refusesVideoToolbox();
    void count(IOReturn status, const Request &r, uint32_t from, uint32_t to);
    void publishCounters();
    void clientClosed();
    OSDictionary *capabilities();
public:
    class MetaClass : public OSMetaClass {
    public:
        explicit MetaClass(const OSMetaClass *parent) : OSMetaClass("FuxiM2mScaler", parent, sizeof(FuxiM2mScaler)) {}
        OSObject *alloc() const override {return nullptr;}
    };
    const OSMetaClass *getMetaClass() const override {return gServiceMeta;}
    FuxiM2mScaler() : IOService(gServiceMeta) {gServiceMeta->instanceConstructed();}
    static void *operator new(size_t size);
    static void operator delete(void *memory, size_t size);
    bool publish();
    IOReturn submit(Request &r);
    IOReturn newUserClient(task_t task, void *security, UInt32 type, OSDictionary *properties, IOUserClient **handler) override;
    OSObject *copyProperty(const OSSymbol *key) const override {if (key && key->isEqualTo(kDictKey)) noteRead(); return IORegistryEntry::copyProperty(key);}
    OSObject *copyProperty(const OSString *key) const override {if (key && key->isEqualTo(kDictKey)) noteRead(); return IORegistryEntry::copyProperty(key);}
    OSObject *copyProperty(const char *key) const override {if (key && !strcmp(key, kDictKey)) noteRead(); return IORegistryEntry::copyProperty(key);}
    bool serializeProperties(OSSerialize *to) const override {const_cast<FuxiM2mScaler *>(this)->publishCounters(); return IOService::serializeProperties(to);}
protected:
    ~FuxiM2mScaler() override {}
};
OSDefineOperatorMethods(FuxiM2mScaler)

class FuxiM2mClient : public IOUserClient {
    FuxiM2mScaler *service_ = nullptr;
    task_t task_ = TASK_NULL;
    IOLock *lock_ = nullptr;
    Filter *filters_ = nullptr;
    uint32_t next_ = 0;
    mach_port_t port_ = MACH_PORT_NULL;
    bool closed_ = false;
    IOReturn transform(const Transform &t);
    IOReturn setFilter(const FilterArgs &a);
    const uint32_t *findFilter(uint32_t v, uint32_t h);
public:
    class MetaClass : public OSMetaClass {
    public:
        MetaClass() : OSMetaClass("FuxiM2mClient", IOUserClient::metaClass, sizeof(FuxiM2mClient)) {}
        OSObject *alloc() const override {return nullptr;}
    };
    const OSMetaClass *getMetaClass() const override {return gClientMeta;}
    FuxiM2mClient() : IOUserClient(gClientMeta) {gClientMeta->instanceConstructed();}
    static void *operator new(size_t size);
    static void operator delete(void *memory, size_t size);
    bool setup(FuxiM2mScaler *service, task_t task);
    IOReturn clientClose() override;
    void stop(IOService *provider) override;
    void free() override;
    IOReturn registerNotificationPort(mach_port_t port, UInt32 type, io_user_reference_t reference) override;
    IOReturn externalMethod(uint32_t selector, IOExternalMethodArguments *a, IOExternalMethodDispatch *dispatch, OSObject *target, void *reference) override;
protected:
    ~FuxiM2mClient() override {}
};
OSDefineOperatorMethods(FuxiM2mClient)

/* ---- the service ---- */

OSObject *FuxiM2mScaler::surfaceRoot()
{
    if (root_) return root_;
    OSDictionary *matching = OSDictionary::withCapacity(1);
    const OSObject *names[2] = {OSString::withCString("IOCoreSurfaceRoot"), OSString::withCString("IOSurfaceRoot")};
    OSArray *list = names[0] && names[1] ? OSArray::withObjects(names, 2) : nullptr;
    if (matching && list && matching->setObject(gIONameMatchKey, list)) root_ = IOService::waitForMatchingService(matching, 1000000000ull);
    OSSafeReleaseNULL(list);
    OSSafeReleaseNULL(matching);
    for (const OSObject *n : names) if (n) n->release();
    return root_;
}
OSDictionary *FuxiM2mScaler::capabilities()
{
    /* What this backend does. The filter geometry is that of Apple's scaler: FigM2MController builds its coefficients from it. */
    static const struct {const char *key; uint32_t value;} table[] = {
        {"IOSurfaceAcceleratorFilterHorizontalTapsCount", M2mHTaps}, {"IOSurfaceAcceleratorFilterVerticalTapsCount", M2mVTaps},
        {"IOSurfaceAcceleratorFilterHorizontalPhasesCount", M2mPhases}, {"IOSurfaceAcceleratorFilterVerticalPhasesCount", M2mPhases},
        {"IOSurfaceAcceleratorFilterCoefficientsPrePointBits", 4}, {"IOSurfaceAcceleratorFilterCoefficientsPostPointBits", 12},
        {"IOSurfaceAcceleratorCapabilitiesMaxHUpscale", 4}, {"IOSurfaceAcceleratorCapabilitiesMaxVUpscale", 4},
        {"IOSurfaceAcceleratorCapabilitiesMaxHDownscale", 4}, {"IOSurfaceAcceleratorCapabilitiesMaxVDownscale", 4},
        {"IOSurfaceAcceleratorCapabilitiesMaxSourceWidth", 16384}, {"IOSurfaceAcceleratorCapabilitiesMaxSourceHeight", 16384},
        {"IOSurfaceAcceleratorCapabilitiesMaxDestWidth", 16384}, {"IOSurfaceAcceleratorCapabilitiesMaxDestHeight", 16384},
        {"IOSurfaceAcceleratorCapabilitiesMinSourceWidth", 4}, {"IOSurfaceAcceleratorCapabilitiesMinSourceHeight", 4},
        {"IOSurfaceAcceleratorCapabilitiesMinDestWidth", 4}, {"IOSurfaceAcceleratorCapabilitiesMinDestHeight", 4},
        {"IOSurfaceAcceleratorCapabilitiesSymmetricScaling", 0}, {"IOSurfaceAcceleratorCapabilitiesRotation", 1},
        {"IOSurfaceAcceleratorCapabilitiesFractionalDimensions", 0}, {"kSurfaceAcceleratorCapabilitiesHistogram", 0},
        {"IOSurfaceAcceleratorFormatIn2Planes420", 1}, {"IOSurfaceAcceleratorFormatOut2Planes420", 1},
        {"IOSurfaceAcceleratorFormatIn2Planes422", 1}, {"IOSurfaceAcceleratorFormatOut2Planes422", 1},
        {"IOSurfaceAcceleratorFormatIn2Planes444", 1}, {"IOSurfaceAcceleratorFormatOut2Planes444", 1},
        {"IOSurfaceAcceleratorFormatIn2Planes42010", 1}, {"IOSurfaceAcceleratorFormatOut2Planes42010", 1},
        {"IOSurfaceAcceleratorFormatIn2Planes42210", 1}, {"IOSurfaceAcceleratorFormatOut2Planes42210", 1},
        {"IOSurfaceAcceleratorFormatIn2Planes44410", 1}, {"IOSurfaceAcceleratorFormatOut2Planes44410", 1},
        {"IOSurfaceAcceleratorFormatInLumaOnlyL008", 1}, {"IOSurfaceAcceleratorFormatOutLumaOnlyL008", 1},
        {"IOSurfaceAcceleratorFormatInLumaOnlyL016", 1}, {"IOSurfaceAcceleratorFormatOutLumaOnlyL016", 1},
    };
    OSDictionary *d = OSDictionary::withCapacity(sizeof table / sizeof table[0]);
    for (const auto &e : table) {
        OSNumber *n = d ? OSNumber::withNumber(e.value, 32) : nullptr;
        if (!n || !d->setObject(e.key, n)) {OSSafeReleaseNULL(n); OSSafeReleaseNULL(d); return nullptr;}
        n->release();
    }
    return d;
}
bool FuxiM2mScaler::publish()
{
    lock_ = IOLockAlloc();
    stats_ = IOLockAlloc();
    OSDictionary *caps = capabilities();
    if (!lock_ || !stats_ || !caps) {OSSafeReleaseNULL(caps); return false;}
    setProperty(kDictKey, caps);
    caps->release();
    setName("AppleM2ScalerCSCDriver");
    /* The original sandbox profiles admit the original user client class; this stands in for that verdict (patches/xnu: native_sandbox_grant). */
    setProperty("NativeSandboxGrantProcess", gMode == 2 ? "*" : "cameracaptured");
    if (!attach(IOService::getPlatform())) return false;
    thread_t thread = nullptr;
    if (kernel_thread_start(threadMain, this, &thread) != KERN_SUCCESS) {detach(IOService::getPlatform()); return false;}
    thread_deallocate(thread);
    registerService();
    return true;
}
static bool recent(uint64_t since)
{
    uint64_t ns = 0;
    absolutetime_to_nanoseconds(mach_absolute_time() - since, &ns);
    return ns < 20000000ull;
}
/* VideoToolbox decides once per process whether its pixel transfers use the scaler: it reads the capabilities and opens the service right
 * after, on the same thread (FigRegisterIOSurfacePixelTransferCapabilityOnce). FigM2MController opens first and reads afterwards, so a read
 * that follows an open on its thread is not VideoToolbox's. Registered, VideoToolbox sends every transfer between the formats the
 * capabilities name; one that is refused it does itself, within the same call. With m2m-vt=0 it is not registered. */
void FuxiM2mScaler::noteRead() const
{
    FuxiM2mScaler *self = const_cast<FuxiM2mScaler *>(this);
    IOLockLock(lock_);
    if (opener_ != current_thread() || !recent(openAt_)) {self->reader_ = current_thread(); self->readAt_ = mach_absolute_time();}
    IOLockUnlock(lock_);
}
bool FuxiM2mScaler::refusesVideoToolbox()
{
    IOLockLock(lock_);
    const bool refuse = !gVideoToolbox && reader_ == current_thread() && recent(readAt_);
    if (reader_ == current_thread()) reader_ = nullptr;
    if (!refuse) {opener_ = current_thread(); openAt_ = mach_absolute_time();}
    IOLockUnlock(lock_);
    return refuse;
}
IOReturn FuxiM2mScaler::newUserClient(task_t task, void *security, UInt32 type, OSDictionary *properties, IOUserClient **handler)
{
    if (!handler) return kIOReturnBadArgument;
    *handler = nullptr;
    const uint64_t began = mach_absolute_time();
    char name[20] = {};
    proc_selfname(name, sizeof name);
    if (type) return kIOReturnUnsupported;
    if (gMode != 2 && strncmp(name, "cameracaptured", sizeof name)) return kIOReturnNotPermitted;
    if (refusesVideoToolbox()) {
        IOLog("[m2m] %s: VideoToolbox registration refused (m2m-vt=0)\n", name);
        return kIOReturnNotPermitted;
    }
    FuxiM2mClient *client = new FuxiM2mClient;
    if (!client) return kIOReturnNoMemory;
    if (!client->initWithTask(task, security, type, properties) || !client->setup(this, task) || !client->attach(this)) {client->release(); return kIOReturnNoResources;}
    if (!client->start(this)) {client->detach(this); client->release(); return kIOReturnNoResources;}
    IOLockLock(lock_);
    ++clients_;
    IOLockUnlock(lock_);
    const uint32_t us = microseconds(began, mach_absolute_time());
    IOLockLock(stats_);
    const bool log = ++opened_ <= 8;
    openSum_ += us;
    if (us > peak_[Open]) peak_[Open] = us;
    IOLockUnlock(stats_);
    if (log) IOLog("[m2m] opened by %s\n", name);
    *handler = client;
    return kIOReturnSuccess;
}
void FuxiM2mScaler::clientClosed()
{
    IOLockLock(lock_);
    if (clients_ && !--clients_ && !ticking_) IOLockWakeup(lock_, &gpu_, true);
    IOLockUnlock(lock_);
}
/* The connection, both imports and a command slot for one request; waits while the slots are taken or the connection is being (re)opened. */
IOReturn FuxiM2mScaler::begin(IOMemoryDescriptor *src, IOMemoryDescriptor *dst, Gpu::Import **from, Gpu::Import **to, M2mJob *j, unsigned *slot)
{
    IOReturn s = kIOReturnSuccess;
    bool flushed = false;
    unsigned waits = 0;
    IOLockLock(lock_);
    for (;;) {
        if (gpu_.dead) {s = kIOReturnNotReady; break;}
        if (broken_ || !gpu_.isOpen()) {
            const uint32_t tries = openTries_;
            wantOpen_ = true;
            IOLockWakeup(lock_, &gpu_, true);
            while (openTries_ == tries) IOLockSleep(lock_, &openTries_, THREAD_UNINT);
            if (openStatus_) {s = openStatus_; break;}
            continue;
        }
        if (slotsUsed_ == (1u << kSlots) - 1) {IOLockSleep(lock_, &slotsUsed_, THREAD_UNINT); continue;}
        uint64_t gpu[2] = {};
        s = src ? gpu_.acquire(src, false, from, &gpu[0]) : kIOReturnSuccess;
        if (!s) s = gpu_.acquire(dst, true, to, &gpu[1]);
        if (!s) {
            for (unsigned p = 0; p < j->format->planes; ++p) {j->src.plane[p].gpu += gpu[0]; j->dst.plane[p].gpu += gpu[1];}
            break;
        }
        Gpu::release(*from); *from = nullptr;
        if (inFlight_ && s == kIOReturnBusy && ++waits < 64) {IOLockSleep(lock_, &slotsUsed_, THREAD_UNINT); continue;}
        /* Once more with none of the idle imports: they take address space tables and may share pages with these surfaces under other attributes. */
        if (flushed || s == kIOReturnUnsupported || !gpu_.trim(0)) break;
        flushed = true;
    }
    if (!s) {
        *slot = unsigned(__builtin_ctz(~slotsUsed_));
        slotsUsed_ |= 1u << *slot;
        ++inFlight_;
    } else if (s == kIOReturnNotReady && gpu_.isOpen()) broken_ = true;
    IOLockUnlock(lock_);
    return s;
}
void FuxiM2mScaler::end(Gpu::Import *from, Gpu::Import *to, unsigned slot, IOReturn status)
{
    IOLockLock(lock_);
    /* After a failure of the GPU's (a timeout, a lost address space) the connection starts over; its close waits for the work. */
    if (status == kIOReturnTimeout || status == kIOReturnNotReady || status == kIOReturnAborted || status == kIOReturnNotPermitted) broken_ = true;
    Gpu::release(from);
    Gpu::release(to);
    slotsUsed_ &= ~(1u << slot);
    --inFlight_;
    usedAt_ = mach_absolute_time();
    IOLockWakeup(lock_, &slotsUsed_, false);
    if (broken_ || !ticking_) IOLockWakeup(lock_, &gpu_, true);
    IOLockUnlock(lock_);
}
/* The service's thread: opens the connection for the requests that wait for it, lets go of idle imports and closes an unused connection. */
void FuxiM2mScaler::work()
{
    thread_set_thread_name(current_thread(), "m2m-scaler");
    IOLockLock(lock_);
    for (;;) {
        if (broken_ && !inFlight_) {gpu_.close(); broken_ = false;}
        if (wantOpen_ && !broken_) {
            openStatus_ = gpu_.isOpen() ? kIOReturnSuccess : gpu_.open();
            wantOpen_ = false; usedAt_ = mach_absolute_time();
            ++openTries_;
            IOLockWakeup(lock_, &openTries_, false);
        }
        if (gpu_.isOpen() && !gpu_.dead) {
            (void)gpu_.trim(kIdleNs);
            if (!inFlight_ && !clients_ && passed(usedAt_, kLingerNs)) gpu_.close();
        }
        ticking_ = gpu_.isOpen() && !gpu_.dead && (gpu_.live || !clients_);
        if (ticking_) {
            uint64_t deadline = 0;
            clock_interval_to_deadline(kTickMs, 1000000, &deadline);
            (void)IOLockSleepDeadline(lock_, &gpu_, deadline, THREAD_UNINT);
        } else IOLockSleep(lock_, &gpu_, THREAD_UNINT);
    }
}
/* The planes of a surface whose first byte the GPU sees at `gpu`; false when they do not lie inside it. */
bool FuxiM2mScaler::describe(OSObject *surface, const M2mFormat &f, uint64_t bytes, uint64_t gpu, M2mSurface *out)
{
    const uint64_t w = native_legacy_surface_width(surface), h = native_legacy_surface_height(surface);
    if (!w || !h || w > 16384 || h > 16384) return false;
    out->width = uint32_t(w); out->height = uint32_t(h);
    const bool planar = native_legacy_surface_planes(surface) >= f.planes && fuxi_surface_plane_stride(surface, 0);
    if (!planar && f.planes > 1) return false;
    for (uint32_t p = 0; p < f.planes; ++p) {
        const uint64_t offset = planar ? fuxi_surface_plane_offset(surface, p) : 0, stride = planar ? fuxi_surface_plane_stride(surface, p) : native_legacy_surface_stride(surface);
        const uint64_t pw = planar ? fuxi_surface_plane_width(surface, p) : w, ph = planar ? fuxi_surface_plane_height(surface, p) : h;
        const uint64_t bpp = m2m_shaders[f.cls[p]].bytesPerElement;
        if (!pw || !ph || pw > 16384 || ph > 16384 || pw * bpp > stride || stride > 0x40000 || ((offset | stride) & 3) || offset > bytes || stride * ph > bytes - offset) return false;
        out->plane[p] = {gpu + offset, uint32_t(stride), uint32_t(pw), uint32_t(ph)};
    }
    return true;
}
IOReturn FuxiM2mScaler::submit(Request &r)
{
    const Transform &t = *r.t;
    M2mJob j{};
    j.format = r.format; j.from = r.from;
    j.sx = t.sx; j.sy = t.sy; j.sw = t.sw; j.sh = t.sh; j.dx = t.dx; j.dy = t.dy; j.dw = t.dw; j.dh = t.dh;
    j.transform = uint32_t(t.flags & kTransformBits);
    j.fill = t.flags & kWriteOnly;
    for (unsigned i = 0; i < 4; ++i) j.fillValue[i] = t.fill[i];
    j.filter = r.filter;
    IOMemoryDescriptor *src = j.fill ? nullptr : native_legacy_surface_descriptor(r.src), *dst = native_legacy_surface_descriptor(r.dst);
    if ((!j.fill && !src) || !dst || src == dst) return kIOReturnBadArgument;
    if ((src && !describe(r.src, *j.from, src->getLength(), 0, &j.src)) || !describe(r.dst, *j.format, dst->getLength(), 0, &j.dst) || !m2mCheck(j)) return kIOReturnUnsupported;
    Gpu::Import *from = nullptr, *to = nullptr;
    unsigned slot = 0;
    const uint64_t began = mach_absolute_time();
    IOReturn s = begin(src, dst, &from, &to, &j, &slot);
    const uint64_t held = mach_absolute_time();
    r.us[Import] = microseconds(began, held);
    if (s) return s;
    s = gpu_.waitWriters(from, to);
    r.us[Writers] = microseconds(held, mach_absolute_time());
    if (!s) s = gpu_.run(j, slot, from, to, r.us);
    end(from, to, slot, s);
    return s;
}
void FuxiM2mScaler::count(IOReturn status, const Request &r, uint32_t from, uint32_t to)
{
    static constexpr uint16_t mhz[9] = {0, 220, 295, 348, 401, 475, 550, 615, 680};    /* the governor's levels (GpuDcvsPolicy.h) */
    const Transform &t = *r.t;
    const uint32_t level = &native_gpu_dcvs ? native_gpu_dcvs[1] : 0, us = r.us[Total];
    const uint32_t shape[7] = {from, to, uint32_t(t.sw >> 16), uint32_t(t.sh >> 16), t.dw, t.dh, uint32_t(t.flags & (kTransformBits | kCustomFilter)) | (t.flags & kWriteOnly ? 0x100u : 0u)};
    IOLockLock(stats_);
    const uint32_t done = ++(status ? failures_ : transforms_);
    lastStatus_ = uint32_t(status); lastUs_ = us;
    if (!status) {
        ++now_.count;
        now_.mhz += level < 9 ? mhz[level] : 0;
        for (unsigned i = 0; i < Stages; ++i) {
            if (i == Open) continue;
            now_.sum[i] += r.us[i];
            if (r.us[i] > now_.max[i]) now_.max[i] = r.us[i];
            if (r.us[i] > peak_[i]) peak_[i] = r.us[i];
        }
        if (now_.count == kWindow) {last_ = now_; now_ = Window{};}
    }
    Kind *k = nullptr;
    for (Kind &i : kinds_) if ((i.count | i.failures) ? !memcmp(&i.from, shape, sizeof shape) : true) {k = &i; break;}
    if (k) {
        memcpy(&k->from, shape, sizeof shape);
        if (status) ++k->failures;
        else {++k->count; k->us += us; k->gpuUs += r.us[Run]; if (us > k->maxUs) k->maxUs = us;}
    } else ++unlisted_;
    const bool log = status ? done <= 64 : done <= 32;
    IOLockUnlock(stats_);
    if (log) IOLog("[m2m] %c%c%c%c %u.%ux%u.%u @%u,%u -> %c%c%c%c %ux%u @%u,%u flags 0x%llx colour %u/%u/%u %u/%u/%u: 0x%x, %u us (import %u writers %u submit %u wait %u gpu %u)\n",
                   letter(from, 0), letter(from, 1), letter(from, 2), letter(from, 3), uint32_t(t.sw >> 16), uint32_t(t.sw & 0xffff), uint32_t(t.sh >> 16), uint32_t(t.sh & 0xffff),
                   uint32_t(t.sx >> 16), uint32_t(t.sy >> 16), letter(to, 0), letter(to, 1), letter(to, 2), letter(to, 3), t.dw, t.dh, t.dx, t.dy, t.flags,
                   r.colour[0].matrix, r.colour[0].primaries, r.colour[0].transfer, r.colour[1].matrix, r.colour[1].primaries, r.colour[1].transfer, uint32_t(status), us,
                   r.us[Import], r.us[Writers], r.us[Submit], r.us[Wait], r.us[Run]);
}
/* The counters as properties:
 *   M2mStages       by stage, in microseconds: average and longest of the last 256 transforms, longest since boot
 *   M2mKinds        by formats, sizes and flags (1 vertical flip, 2 horizontal flip, 4 rotation, 64 the client's filter, 256 fill): count,
 *                   failures, average and longest time, average GPU time
 *   M2mSurfaces     imports found and made, those that need cache maintenance, those alive and their size, and how often the connection opened */
void FuxiM2mScaler::publishCounters()
{
    char line[160];
    OSDictionary *stages = OSDictionary::withCapacity(Stages + 1);
    OSArray *kinds = OSArray::withCapacity(kKinds);
    const auto text = [&](const char *key) {
        OSString *v = OSString::withCString(line);
        if (!v) return;
        if (key) (void)stages->setObject(key, v); else (void)kinds->setObject(v);
        v->release();
    };
    if (!stages || !kinds) {OSSafeReleaseNULL(stages); OSSafeReleaseNULL(kinds); return;}
    IOLockLock(stats_);
    const Window w = last_.count ? last_ : now_;
    for (unsigned i = 0; i < Stages; ++i) {
        const Window &of = i == Open ? now_ : w;
        const uint32_t n = i == Open ? opened_ : w.count;
        snprintf(line, sizeof line, "avg %u max %u peak %u", n ? uint32_t((i == Open ? openSum_ : of.sum[i]) / n) : 0, i == Open ? peak_[i] : of.max[i], peak_[i]);
        text(kStageNames[i]);
    }
    for (const Kind &k : kinds_) {
        if (!(k.count | k.failures)) break;
        const uint32_t n = k.count ? k.count : 1, f = k.from, d = k.format;
        snprintf(line, sizeof line, "%c%c%c%c %ux%u->%c%c%c%c %ux%u f%u n %u fail %u avg %u max %u gpu %u", letter(f, 0), letter(f, 1), letter(f, 2), letter(f, 3), k.sw, k.sh,
                 letter(d, 0), letter(d, 1), letter(d, 2), letter(d, 3), k.dw, k.dh, k.flags, k.count, k.failures, uint32_t(k.us / n), k.maxUs, uint32_t(k.gpuUs / n));
        text(nullptr);
    }
    const uint32_t numbers[] = {transforms_, failures_, lastStatus_, lastUs_, peak_[Total], opened_, w.count ? uint32_t(w.mhz / w.count) : 0, unlisted_};
    IOLockUnlock(stats_);
    static constexpr const char *names[] = {"M2mTransforms", "M2mFailures", "M2mLastStatus", "M2mLastMicroseconds", "M2mMaxMicroseconds", "M2mClientOpens", "M2mGpuMHz", "M2mKindsUnlisted"};
    for (unsigned i = 0; i < sizeof numbers / sizeof numbers[0]; ++i) setProperty(names[i], numbers[i], 32);
    snprintf(line, sizeof line, "hits %u misses %u maintained %u live %u MiB %u gpu-opens %u clients %u", gpu_.hits, gpu_.misses, gpu_.maintained, gpu_.live, uint32_t(gpu_.bytes >> 20), gpu_.opens, clients_);
    setProperty("M2mSurfaces", line);
    setProperty("M2mStages", stages);
    setProperty("M2mKinds", kinds);
    stages->release();
    kinds->release();
}

/* ---- a client ---- */

bool FuxiM2mClient::setup(FuxiM2mScaler *service, task_t task)
{
    service_ = service; task_ = task;
    lock_ = IOLockAlloc();
    return lock_;
}
void FuxiM2mClient::free()
{
    if (port_) {releaseNotificationPort(port_); port_ = MACH_PORT_NULL;}
    if (filters_) IODeleteData(filters_, Filter, kFilters);
    if (lock_) IOLockFree(lock_);
    IOUserClient::free();
}
IOReturn FuxiM2mClient::clientClose() {terminate(); return kIOReturnSuccess;}
void FuxiM2mClient::stop(IOService *provider)
{
    /* externalMethod runs with the client retained and, on this path, no longer entered: IOKit stops an inactive client after its calls. */
    IOLockLock(lock_);
    const bool first = !closed_;
    closed_ = true;
    IOLockUnlock(lock_);
    if (first) service_->clientClosed();
    IOUserClient::stop(provider);
}
IOReturn FuxiM2mClient::registerNotificationPort(mach_port_t port, UInt32, io_user_reference_t)
{
    IOLockLock(lock_);
    const mach_port_t old = port_;
    port_ = port;
    IOLockUnlock(lock_);
    if (old) releaseNotificationPort(old);
    return kIOReturnSuccess;
}
/* Coefficients by the ratios they were made for, as the original keeps them; the oldest gives way. Allocated with the first one. Under lock_. */
const uint32_t *FuxiM2mClient::findFilter(uint32_t v, uint32_t h)
{
    Filter *best = nullptr;
    for (uint32_t i = 0; filters_ && i < kFilters; ++i) {
        Filter &f = filters_[i];
        if (f.used && distance(f.v, v) <= v / 64 && distance(f.h, h) <= h / 64 && (!best || distance(f.v, v) + distance(f.h, h) < distance(best->v, v) + distance(best->h, h))) best = &f;
    }
    return best ? best->c : nullptr;
}
IOReturn FuxiM2mClient::setFilter(const FilterArgs &a)
{
    if (a.vTaps != M2mVTaps || a.vPhases != M2mPhases || a.hTaps != M2mHTaps || a.hPhases != M2mPhases || !a.vRatio || !a.hRatio) return kIOReturnBadArgument;
    Filter *in = IONewData(Filter, 1);
    if (!in) return kIOReturnNoMemory;
    IOReturn s = copyin(a.coefficients, in->c, sizeof in->c) ? kIOReturnVMError : kIOReturnSuccess;
    if (!s) {
        IOLockLock(lock_);
        if (!filters_) filters_ = IONewZeroData(Filter, kFilters);
        if (!filters_) {IOLockUnlock(lock_); IODeleteData(in, Filter, 1); return kIOReturnNoMemory;}
        Filter *to = nullptr;
        for (uint32_t i = 0; i < kFilters && !to; ++i) if (filters_[i].used && filters_[i].v == a.vRatio && filters_[i].h == a.hRatio) to = &filters_[i];
        if (!to) to = &filters_[next_++ % kFilters];
        memcpy(to->c, in->c, sizeof to->c);
        to->v = a.vRatio; to->h = a.hRatio; to->used = 1;
        IOLockUnlock(lock_);
    }
    IODeleteData(in, Filter, 1);
    return s;
}
IOReturn FuxiM2mClient::transform(const Transform &t)
{
    const uint64_t began = mach_absolute_time();
    const bool fill = t.flags & kWriteOnly;
    if (t.flags & ~(kTransformBits | kCustomFilter | kWriteOnly | kHints)) return kIOReturnUnsupported;
    if (t.srcEvent || t.dstEvent) return kIOReturnUnsupported;
    for (const auto &c : t.comm) if (c.type || c.outType) return kIOReturnUnsupported;
    if (!t.dst || (!fill && (!t.src || t.src == t.dst))) return kIOReturnBadArgument;
    OSObject *root = service_->surfaceRoot();
    if (!root) return kIOReturnNotReady;
    OSObject *dst = native_legacy_surface_lookup(root, t.dst, task_), *src = fill || !dst ? nullptr : native_legacy_surface_lookup(root, t.src, task_);
    IOReturn s = dst && (fill || src) ? kIOReturnSuccess : kIOReturnBadArgument;
    const uint32_t cc = dst ? native_legacy_surface_format(dst) : 0, sc = src ? native_legacy_surface_format(src) : cc;
    Request r{&t, m2mFormat(cc), m2mFormat(sc), src, dst, nullptr, {}, {}};
    if (!s && (!r.format || !r.from)) s = kIOReturnUnsupported;
    if (!s && src) {
        r.colour[0] = colourOf(src); r.colour[1] = colourOf(dst);
        if (!sameColours(r.colour[0], r.colour[1])) s = kIOReturnUnsupported;
    }
    uint32_t *filter = nullptr;
    if (!s && !fill && (t.flags & kCustomFilter)) {
        filter = IONewData(uint32_t, M2mFilterWords);
        const uint64_t w = t.sw >> 16, h = t.sh >> 16;
        IOLockLock(lock_);
        const uint32_t *found = filter && w && h ? findFilter(uint32_t((uint64_t(t.dh) << 15) / h), uint32_t((uint64_t(t.dw) << 15) / w)) : nullptr;
        if (found) memcpy(filter, found, M2mFilterWords * sizeof(uint32_t));
        IOLockUnlock(lock_);
        if (!filter) s = kIOReturnNoMemory;
        else if (!found) s = kIOReturnNotFound;   /* the filter was never set for this ratio */
        r.filter = filter;
    }
    r.us[Lookup] = microseconds(began, mach_absolute_time());
    if (!s) s = service_->submit(r);
    r.us[Total] = microseconds(began, mach_absolute_time());
    service_->count(s, r, sc, cc);
    if (filter) IODeleteData(filter, uint32_t, M2mFilterWords);
    OSSafeReleaseNULL(src);
    OSSafeReleaseNULL(dst);
    return s;
}
IOReturn FuxiM2mClient::externalMethod(uint32_t selector, IOExternalMethodArguments *a, IOExternalMethodDispatch *, OSObject *, void *)
{
    if (!a || closed_) return kIOReturnBadArgument;
    const auto takes = [a](size_t bytes) {return a->structureInput && a->structureInputSize == bytes;};
    switch (selector) {
    case 1: {
        if (!takes(sizeof(Transform))) return kIOReturnBadArgument;
        Transform *t = IONewData(Transform, 1);
        if (!t) return kIOReturnNoMemory;
        memcpy(t, a->structureInput, sizeof *t);
        const IOReturn s = transform(*t);
        /* An asynchronous request has completed by the time it returns; its completion goes to the port the client registered, if any. */
        if (!s && t->callback && !(t->flags & 0x400)) {
            IOLockLock(lock_);
            if (port_) {
                OSAsyncReference64 to{};
                io_user_reference_t argument = t->argument;
                setAsyncReference64(to, port_, t->callback, t->refcon, task_);
                (void)sendAsyncResult64(to, kIOReturnSuccess, &argument, 1);
            }
            IOLockUnlock(lock_);
        }
        IODeleteData(t, Transform, 1);
        return s;
    }
    case 2:   /* abort transfers */
    case 3:   /* abort captures */
        return kIOReturnSuccess;   /* a transform ends before its call returns */
    case 4: {
        if (!takes(sizeof(FilterArgs))) return kIOReturnBadArgument;
        FilterArgs f;
        memcpy(&f, a->structureInput, sizeof f);
        return setFilter(f);
    }
    case 5:
        if (!a->scalarOutput || a->scalarOutputCount < 1) return kIOReturnBadArgument;
        a->scalarOutput[0] = 1;
        a->scalarOutputCount = 1;
        return kIOReturnSuccess;
    case 10:  /* priority band and duty cycle: every request takes the normal GPU priority */
        return takes(0x18) && *static_cast<const uint32_t *>(a->structureInput) < 4 ? kIOReturnSuccess : kIOReturnBadArgument;
    default:
        return kIOReturnUnsupported;
    }
}

/* Called once, before launchd: registers the two classes and publishes the service. The metaclasses are built here and not by static
 * constructors, because the service's parent is only known at run time. */
void fuxi_m2m_probe(void)
{
    PE_parse_boot_argn("m2m", &gMode, sizeof gMode);
    PE_parse_boot_argn("m2m-vt", &gVideoToolbox, sizeof gVideoToolbox);
    if (gMode != 1 && gMode != 2) return;
    const OSSymbol *name = OSSymbol::withCString("AppleM2ScalerCSCDriver");
    const OSMetaClass *parent = name ? OSMetaClass::getMetaClassWithName(name) : nullptr;
    OSSafeReleaseNULL(name);
    if (!parent) {IOLog("[m2m] the original scaler class is not loaded; not published\n"); return;}
    void *handle = OSMetaClass::preModLoad(g_kernel_kmod_info.name);
    if (!handle) {IOLog("[m2m] class registration refused\n"); return;}
    alignas(FuxiM2mScaler::MetaClass) static uint8_t service[sizeof(FuxiM2mScaler::MetaClass)];
    alignas(FuxiM2mClient::MetaClass) static uint8_t client[sizeof(FuxiM2mClient::MetaClass)];
    gServiceMeta = ::new (static_cast<void *>(service)) FuxiM2mScaler::MetaClass(parent);
    gClientMeta = ::new (static_cast<void *>(client)) FuxiM2mClient::MetaClass();
    const OSReturn registered = OSMetaClass::postModLoad(handle);
    if (registered) {IOLog("[m2m] class registration failed 0x%x\n", registered); return;}
    FuxiM2mScaler *scaler = new FuxiM2mScaler;
    const bool ok = scaler && scaler->init() && scaler->publish();
    IOLog("[m2m] service %s (m2m=%u m2m-vt=%u)\n", ok ? "published" : "not published", gMode, gVideoToolbox);
}
