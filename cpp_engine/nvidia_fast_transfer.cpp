#include "nvidia_fast_transfer.h"

#include <atomic>
#include <stdexcept>

namespace
{
template <typename T>
void SafeReleaseLocal(T*& ptr)
{
    if (ptr)
    {
        ptr->Release();
        ptr = nullptr;
    }
}

#if defined(HAVE_NVIDIA_GPUDIRECT) && defined(_MSC_VER)
#define DVP_CHECK_RETURN(cmd) do { if ((cmd) != DVP_STATUS_OK) { return false; } } while (0)
#define DVP_CHECK_VOID(cmd) do { if ((cmd) != DVP_STATUS_OK) { return; } } while (0)
#define MEM_WR32(a, d) do { *(volatile unsigned int*)(a) = (d); } while (0)

struct SyncInfo
{
    SyncInfo(uint32_t semaphore_alloc_size, uint32_t semaphore_addr_alignment)
    {
        sem = static_cast<uint32_t*>(_aligned_malloc(semaphore_alloc_size, semaphore_addr_alignment));
        if (!sem)
        {
            throw std::bad_alloc();
        }
        sem[0] = 0;

        DVPSyncObjectDesc sync_desc{};
        sync_desc.externalClientWaitFunc = nullptr;
        sync_desc.sem = const_cast<uint32_t*>(sem);
        if (dvpImportSyncObject(&sync_desc, &dvp_sync) != DVP_STATUS_OK)
        {
            _aligned_free(const_cast<uint32_t*>(sem));
            sem = nullptr;
            throw std::runtime_error("dvpImportSyncObject failed");
        }
    }

    ~SyncInfo()
    {
        if (dvp_sync)
        {
            dvpFreeSyncObject(dvp_sync);
        }
        if (sem)
        {
            _aligned_free(const_cast<uint32_t*>(sem));
        }
    }

    volatile uint32_t* sem = nullptr;
    uint32_t release_value = 0;
    uint32_t acquire_value = 0;
    DVPSyncObjectHandle dvp_sync = 0;
};
#endif
}

struct NvidiaPinnedMemoryAllocator::TransferSession
{
#if defined(HAVE_NVIDIA_GPUDIRECT) && defined(_MSC_VER)
    TransferSession(NvidiaPinnedMemoryAllocator& owner, void* address)
        : buffer(address),
          buffer_size(owner.buffer_size_),
          height(owner.height_),
          owner_device(owner.device_)
    {
        if (!VirtualLock(buffer, buffer_size))
        {
            throw std::runtime_error("VirtualLock failed");
        }

        ext_sync = std::make_unique<SyncInfo>(owner.semaphore_alloc_size_, owner.semaphore_addr_alignment_);
        gpu_sync = std::make_unique<SyncInfo>(owner.semaphore_alloc_size_, owner.semaphore_addr_alignment_);

        DVPSysmemBufferDesc sysmem_desc{};
        sysmem_desc.width = owner.width_;
        sysmem_desc.height = owner.height_;
        sysmem_desc.stride = owner.width_ * 4;
        sysmem_desc.format = DVP_BGRA;
        sysmem_desc.type = DVP_UNSIGNED_BYTE;
        sysmem_desc.size = owner.buffer_size_;
        sysmem_desc.bufAddr = buffer;

        if (dvpCreateBuffer(&sysmem_desc, &sysmem_handle) != DVP_STATUS_OK ||
            dvpBindToD3D11Device(sysmem_handle, owner.device_) != DVP_STATUS_OK)
        {
            throw std::runtime_error("dvpCreateBuffer failed");
        }
    }

    ~TransferSession()
    {
        if (sysmem_handle)
        {
            dvpUnbindFromD3D11Device(sysmem_handle, owner_device);
            dvpDestroyBuffer(sysmem_handle);
        }
        gpu_sync.reset();
        ext_sync.reset();
        if (buffer)
        {
            VirtualUnlock(buffer, buffer_size);
        }
    }

    bool performTransfer(DVPBufferHandle playback_texture_handle, ID3D11Device* device, unsigned long owner_buffer_size)
    {
        owner_device = device;
        buffer_size = owner_buffer_size;
        gpu_sync->release_value++;

        dvpBegin();
        dvpMapBufferWaitDVP(playback_texture_handle);
        const DVPStatus status = dvpMemcpyLined(
            playback_texture_handle,
            ext_sync->dvp_sync,
            ext_sync->release_value,
            DVP_TIMEOUT_IGNORED,
            sysmem_handle,
            gpu_sync->dvp_sync,
            gpu_sync->release_value,
            0,
            height);
        dvpMapBufferEndDVP(playback_texture_handle);
        dvpEnd();
        return status == DVP_STATUS_OK;
    }

