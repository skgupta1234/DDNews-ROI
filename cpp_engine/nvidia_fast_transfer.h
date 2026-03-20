#pragma once

#include <windows.h>
#include <d3d11.h>
#include <atomic>
#include <memory>
#include <unordered_map>
#include <vector>

#include "DeckLinkAPI.h"

#if defined(HAVE_NVIDIA_GPUDIRECT) && defined(_MSC_VER)
#include <DVPAPI.h>
#include <dvpapi_d3d11.h>
#endif

class NvidiaPinnedMemoryAllocator;

class DeckLinkPinnedVideoBuffer final : public IDeckLinkVideoBuffer
{
public:
    DeckLinkPinnedVideoBuffer(std::shared_ptr<void> buffer, NvidiaPinnedMemoryAllocator* parent);

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppvObject) override;
    ULONG STDMETHODCALLTYPE AddRef() override;
    ULONG STDMETHODCALLTYPE Release() override;

    HRESULT STDMETHODCALLTYPE GetBytes(void** buffer) override;
    HRESULT STDMETHODCALLTYPE StartAccess(BMDBufferAccessFlags flags) override;
    HRESULT STDMETHODCALLTYPE EndAccess(BMDBufferAccessFlags flags) override;

private:
    ~DeckLinkPinnedVideoBuffer() = default;

    std::atomic<ULONG> ref_count_{1};
    std::shared_ptr<void> buffer_;
    NvidiaPinnedMemoryAllocator* parent_ = nullptr;
};

class NvidiaPinnedMemoryAllocator final : public IDeckLinkVideoBufferAllocator
{
public:
    NvidiaPinnedMemoryAllocator(
        ID3D11Device* device,
        ID3D11Texture2D* playback_texture,
        unsigned width,
        unsigned height,
        unsigned buffer_size,
        unsigned cache_size);
    ~NvidiaPinnedMemoryAllocator();

    static bool IsSupported();

    bool transferFrame(void* address);
    void waitSyncComplete(void* address);
    void endSyncComplete(void* address);

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID iid, void** ppvObject) override;
    ULONG STDMETHODCALLTYPE AddRef() override;
    ULONG STDMETHODCALLTYPE Release() override;

    HRESULT STDMETHODCALLTYPE AllocateVideoBuffer(IDeckLinkVideoBuffer** allocatedBuffer) override;

private:
    struct TransferSession;
    void unpinAddress(void* address);

    std::atomic<ULONG> ref_count_{1};
    ID3D11Device* device_ = nullptr;
    ID3D11Texture2D* playback_texture_ = nullptr;
    unsigned width_ = 0;
    unsigned height_ = 0;
    unsigned buffer_size_ = 0;
    unsigned cache_size_ = 0;
    bool available_ = false;
    std::vector<void*> frame_cache_;
    std::unordered_map<void*, std::unique_ptr<TransferSession>> transfers_;

#if defined(HAVE_NVIDIA_GPUDIRECT) && defined(_MSC_VER)
    DVPBufferHandle playback_texture_handle_ = 0;
    uint32_t buffer_addr_alignment_ = 0;
    uint32_t buffer_gpu_stride_alignment_ = 0;
    uint32_t semaphore_addr_alignment_ = 0;
    uint32_t semaphore_alloc_size_ = 0;
    uint32_t semaphore_payload_offset_ = 0;
    uint32_t semaphore_payload_size_ = 0;
#endif
};