    void waitSyncComplete()
    {
        gpu_sync->acquire_value++;
        ext_sync->release_value++;
        dvpBegin();
        dvpSyncObjClientWaitPartial(gpu_sync->dvp_sync, gpu_sync->release_value, DVP_TIMEOUT_IGNORED);
        dvpEnd();
    }

    void endSyncComplete()
    {
        MEM_WR32(ext_sync->sem, ext_sync->release_value);
    }

    void* buffer = nullptr;
    unsigned long buffer_size = 0;
    uint32_t height = 0;
    ID3D11Device* owner_device = nullptr;
    std::unique_ptr<SyncInfo> ext_sync;
    std::unique_ptr<SyncInfo> gpu_sync;
    DVPBufferHandle sysmem_handle = 0;
#else
    TransferSession(NvidiaPinnedMemoryAllocator&, void*) {}
    bool performTransfer(int, ID3D11Device*, unsigned long) { return false; }
    void waitSyncComplete() {}
    void endSyncComplete() {}
#endif
};

DeckLinkPinnedVideoBuffer::DeckLinkPinnedVideoBuffer(std::shared_ptr<void> buffer, NvidiaPinnedMemoryAllocator* parent)
    : buffer_(std::move(buffer)), parent_(parent)
{
    if (parent_)
    {
        parent_->AddRef();
    }
}

HRESULT STDMETHODCALLTYPE DeckLinkPinnedVideoBuffer::QueryInterface(REFIID riid, void** ppvObject)
{
    if (!ppvObject)
    {
        return E_POINTER;
    }
    if (riid == IID_IUnknown || riid == IID_IDeckLinkVideoBuffer)
    {
        *ppvObject = static_cast<IDeckLinkVideoBuffer*>(this);
        AddRef();
        return S_OK;
    }
    *ppvObject = nullptr;
    return E_NOINTERFACE;
}

ULONG STDMETHODCALLTYPE DeckLinkPinnedVideoBuffer::AddRef()
{
    return ++ref_count_;
}

ULONG STDMETHODCALLTYPE DeckLinkPinnedVideoBuffer::Release()
{
    const ULONG count = --ref_count_;
    if (count == 0)
    {
        if (parent_)
        {
            parent_->Release();
        }
        delete this;
    }
    return count;
}

HRESULT STDMETHODCALLTYPE DeckLinkPinnedVideoBuffer::GetBytes(void** buffer)
{
    if (!buffer)
    {
        return E_POINTER;
    }
    *buffer = buffer_.get();
    return S_OK;
}

HRESULT STDMETHODCALLTYPE DeckLinkPinnedVideoBuffer::StartAccess(BMDBufferAccessFlags)
{
    return S_OK;
}

HRESULT STDMETHODCALLTYPE DeckLinkPinnedVideoBuffer::EndAccess(BMDBufferAccessFlags)
{
    return S_OK;
}

NvidiaPinnedMemoryAllocator::NvidiaPinnedMemoryAllocator(
    ID3D11Device* device,
    ID3D11Texture2D* playback_texture,
    unsigned width,
    unsigned height,
    unsigned buffer_size,
    unsigned cache_size)
    : device_(device),
      playback_texture_(playback_texture),
      width_(width),
      height_(height),
      buffer_size_(buffer_size),
      cache_size_(cache_size)
{
#if defined(HAVE_NVIDIA_GPUDIRECT) && defined(_MSC_VER)
    if (device_)
    {
        device_->AddRef();
    }
    if (playback_texture_)
    {
        playback_texture_->AddRef();
    }

    if (!device_ || !playback_texture_ || !IsSupported())
    {
        return;
    }

    if (dvpInitD3D11Device(device_, 0) != DVP_STATUS_OK ||
        dvpGetRequiredConstantsD3D11Device(
            &buffer_addr_alignment_,
            &buffer_gpu_stride_alignment_,
            &semaphore_addr_alignment_,
            &semaphore_alloc_size_,
            &semaphore_payload_offset_,
            &semaphore_payload_size_,
            device_) != DVP_STATUS_OK ||
        dvpCreateGPUD3D11Resource(reinterpret_cast<ID3D11Resource*>(playback_texture_), &playback_texture_handle_) != DVP_STATUS_OK)
    {
        return;
    }

    available_ = true;
#else
    (void)device;
    (void)playback_texture;
    (void)width;
    (void)height;
    (void)buffer_size;
    (void)cache_size;
#endif
}

NvidiaPinnedMemoryAllocator::~NvidiaPinnedMemoryAllocator()
{
    while (!frame_cache_.empty())
    {
        void* buffer = frame_cache_.back();
        frame_cache_.pop_back();
        unpinAddress(buffer);
        VirtualFree(buffer, 0, MEM_RELEASE);
    }
    transfers_.clear();

#if defined(HAVE_NVIDIA_GPUDIRECT) && defined(_MSC_VER)
    if (playback_texture_handle_)
    {
        dvpFreeBuffer(playback_texture_handle_);
    }
    if (device_)
    {
        dvpCloseD3D11Device(device_);
    }
#endif

    SafeReleaseLocal(playback_texture_);
    SafeReleaseLocal(device_);
}

bool NvidiaPinnedMemoryAllocator::IsSupported()
{
#if defined(HAVE_NVIDIA_GPUDIRECT) && defined(_MSC_VER)
    return true;
#else
    return false;
#endif
}

bool NvidiaPinnedMemoryAllocator::transferFrame(void* address)
{
#if defined(HAVE_NVIDIA_GPUDIRECT) && defined(_MSC_VER)
    if (!available_)
    {
        return false;
    }

    auto& transfer = transfers_[address];
    if (!transfer)
    {
        transfer = std::make_unique<TransferSession>(*this, address);
    }
    return transfer->performTransfer(playback_texture_handle_, device_, buffer_size_);
#else
    (void)address;
    return false;
#endif
}

void NvidiaPinnedMemoryAllocator::waitSyncComplete(void* address)
{
    auto it = transfers_.find(address);
    if (it != transfers_.end())
    {
        it->second->waitSyncComplete();
    }
}

void NvidiaPinnedMemoryAllocator::endSyncComplete(void* address)
{
    auto it = transfers_.find(address);
    if (it != transfers_.end())
    {
        it->second->endSyncComplete();
    }
}

HRESULT STDMETHODCALLTYPE NvidiaPinnedMemoryAllocator::QueryInterface(REFIID iid, void** ppvObject)
{
    if (!ppvObject)
    {
        return E_POINTER;
    }
    if (iid == IID_IUnknown || iid == IID_IDeckLinkVideoBufferAllocator)
    {
        *ppvObject = static_cast<IDeckLinkVideoBufferAllocator*>(this);
        AddRef();
        return S_OK;
    }
    *ppvObject = nullptr;
    return E_NOINTERFACE;
}

ULONG STDMETHODCALLTYPE NvidiaPinnedMemoryAllocator::AddRef()
{
    return ++ref_count_;
}

ULONG STDMETHODCALLTYPE NvidiaPinnedMemoryAllocator::Release()
{
    const ULONG count = --ref_count_;
    if (count == 0)
    {
        delete this;
    }
    return count;
}

HRESULT STDMETHODCALLTYPE NvidiaPinnedMemoryAllocator::AllocateVideoBuffer(IDeckLinkVideoBuffer** allocatedBuffer)
{
    if (!allocatedBuffer)
    {
        return E_POINTER;
    }

    std::shared_ptr<void> shared_buffer;
    auto deleter = [this](void* buffer)
    {
        if (frame_cache_.size() < cache_size_)
        {
            frame_cache_.push_back(buffer);
        }
        else
        {
            unpinAddress(buffer);
            VirtualFree(buffer, 0, MEM_RELEASE);
        }
    };

    if (frame_cache_.empty())
    {
        void* mem = VirtualAlloc(nullptr, buffer_size_, MEM_COMMIT | MEM_RESERVE | MEM_WRITE_WATCH, PAGE_READWRITE);
        if (!mem)
        {
            return E_OUTOFMEMORY;
        }
        shared_buffer = std::shared_ptr<void>(mem, deleter);
    }
    else
    {
        shared_buffer = std::shared_ptr<void>(frame_cache_.back(), deleter);
        frame_cache_.pop_back();
    }

    *allocatedBuffer = new DeckLinkPinnedVideoBuffer(std::move(shared_buffer), this);
    return S_OK;
}

void NvidiaPinnedMemoryAllocator::unpinAddress(void* address)
{
    auto it = transfers_.find(address);
    if (it != transfers_.end())
    {
        transfers_.erase(it);
    }
}
