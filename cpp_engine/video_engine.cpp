#define VIDEO_ENGINE_EXPORTS  // Add this line FIRST

#include "video_engine.h"
#include "screen_capture.h"
#include "nvidia_fast_transfer.h"
#include "DeckLinkAPI.h"
#include <d3d11_1.h>
#include <array>
#include <mutex>
#include <memory>
#include <thread>
#include <chrono>
#include <atomic>
#include <condition_variable>
#include <vector>
#include <string>
#include <cstring>
#include <algorithm>
#include <comdef.h>
#include <oleauto.h>
#include <cmath>

enum class ProcessingPreference {
    CPU = 0,
    IGPU = 1,
    DGPU = 2
};

enum class OutputTimecodeMode {
    None = 0,
    RP188VITC1 = 1,
    RP188Any = 2
};

// QRect simplification (since we can't use Qt in C++ engine)
struct QRect {
    int x_, y_, width_, height_;
    QRect(int x=0, int y=0, int w=0, int h=0) : x_(x), y_(y), width_(w), height_(h) {}
    int x() const { return x_; }
    int y() const { return y_; }
    int width() const { return width_; }
    int height() const { return height_; }
};

struct QSize {
    int width_, height_;
    QSize(int w=0, int h=0) : width_(w), height_(h) {}
    int width() const { return width_; }
    int height() const { return height_; }
};

template <typename T>
static void SafeRelease(T*& ptr)
{
    if (ptr)
    {
        ptr->Release();
        ptr = nullptr;
    }
}

class VideoProcessor {
public:
    ~VideoProcessor()
    {
        release();
    }

    bool initialize(ID3D11Device* device, ID3D11DeviceContext* context)
    {
        std::lock_guard<std::mutex> lock(processor_mutex_);
        releaseUnlocked();
        device_ = device;
        context_ = context;
        if (device_)
        {
            device_->AddRef();
        }
        if (context_)
        {
            context_->AddRef();
        }

        IDXGIDevice* dxgi_device = nullptr;
        IDXGIAdapter* adapter = nullptr;
        DXGI_ADAPTER_DESC adapter_desc{};
        if (device_ &&
            device_->QueryInterface(__uuidof(IDXGIDevice), reinterpret_cast<void**>(&dxgi_device)) == S_OK &&
            dxgi_device->GetAdapter(&adapter) == S_OK &&
            adapter->GetDesc(&adapter_desc) == S_OK)
        {
            is_intel_gpu_ = (adapter_desc.VendorId == 0x8086);
            is_nvidia_gpu_ = (adapter_desc.VendorId == 0x10DE);
            is_discrete_gpu_ = !is_intel_gpu_ && adapter_desc.DedicatedVideoMemory > 0;
        }

        SafeRelease(adapter);
        SafeRelease(dxgi_device);

        if (!device_ || !context_)
        {
            return false;
        }

        if (device_->QueryInterface(__uuidof(ID3D11VideoDevice), reinterpret_cast<void**>(&video_device_)) != S_OK)
        {
            return false;
        }

        if (context_->QueryInterface(__uuidof(ID3D11VideoContext), reinterpret_cast<void**>(&video_context_)) != S_OK)
        {
            return false;
        }

        return true;
    }

    void release()
    {
        std::lock_guard<std::mutex> lock(processor_mutex_);
        releaseUnlocked();
    }

private:
    void releaseUnlocked()
    {
        SafeRelease(staging_yuy2_);
        SafeRelease(yuy2_texture_);
        SafeRelease(latest_source_texture_);
        SafeRelease(output_view_);
        SafeRelease(input_view_);
        SafeRelease(video_processor_);
        SafeRelease(video_enumerator_);
        SafeRelease(video_context_);
        SafeRelease(video_device_);
        SafeRelease(context_);
        SafeRelease(device_);
        cached_src_width_ = 0;
        cached_src_height_ = 0;
        cached_dst_width_ = 0;
        cached_dst_height_ = 0;
        latest_src_width_ = 0;
        latest_src_height_ = 0;
        is_intel_gpu_ = false;
        is_nvidia_gpu_ = false;
        is_discrete_gpu_ = false;
    }

public:
    void setROI(const QRect& roi)
    {
        std::lock_guard<std::mutex> lock(processor_mutex_);
        roi_ = roi;
    }

    void setPreference(ProcessingPreference preference)
    {
        std::lock_guard<std::mutex> lock(processor_mutex_);
        preference_ = preference;
    }

    void setOutputSize(const QSize& size)
    {
        std::lock_guard<std::mutex> lock(processor_mutex_);
        output_size_ = size;
    }

    bool isIntelGpu() const
    {
        std::lock_guard<std::mutex> lock(processor_mutex_);
        return is_intel_gpu_;
    }
    bool isDiscreteGpu() const
    {
        std::lock_guard<std::mutex> lock(processor_mutex_);
        return is_discrete_gpu_;
    }
    bool isNvidiaGpu() const
    {
        std::lock_guard<std::mutex> lock(processor_mutex_);
        return is_nvidia_gpu_;
    }
    int activeBackend() const
    {
        std::lock_guard<std::mutex> lock(processor_mutex_);
        return activeBackendUnlocked();
    }
    bool supportsGpuProcessing() const
    {
        std::lock_guard<std::mutex> lock(processor_mutex_);
        return supportsGpuProcessingUnlocked();
    }

    bool processToUyvy(
        void* dst_bytes,
        int dst_width,
        int dst_height,
        int dst_row_bytes)
    {
        std::lock_guard<std::mutex> lock(processor_mutex_);
        if (!supportsGpuProcessingUnlocked() || !latest_source_texture_)
        {
            return false;
        }

        if (!ensureResources(latest_source_texture_, latest_src_width_, latest_src_height_, dst_width, dst_height))
        {
            return false;
        }

        RECT src_rect = {
            std::max(0, std::min(roi_.x(), latest_src_width_ - 1)),
            std::max(0, std::min(roi_.y(), latest_src_height_ - 1)),
            std::max(1, std::min(roi_.x() + roi_.width(), latest_src_width_)),
            std::max(1, std::min(roi_.y() + roi_.height(), latest_src_height_))
        };
        RECT dst_rect = {0, 0, dst_width, dst_height};

        D3D11_VIDEO_PROCESSOR_STREAM stream{};
        stream.Enable = TRUE;
        stream.OutputIndex = 0;
        stream.InputFrameOrField = 0;
        stream.PastFrames = 0;
        stream.FutureFrames = 0;
        stream.pInputSurface = input_view_;

        video_context_->VideoProcessorSetStreamFrameFormat(video_processor_, 0, D3D11_VIDEO_FRAME_FORMAT_PROGRESSIVE);
        video_context_->VideoProcessorSetStreamSourceRect(video_processor_, 0, TRUE, &src_rect);
        video_context_->VideoProcessorSetStreamDestRect(video_processor_, 0, TRUE, &dst_rect);
        video_context_->VideoProcessorSetOutputTargetRect(video_processor_, TRUE, &dst_rect);
        video_context_->VideoProcessorBlt(video_processor_, output_view_, 0, 1, &stream);

        context_->CopyResource(staging_yuy2_, yuy2_texture_);

        D3D11_MAPPED_SUBRESOURCE mapped{};
        if (context_->Map(staging_yuy2_, 0, D3D11_MAP_READ, 0, &mapped) != S_OK)
        {
            return false;
        }

        const uint8_t* src = static_cast<const uint8_t*>(mapped.pData);
        uint8_t* dst = static_cast<uint8_t*>(dst_bytes);
        for (int y = 0; y < dst_height; ++y)
        {
            const uint8_t* src_row = src + static_cast<size_t>(y) * mapped.RowPitch;
            uint8_t* dst_row = dst + static_cast<size_t>(y) * dst_row_bytes;
            for (int x = 0; x < dst_width; x += 2)
            {
                // YUY2: Y0 U Y1 V -> UYVY: U Y0 V Y1
                dst_row[x * 2 + 0] = src_row[x * 2 + 1];
                dst_row[x * 2 + 1] = src_row[x * 2 + 0];
                dst_row[x * 2 + 2] = src_row[x * 2 + 3];
                dst_row[x * 2 + 3] = src_row[x * 2 + 2];
            }
        }

        context_->Unmap(staging_yuy2_, 0);
        return true;
    }

    bool renderToBgraTexture(ID3D11Texture2D** texture, int dst_width, int dst_height)
    {
        if (!texture)
        {
            return false;
        }

        std::lock_guard<std::mutex> lock(processor_mutex_);
        if (!supportsGpuProcessingUnlocked() || !latest_source_texture_)
        {
            return false;
        }

        if (!ensureResources(latest_source_texture_, latest_src_width_, latest_src_height_, dst_width, dst_height))
        {
            return false;
        }

        if (!blitToOutputViewUnlocked(bgra_output_view_))
        {
            return false;
        }

        *texture = bgra_texture_;
        if (*texture)
        {
            (*texture)->AddRef();
        }
        return *texture != nullptr;
    }

    void updateSourceTexture(ID3D11Texture2D* source_texture, int src_width, int src_height)
    {
        std::lock_guard<std::mutex> lock(processor_mutex_);
        if (!supportsGpuProcessingUnlocked() || !source_texture)
        {
            return;
        }

        if (!latest_source_texture_ || latest_src_width_ != src_width || latest_src_height_ != src_height)
        {
            SafeRelease(latest_source_texture_);

            D3D11_TEXTURE2D_DESC desc{};
            source_texture->GetDesc(&desc);
            desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
            desc.Usage = D3D11_USAGE_DEFAULT;
            desc.CPUAccessFlags = 0;
            desc.MiscFlags = 0;
            if (device_->CreateTexture2D(&desc, nullptr, &latest_source_texture_) != S_OK)
            {
                return;
            }

            latest_src_width_ = src_width;
            latest_src_height_ = src_height;
        }

        context_->CopyResource(latest_source_texture_, source_texture);
    }

    bool ensureResources(
        ID3D11Texture2D* source_texture,
        int src_width,
        int src_height,
        int dst_width,
        int dst_height)
    {
        if (video_enumerator_ &&
            cached_src_width_ == src_width &&
            cached_src_height_ == src_height &&
            cached_dst_width_ == dst_width &&
            cached_dst_height_ == dst_height)
        {
            return refreshInputView(source_texture);
        }

        SafeRelease(staging_yuy2_);
        SafeRelease(yuy2_texture_);
        SafeRelease(bgra_texture_);
        SafeRelease(output_view_);
        SafeRelease(bgra_output_view_);
        SafeRelease(input_view_);
        SafeRelease(video_processor_);
        SafeRelease(video_enumerator_);

        D3D11_VIDEO_PROCESSOR_CONTENT_DESC content_desc{};
        content_desc.InputFrameFormat = D3D11_VIDEO_FRAME_FORMAT_PROGRESSIVE;
        content_desc.InputWidth = src_width;
        content_desc.InputHeight = src_height;
        content_desc.OutputWidth = dst_width;
        content_desc.OutputHeight = dst_height;
        content_desc.Usage = D3D11_VIDEO_USAGE_PLAYBACK_NORMAL;

        if (video_device_->CreateVideoProcessorEnumerator(&content_desc, &video_enumerator_) != S_OK)
        {
            return false;
        }

        if (video_device_->CreateVideoProcessor(video_enumerator_, 0, &video_processor_) != S_OK)
        {
            return false;
        }

        if (!refreshInputView(source_texture))
        {
            return false;
        }

        D3D11_TEXTURE2D_DESC output_desc{};
        output_desc.Width = static_cast<UINT>(dst_width);
        output_desc.Height = static_cast<UINT>(dst_height);
        output_desc.MipLevels = 1;
        output_desc.ArraySize = 1;
        output_desc.Format = DXGI_FORMAT_YUY2;
        output_desc.SampleDesc.Count = 1;
        output_desc.Usage = D3D11_USAGE_DEFAULT;
        output_desc.BindFlags = D3D11_BIND_RENDER_TARGET;

        if (device_->CreateTexture2D(&output_desc, nullptr, &yuy2_texture_) != S_OK)
        {
            return false;
        }

        D3D11_VIDEO_PROCESSOR_OUTPUT_VIEW_DESC output_view_desc{};
        output_view_desc.ViewDimension = D3D11_VPOV_DIMENSION_TEXTURE2D;
        output_view_desc.Texture2D.MipSlice = 0;
        if (video_device_->CreateVideoProcessorOutputView(
                yuy2_texture_,
                video_enumerator_,
                &output_view_desc,
                &output_view_) != S_OK)
        {
            return false;
        }

        D3D11_TEXTURE2D_DESC bgra_desc = output_desc;
        bgra_desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        if (device_->CreateTexture2D(&bgra_desc, nullptr, &bgra_texture_) != S_OK)
        {
            return false;
        }

        if (video_device_->CreateVideoProcessorOutputView(
                bgra_texture_,
                video_enumerator_,
                &output_view_desc,
                &bgra_output_view_) != S_OK)
        {
            return false;
        }

        output_desc.Usage = D3D11_USAGE_STAGING;
        output_desc.BindFlags = 0;
        output_desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        if (device_->CreateTexture2D(&output_desc, nullptr, &staging_yuy2_) != S_OK)
        {
            return false;
        }

        cached_src_width_ = src_width;
        cached_src_height_ = src_height;
        cached_dst_width_ = dst_width;
        cached_dst_height_ = dst_height;
        return true;
    }

    bool refreshInputView(ID3D11Texture2D* source_texture)
    {
        SafeRelease(input_view_);
        D3D11_VIDEO_PROCESSOR_INPUT_VIEW_DESC input_view_desc{};
        input_view_desc.ViewDimension = D3D11_VPIV_DIMENSION_TEXTURE2D;
        input_view_desc.Texture2D.ArraySlice = 0;
        input_view_desc.FourCC = 0;
        return video_device_->CreateVideoProcessorInputView(
                   source_texture,
                   video_enumerator_,
                   &input_view_desc,
                   &input_view_) == S_OK;
    }

    bool blitToOutputViewUnlocked(ID3D11VideoProcessorOutputView* output_view)
    {
        if (!output_view)
        {
            return false;
        }

        RECT src_rect = {
            std::max(0, std::min(roi_.x(), latest_src_width_ - 1)),
            std::max(0, std::min(roi_.y(), latest_src_height_ - 1)),
            std::max(1, std::min(roi_.x() + roi_.width(), latest_src_width_)),
            std::max(1, std::min(roi_.y() + roi_.height(), latest_src_height_))
        };
        RECT dst_rect = {0, 0, output_size_.width(), output_size_.height()};

        D3D11_VIDEO_PROCESSOR_STREAM stream{};
        stream.Enable = TRUE;
        stream.pInputSurface = input_view_;
        stream.PastFrames = 0;
        stream.FutureFrames = 0;

        video_context_->VideoProcessorSetStreamFrameFormat(video_processor_, 0, D3D11_VIDEO_FRAME_FORMAT_PROGRESSIVE);
        video_context_->VideoProcessorSetStreamSourceRect(video_processor_, 0, TRUE, &src_rect);
        video_context_->VideoProcessorSetStreamDestRect(video_processor_, 0, TRUE, &dst_rect);
        video_context_->VideoProcessorSetOutputTargetRect(video_processor_, TRUE, &dst_rect);
        return video_context_->VideoProcessorBlt(video_processor_, output_view, 0, 1, &stream) == S_OK;
    }

private:
    ID3D11Device* device_ = nullptr;
    ID3D11DeviceContext* context_ = nullptr;
    ID3D11VideoDevice* video_device_ = nullptr;
    ID3D11VideoContext* video_context_ = nullptr;
    ID3D11VideoProcessorEnumerator* video_enumerator_ = nullptr;
    ID3D11VideoProcessor* video_processor_ = nullptr;
    ID3D11VideoProcessorInputView* input_view_ = nullptr;
    ID3D11VideoProcessorOutputView* output_view_ = nullptr;
    ID3D11VideoProcessorOutputView* bgra_output_view_ = nullptr;
    ID3D11Texture2D* yuy2_texture_ = nullptr;
    ID3D11Texture2D* bgra_texture_ = nullptr;
    ID3D11Texture2D* staging_yuy2_ = nullptr;
    ID3D11Texture2D* latest_source_texture_ = nullptr;
    QRect roi_{0, 0, 1920, 1080};
    QSize output_size_{1920, 1080};
    ProcessingPreference preference_ = ProcessingPreference::CPU;
    int cached_src_width_ = 0;
    int cached_src_height_ = 0;
    int cached_dst_width_ = 0;
    int cached_dst_height_ = 0;
    int latest_src_width_ = 0;
    int latest_src_height_ = 0;
    bool is_intel_gpu_ = false;
    bool is_nvidia_gpu_ = false;
    bool is_discrete_gpu_ = false;
    mutable std::mutex processor_mutex_;

    bool supportsGpuProcessingUnlocked() const
    {
        return activeBackendUnlocked() != 0 && video_device_ && video_context_;
    }

    int activeBackendUnlocked() const
    {
        if (!video_device_ || !video_context_)
        {
            return 0;
        }

        switch (preference_)
        {
        case ProcessingPreference::IGPU:
            return is_intel_gpu_ ? 1 : 0;
        case ProcessingPreference::DGPU:
            return is_discrete_gpu_ ? 2 : 0;
        case ProcessingPreference::CPU:
        default:
            return 0;
        }
    }
};

class DeckLinkOutput {
public:
    std::vector<std::string> enumerateDevices();
    bool startOutput(int device_index, QSize size, int display_mode, int pixel_format, int buffer_size,
        bool sdi_level_a, bool audio_enabled, int audio_channels, int timecode_mode);
    void stopOutput();
    int queuedFrames() const { return queued_frame_count_.load(); }

private:
    friend class ScheduledPlaybackCallback;

    struct StartRequest
    {
        int device_index = 0;
        QSize size;
        int display_mode = static_cast<int>(bmdModeHD1080p25);
        int pixel_format = 0;
        int buffer_size = 3;
        bool sdi_level_a = false;
        bool audio_enabled = false;
        int audio_channels = 2;
        int timecode_mode = 0;
    };

    void outputThreadMain(StartRequest request);

    std::thread output_thread_;
    std::mutex state_mutex_;
    std::condition_variable start_cv_;
    std::condition_variable frame_cv_;
    bool start_completed_ = false;
    bool start_success_ = false;
    std::atomic<bool> stop_requested_{false};
    std::atomic<int> free_frame_count_{0};
    std::atomic<int> queued_frame_count_{0};
    std::array<IDeckLinkMutableVideoFrame_v14_2_1*, 2> scheduled_frames_ = {nullptr, nullptr};
    std::array<std::atomic<bool>, 2> frame_available_ = {true, true};
    std::chrono::steady_clock::time_point last_frame_completed_{};
    std::string thread_error_;
};

// Global engine state
struct EngineState
{
    std::unique_ptr<ScreenCapture> capture;
    std::unique_ptr<VideoProcessor> processor;
    std::unique_ptr<DeckLinkOutput> output;

    std::mutex mutex;
    std::atomic<bool> initialized{false};
    std::atomic<bool> capturing{false};
    std::atomic<bool> output_running{false};
    std::atomic<bool> capture_stop_requested{false};
    std::thread capture_thread;

    // Preview buffer (RGB)
    std::vector<uint8_t> preview_buffer;
    int preview_width = 0;
    int preview_height = 0;
    std::mutex preview_mutex;
    std::chrono::steady_clock::time_point last_preview_update{};
    std::chrono::steady_clock::time_point last_capture_heartbeat{};

    // Performance tracking
    std::chrono::steady_clock::time_point last_capture_time;
    float capture_fps = 0.0f;
    float output_fps = 0.0f;

    // Error handling
    std::string last_error;

    // Settings
    struct
    {
        int capture_fps = 60;
        int output_fps = 25;
        int output_width = 1920;
        int output_height = 1080;
        int output_display_mode = static_cast<int>(bmdModeHD1080p25);
        int processing_preference = static_cast<int>(ProcessingPreference::CPU);
        bool sdi_level_a = false;
        bool audio_enabled = false;
        int audio_channels = 2;
        int timecode_mode = static_cast<int>(OutputTimecodeMode::None);
        QRect roi;
    } settings;

    EngineState() { settings.roi = QRect(0, 0, 1920, 1080); }
};

static EngineState g_engine;

// Helper to set error
static void SetLastError(const std::string &error)
{
    g_engine.last_error = error;
}

static void ClearLastError()
{
    g_engine.last_error.clear();
}

static std::string BstrToUtf8(BSTR value)
{
    if (!value)
    {
        return {};
    }

    const int wide_len = SysStringLen(value);
    const int utf8_len = WideCharToMultiByte(CP_UTF8, 0, value, wide_len, nullptr, 0, nullptr, nullptr);
    std::string result(static_cast<size_t>(utf8_len), '\0');
    if (utf8_len > 0)
    {
        WideCharToMultiByte(CP_UTF8, 0, value, wide_len, result.data(), utf8_len, nullptr, nullptr);
    }
    return result;
}

struct DeckLinkDeviceInfo
{
    std::string display_name;
    int subdevice_index = -1;
    bool supports_capture = false;
    bool supports_playback = false;
    bool active = true;
};

static std::vector<DeckLinkDeviceInfo> EnumerateDeckLinkDeviceInfo(bool playback_only)
{
    std::vector<DeckLinkDeviceInfo> devices;
    const HRESULT init_result = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    const bool should_uninitialize = SUCCEEDED(init_result);

    IDeckLinkIterator* decklink_iterator = nullptr;
    HRESULT result = CoCreateInstance(
        CLSID_CDeckLinkIterator,
        nullptr,
        CLSCTX_ALL,
        IID_IDeckLinkIterator,
        reinterpret_cast<void**>(&decklink_iterator));

    if (result != S_OK || decklink_iterator == nullptr)
    {
        if (should_uninitialize)
        {
            CoUninitialize();
        }
        return devices;
    }

    IDeckLink* decklink = nullptr;
    while (decklink_iterator->Next(&decklink) == S_OK)
    {
        DeckLinkDeviceInfo info;

        BSTR name_bstr = nullptr;
        if (decklink->GetModelName(&name_bstr) == S_OK && name_bstr != nullptr)
        {
            info.display_name = BstrToUtf8(name_bstr);
            SysFreeString(name_bstr);
        }
        else
        {
            info.display_name = "DeckLink";
        }

        IDeckLinkProfileAttributes* attributes = nullptr;
        if (decklink->QueryInterface(IID_IDeckLinkProfileAttributes, reinterpret_cast<void**>(&attributes)) == S_OK && attributes != nullptr)
        {
            int64_t value = 0;
            if (attributes->GetInt(BMDDeckLinkSubDeviceIndex, &value) == S_OK)
            {
                info.subdevice_index = static_cast<int>(value);
            }

            if (attributes->GetInt(BMDDeckLinkVideoIOSupport, &value) == S_OK)
            {
                info.supports_capture = (value & bmdDeviceSupportsCapture) != 0;
                info.supports_playback = (value & bmdDeviceSupportsPlayback) != 0;
            }

            if (attributes->GetInt(BMDDeckLinkDuplex, &value) == S_OK)
            {
                info.active = (value != bmdDuplexInactive);
            }

            attributes->Release();
        }

        std::string suffix;
        if (info.subdevice_index >= 0)
        {
            suffix += " - Port " + std::to_string(info.subdevice_index + 1);
        }
        if (info.supports_playback && info.supports_capture)
        {
            suffix += " [I/O]";
        }
        else if (info.supports_playback)
        {
            suffix += " [Output]";
        }
        else if (info.supports_capture)
        {
            suffix += " [Input]";
        }
        if (!info.active)
        {
            suffix += " [Inactive]";
        }
        info.display_name += suffix;

        const bool keep_device = playback_only ? (info.supports_playback && info.active) : true;
        if (keep_device)
        {
            devices.push_back(info);
        }

        decklink->Release();
    }

    decklink_iterator->Release();
    if (should_uninitialize)
    {
        CoUninitialize();
    }

    return devices;
}

static int ClampByte(int value)
{
    return std::max(0, std::min(255, value));
}

static uint16_t Clamp10Bit(int value)
{
    return static_cast<uint16_t>(std::max(0, std::min(1023, value)));
}

static void RgbToUyvyPair(
    const uint8_t* rgb0,
    const uint8_t* rgb1,
    uint8_t* dst)
{
    const int r0 = rgb0[0];
    const int g0 = rgb0[1];
    const int b0 = rgb0[2];
    const int r1 = rgb1[0];
    const int g1 = rgb1[1];
    const int b1 = rgb1[2];

    const int y0 = ClampByte(((66 * r0 + 129 * g0 + 25 * b0 + 128) >> 8) + 16);
    const int y1 = ClampByte(((66 * r1 + 129 * g1 + 25 * b1 + 128) >> 8) + 16);

    const int avg_r = (r0 + r1) / 2;
    const int avg_g = (g0 + g1) / 2;
    const int avg_b = (b0 + b1) / 2;
    const int u = ClampByte(((-38 * avg_r - 74 * avg_g + 112 * avg_b + 128) >> 8) + 128);
    const int v = ClampByte(((112 * avg_r - 94 * avg_g - 18 * avg_b + 128) >> 8) + 128);

    dst[0] = static_cast<uint8_t>(u);
    dst[1] = static_cast<uint8_t>(y0);
    dst[2] = static_cast<uint8_t>(v);
    dst[3] = static_cast<uint8_t>(y1);
}

static void RgbToYuv10Pair(
    const uint8_t* rgb0,
    const uint8_t* rgb1,
    uint16_t& u,
    uint16_t& y0,
    uint16_t& v,
    uint16_t& y1)
{
    const int r0 = rgb0[0];
    const int g0 = rgb0[1];
    const int b0 = rgb0[2];
    const int r1 = rgb1[0];
    const int g1 = rgb1[1];
    const int b1 = rgb1[2];

    const int y0_8 = ClampByte(((66 * r0 + 129 * g0 + 25 * b0 + 128) >> 8) + 16);
    const int y1_8 = ClampByte(((66 * r1 + 129 * g1 + 25 * b1 + 128) >> 8) + 16);

    const int avg_r = (r0 + r1) / 2;
    const int avg_g = (g0 + g1) / 2;
    const int avg_b = (b0 + b1) / 2;
    const int u_8 = ClampByte(((-38 * avg_r - 74 * avg_g + 112 * avg_b + 128) >> 8) + 128);
    const int v_8 = ClampByte(((112 * avg_r - 94 * avg_g - 18 * avg_b + 128) >> 8) + 128);

    y0 = Clamp10Bit(y0_8 << 2);
    y1 = Clamp10Bit(y1_8 << 2);
    u = Clamp10Bit(u_8 << 2);
    v = Clamp10Bit(v_8 << 2);
}

static void FillUyvyBlack(void* bytes, int width, int height, int row_bytes)
{
    uint8_t* dst = static_cast<uint8_t*>(bytes);
    for (int y = 0; y < height; ++y)
    {
        uint8_t* row = dst + y * row_bytes;
        for (int x = 0; x < width; x += 2)
        {
            row[x * 2 + 0] = 128;
            row[x * 2 + 1] = 16;
            row[x * 2 + 2] = 128;
            row[x * 2 + 3] = 16;
        }
    }
}

static void FillV210Black(void* bytes, int width, int height, int row_bytes)
{
    uint8_t* dst = static_cast<uint8_t*>(bytes);
    const uint32_t black_word0 = 0x20004000u;
    const uint32_t black_word1 = 0x04020040u;
    const uint32_t black_word2 = 0x20004000u;
    const uint32_t black_word3 = 0x04020040u;

    for (int y = 0; y < height; ++y)
    {
        uint32_t* row = reinterpret_cast<uint32_t*>(dst + y * row_bytes);
        for (int x = 0; x < width; x += 6)
        {
            row[0] = black_word0;
            row[1] = black_word1;
            row[2] = black_word2;
            row[3] = black_word3;
            row += 4;
        }
    }
}

static void FillBgraBlack(void* bytes, int width, int height, int row_bytes)
{
    uint8_t* dst = static_cast<uint8_t*>(bytes);
    for (int y = 0; y < height; ++y)
    {
        std::memset(dst + y * row_bytes, 0, static_cast<size_t>(width) * 4);
    }
}

static bool UpdatePreviewFromCapture(ScreenCapture& capture)
{
    if (!capture.captureFrame(16))
    {
        return false;
    }

    if (!capture.copyToStaging())
    {
        capture.releaseFrame();
        return false;
    }

    const BYTE* data = capture.getImageData();
    const int src_w = capture.getWidth();
    const int src_h = capture.getHeight();
    const int stride = capture.getRowPitch();
    const int preview_w = 1920;
    const int preview_h = 1080;
    const size_t preview_size = static_cast<size_t>(preview_w) * static_cast<size_t>(preview_h) * 3;

    {
        std::lock_guard<std::mutex> lock(g_engine.preview_mutex);
        if (g_engine.preview_buffer.size() != preview_size)
        {
            g_engine.preview_buffer.resize(preview_size);
        }

        g_engine.preview_width = preview_w;
        g_engine.preview_height = preview_h;

        for (int y = 0; y < preview_h; ++y)
        {
            float src_y = (y + 0.5f) * src_h / preview_h - 0.5f;
            src_y = std::max(0.0f, std::min(static_cast<float>(src_h - 1), src_y));

            const int y0 = static_cast<int>(src_y);
            const int y1 = std::min(y0 + 1, src_h - 1);
            const float wy1 = src_y - y0;
            const float wy0 = 1.0f - wy1;

            for (int x = 0; x < preview_w; ++x)
            {
                float src_x = (x + 0.5f) * src_w / preview_w - 0.5f;
                src_x = std::max(0.0f, std::min(static_cast<float>(src_w - 1), src_x));

                const int x0 = static_cast<int>(src_x);
                const int x1 = std::min(x0 + 1, src_w - 1);
                const float wx1 = src_x - x0;
                const float wx0 = 1.0f - wx1;

                const BYTE* p00 = data + y0 * stride + x0 * 4;
                const BYTE* p01 = data + y0 * stride + x1 * 4;
                const BYTE* p10 = data + y1 * stride + x0 * 4;
                const BYTE* p11 = data + y1 * stride + x1 * 4;

                const float b = (p00[0] * wx0 + p01[0] * wx1) * wy0 +
                                (p10[0] * wx0 + p11[0] * wx1) * wy1;
                const float g = (p00[1] * wx0 + p01[1] * wx1) * wy0 +
                                (p10[1] * wx0 + p11[1] * wx1) * wy1;
                const float r = (p00[2] * wx0 + p01[2] * wx1) * wy0 +
                                (p10[2] * wx0 + p11[2] * wx1) * wy1;

                BYTE* dst = g_engine.preview_buffer.data() + (y * preview_w + x) * 3;
                dst[0] = static_cast<BYTE>(r);
                dst[1] = static_cast<BYTE>(g);
                dst[2] = static_cast<BYTE>(b);
            }
        }

        g_engine.last_preview_update = std::chrono::steady_clock::now();
    }

    if (g_engine.processor)
    {
        g_engine.processor->updateSourceTexture(capture.getGpuTexture(), src_w, src_h);
    }

    capture.unmapStaging();
    capture.releaseFrame();

    const auto now = std::chrono::steady_clock::now();
    const auto elapsed = std::chrono::duration_cast<std::chrono::microseconds>(now - g_engine.last_capture_time).count();
    if (elapsed > 0)
    {
        g_engine.capture_fps = 1000000.0f / static_cast<float>(elapsed);
    }
    g_engine.last_capture_time = now;
    return true;
}

static void CaptureThreadMain()
{
    int consecutive_failures = 0;
    auto last_success = std::chrono::steady_clock::now();

    while (!g_engine.capture_stop_requested.load())
    {
        g_engine.last_capture_heartbeat = std::chrono::steady_clock::now();

        ScreenCapture* capture = nullptr;
        int target_fps = 60;
        {
            std::lock_guard<std::mutex> lock(g_engine.mutex);
            capture = g_engine.capture.get();
            target_fps = std::max(1, g_engine.settings.capture_fps);
        }

        if (!capture)
        {
            break;
        }

        if (UpdatePreviewFromCapture(*capture))
        {
            consecutive_failures = 0;
            last_success = std::chrono::steady_clock::now();
            continue;
        }

        ++consecutive_failures;
        const auto now = std::chrono::steady_clock::now();
        if (consecutive_failures >= 5 ||
            std::chrono::duration_cast<std::chrono::milliseconds>(now - last_success).count() > 1000)
        {
            capture->recover();
            consecutive_failures = 0;
            last_success = now;
        }

        std::this_thread::sleep_for(std::chrono::milliseconds(std::max(1, 1000 / target_fps)));
    }
}

static bool SnapshotPreviewFrame(std::vector<uint8_t>& frame_rgb, int& width, int& height, QRect& roi)
{
    std::lock_guard<std::mutex> preview_lock(g_engine.preview_mutex);
    if (g_engine.preview_buffer.empty() || g_engine.preview_width <= 0 || g_engine.preview_height <= 0)
    {
        return false;
    }

    const auto heartbeat_age_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now() - g_engine.last_capture_heartbeat).count();
    if (g_engine.capturing.load() && heartbeat_age_ms > 1500)
    {
        return false;
    }

    frame_rgb = g_engine.preview_buffer;
    width = g_engine.preview_width;
    height = g_engine.preview_height;

    {
        std::lock_guard<std::mutex> engine_lock(g_engine.mutex);
        roi = g_engine.settings.roi;
    }

    return true;
}

static void CopyPreviewToUyvyFrame(
    const std::vector<uint8_t>& frame_rgb,
    int src_width,
    int src_height,
    const QRect& roi,
    void* dst_bytes,
    int dst_width,
    int dst_height,
    int dst_row_bytes)
{
    if (frame_rgb.empty() || src_width <= 0 || src_height <= 0)
    {
        FillUyvyBlack(dst_bytes, dst_width, dst_height, dst_row_bytes);
        return;
    }

    const int roi_x = std::max(0, std::min(roi.x(), src_width - 1));
    const int roi_y = std::max(0, std::min(roi.y(), src_height - 1));
    const int roi_w = std::max(1, std::min(roi.width(), src_width - roi_x));
    const int roi_h = std::max(1, std::min(roi.height(), src_height - roi_y));

    auto sample_pixel = [&](int out_x, int out_y) -> const uint8_t*
    {
        const double u = (static_cast<double>(out_x) + 0.5) / std::max(1, dst_width);
        const double v = (static_cast<double>(out_y) + 0.5) / std::max(1, dst_height);
        const int src_x = roi_x + std::min(roi_w - 1, static_cast<int>(u * roi_w));
        const int src_y = roi_y + std::min(roi_h - 1, static_cast<int>(v * roi_h));
        return &frame_rgb[(src_y * src_width + src_x) * 3];
    };

    uint8_t* dst = static_cast<uint8_t*>(dst_bytes);
    for (int y = 0; y < dst_height; ++y)
    {
        uint8_t* row = dst + y * dst_row_bytes;
        for (int x = 0; x < dst_width; x += 2)
        {
            const uint8_t* rgb0 = sample_pixel(x, y);
            const uint8_t* rgb1 = sample_pixel(std::min(x + 1, dst_width - 1), y);
            RgbToUyvyPair(rgb0, rgb1, row + x * 2);
        }
    }
}

static void CopyPreviewToV210Frame(
    const std::vector<uint8_t>& frame_rgb,
    int src_width,
    int src_height,
    const QRect& roi,
    void* dst_bytes,
    int dst_width,
    int dst_height,
    int dst_row_bytes)
{
    if (frame_rgb.empty() || src_width <= 0 || src_height <= 0)
    {
        FillV210Black(dst_bytes, dst_width, dst_height, dst_row_bytes);
        return;
    }

    const int roi_x = std::max(0, std::min(roi.x(), src_width - 1));
    const int roi_y = std::max(0, std::min(roi.y(), src_height - 1));
    const int roi_w = std::max(1, std::min(roi.width(), src_width - roi_x));
    const int roi_h = std::max(1, std::min(roi.height(), src_height - roi_y));

    auto sample_pixel = [&](int out_x, int out_y) -> const uint8_t*
    {
        const double u = (static_cast<double>(out_x) + 0.5) / std::max(1, dst_width);
        const double v = (static_cast<double>(out_y) + 0.5) / std::max(1, dst_height);
        const int src_x = roi_x + std::min(roi_w - 1, static_cast<int>(u * roi_w));
        const int src_y = roi_y + std::min(roi_h - 1, static_cast<int>(v * roi_h));
        return &frame_rgb[(src_y * src_width + src_x) * 3];
    };

    uint8_t* dst = static_cast<uint8_t*>(dst_bytes);
    for (int y = 0; y < dst_height; ++y)
    {
        uint32_t* row = reinterpret_cast<uint32_t*>(dst + y * dst_row_bytes);
        for (int x = 0; x < dst_width; x += 6)
        {
            uint16_t u0, y0_0, v0, y0_1;
            uint16_t u2, y2_0, v2, y2_1;
            uint16_t u4, y4_0, v4, y4_1;

            RgbToYuv10Pair(sample_pixel(x, y), sample_pixel(std::min(x + 1, dst_width - 1), y), u0, y0_0, v0, y0_1);
            RgbToYuv10Pair(sample_pixel(std::min(x + 2, dst_width - 1), y), sample_pixel(std::min(x + 3, dst_width - 1), y), u2, y2_0, v2, y2_1);
            RgbToYuv10Pair(sample_pixel(std::min(x + 4, dst_width - 1), y), sample_pixel(std::min(x + 5, dst_width - 1), y), u4, y4_0, v4, y4_1);

            row[0] = static_cast<uint32_t>(u0) | (static_cast<uint32_t>(y0_0) << 10) | (static_cast<uint32_t>(v0) << 20);
            row[1] = static_cast<uint32_t>(y0_1) | (static_cast<uint32_t>(u2) << 10) | (static_cast<uint32_t>(y2_0) << 20);
            row[2] = static_cast<uint32_t>(v2) | (static_cast<uint32_t>(y2_1) << 10) | (static_cast<uint32_t>(u4) << 20);
            row[3] = static_cast<uint32_t>(y4_0) | (static_cast<uint32_t>(v4) << 10) | (static_cast<uint32_t>(y4_1) << 20);
            row += 4;
        }
    }
}

static void CopyPreviewToBgraFrame(
    const std::vector<uint8_t>& preview_rgb,
    int preview_width,
    int preview_height,
    const QRect& roi,
    void* dst_bytes,
    int dst_width,
    int dst_height,
    int dst_row_bytes)
{
    if (preview_rgb.empty() || preview_width <= 0 || preview_height <= 0)
    {
        FillBgraBlack(dst_bytes, dst_width, dst_height, dst_row_bytes);
        return;
    }

    const uint8_t* src = preview_rgb.data();
    uint8_t* dst = static_cast<uint8_t*>(dst_bytes);

    for (int y = 0; y < dst_height; ++y)
    {
        uint8_t* dst_row = dst + y * dst_row_bytes;
        const int src_y = roi.y() + (y * roi.height()) / std::max(1, dst_height);
        for (int x = 0; x < dst_width; ++x)
        {
            const int src_x = roi.x() + (x * roi.width()) / std::max(1, dst_width);
            const int clamped_x = std::clamp(src_x, 0, preview_width - 1);
            const int clamped_y = std::clamp(src_y, 0, preview_height - 1);
            const uint8_t* rgb = src + (clamped_y * preview_width + clamped_x) * 3;
            uint8_t* bgra = dst_row + x * 4;
            bgra[0] = rgb[2];
            bgra[1] = rgb[1];
            bgra[2] = rgb[0];
            bgra[3] = 255;
        }
    }
}

static int RowBytesForDeckLinkPixelFormat(BMDPixelFormat pixel_format, int width)
{
    if (pixel_format == bmdFormat8BitYUV)
    {
        return width * 2;
    }

    if (pixel_format == bmdFormat10BitYUV)
    {
        // v210 packs 48 pixels into 128 bytes.
        const int blocks = (width + 47) / 48;
        return blocks * 128;
    }

    if (pixel_format == bmdFormat8BitBGRA)
    {
        return width * 4;
    }

    return 0;
}

struct DisplayModeInfo
{
    BMDDisplayMode mode = bmdModeUnknown;
    BMDTimeValue frame_duration = 0;
    BMDTimeScale time_scale = 0;
    BMDFieldDominance field_dominance = bmdUnknownFieldDominance;
    BMDDisplayModeFlags flags = bmdDisplayModeColorspaceRec709;
    int width = 0;
    int height = 0;
};

static bool FindMatchingDisplayMode(
    IDeckLinkOutput_v11_4* decklink_output,
    BMDDisplayMode requested_mode,
    DisplayModeInfo& info)
{
    IDeckLinkDisplayModeIterator* iterator = nullptr;
    if (decklink_output->GetDisplayModeIterator(&iterator) != S_OK || iterator == nullptr)
    {
        return false;
    }

    bool found = false;
    IDeckLinkDisplayMode* mode = nullptr;
    while (iterator->Next(&mode) == S_OK)
    {
        if (mode->GetDisplayMode() == requested_mode)
        {
            info.mode = requested_mode;
            info.width = static_cast<int>(mode->GetWidth());
            info.height = static_cast<int>(mode->GetHeight());
            info.field_dominance = mode->GetFieldDominance();
            info.flags = mode->GetFlags();
            mode->GetFrameRate(&info.frame_duration, &info.time_scale);
            found = true;
            mode->Release();
            break;
        }

        mode->Release();
    }

    iterator->Release();
    return found;
}

static int NominalFramesPerSecond(const DisplayModeInfo& mode_info)
{
    if (mode_info.frame_duration <= 0 || mode_info.time_scale <= 0)
    {
        return 25;
    }

    return std::max(1, static_cast<int>(std::lround(
        static_cast<double>(mode_info.time_scale) / static_cast<double>(mode_info.frame_duration))));
}

static BMDTimecodeFormat ResolveTimecodeFormat(OutputTimecodeMode mode)
{
    switch (mode)
    {
    case OutputTimecodeMode::RP188VITC1:
        return bmdTimecodeRP188VITC1;
    case OutputTimecodeMode::RP188Any:
        return bmdTimecodeRP188Any;
    case OutputTimecodeMode::None:
    default:
        return static_cast<BMDTimecodeFormat>(0);
    }
}

class ScheduledPlaybackCallback final : public IDeckLinkVideoOutputCallback_v14_2_1
{
public:
    explicit ScheduledPlaybackCallback(DeckLinkOutput& owner) : owner_(owner) {}

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID iid, LPVOID* ppv) override
    {
        if (ppv == nullptr)
        {
            return E_POINTER;
        }
        if (iid == IID_IUnknown || iid == IID_IDeckLinkVideoOutputCallback_v14_2_1)
        {
            *ppv = static_cast<IDeckLinkVideoOutputCallback_v14_2_1*>(this);
            AddRef();
            return S_OK;
        }
        *ppv = nullptr;
        return E_NOINTERFACE;
    }

    ULONG STDMETHODCALLTYPE AddRef(void) override
    {
        return static_cast<ULONG>(++ref_count_);
    }

    ULONG STDMETHODCALLTYPE Release(void) override
    {
        const ULONG value = static_cast<ULONG>(--ref_count_);
        if (value == 0)
        {
            delete this;
        }
        return value;
    }

    HRESULT STDMETHODCALLTYPE ScheduledFrameCompleted(
        IDeckLinkVideoFrame_v14_2_1* completedFrame,
        BMDOutputFrameCompletionResult /*result*/) override
    {
        for (size_t i = 0; i < owner_.scheduled_frames_.size(); ++i)
        {
            if (owner_.scheduled_frames_[i] == completedFrame)
            {
                owner_.frame_available_[i] = true;
                break;
            }
        }
        owner_.free_frame_count_.fetch_add(1);
        owner_.queued_frame_count_.fetch_sub(1);
        owner_.last_frame_completed_ = std::chrono::steady_clock::now();
        owner_.frame_cv_.notify_one();
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE ScheduledPlaybackHasStopped(void) override
    {
        owner_.frame_cv_.notify_all();
        return S_OK;
    }

private:
    std::atomic<ULONG> ref_count_{1};
    DeckLinkOutput& owner_;
};

std::vector<std::string> DeckLinkOutput::enumerateDevices()
{
    std::vector<std::string> devices;
    for (const auto& info : EnumerateDeckLinkDeviceInfo(false))
    {
        devices.push_back(info.display_name);
    }
    return devices;
}

bool DeckLinkOutput::startOutput(int device_index, QSize size, int display_mode, int pixel_format, int buffer_size,
    bool sdi_level_a, bool audio_enabled, int audio_channels, int timecode_mode)
{
    std::unique_lock<std::mutex> lock(state_mutex_);
    if (output_thread_.joinable())
    {
        thread_error_ = "DeckLink output is already running";
        return false;
    }

    start_completed_ = false;
    start_success_ = false;
    stop_requested_ = false;
    free_frame_count_ = 0;
    queued_frame_count_ = 0;
    last_frame_completed_ = std::chrono::steady_clock::now();
    thread_error_.clear();

    StartRequest request;
    request.device_index = device_index;
    request.size = size;
    request.display_mode = display_mode;
    request.pixel_format = pixel_format;
    request.buffer_size = buffer_size;
    request.sdi_level_a = sdi_level_a;
    request.audio_enabled = audio_enabled;
    request.audio_channels = audio_channels;
    request.timecode_mode = timecode_mode;
    output_thread_ = std::thread(&DeckLinkOutput::outputThreadMain, this, request);

    if (!start_cv_.wait_for(lock, std::chrono::milliseconds(500), [this] { return start_completed_; }))
    {
        thread_error_ = "Timed out while starting DeckLink output.";
        stop_requested_ = true;
    }
    if (!start_success_ && output_thread_.joinable())
    {
        output_thread_.join();
    }

    if (!start_success_)
    {
        SetLastError(thread_error_);
    }
    else
    {
        ClearLastError();
    }

    return start_success_;
}

void DeckLinkOutput::stopOutput()
{
    stop_requested_ = true;
    frame_cv_.notify_all();
    if (output_thread_.joinable())
    {
        output_thread_.join();
    }
}

void DeckLinkOutput::outputThreadMain(StartRequest request)
{
    const HRESULT init_result = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    const bool should_uninitialize = SUCCEEDED(init_result);

    auto fail_start = [&](const std::string& message)
    {
        {
            std::lock_guard<std::mutex> lock(state_mutex_);
            thread_error_ = message;
            start_success_ = false;
            start_completed_ = true;
        }
        start_cv_.notify_one();
        if (should_uninitialize)
        {
            CoUninitialize();
        }
    };

    const auto all_devices = EnumerateDeckLinkDeviceInfo(false);
    if (request.device_index < 0 || request.device_index >= static_cast<int>(all_devices.size()))
    {
        fail_start("Selected DeckLink port is not available.");
        return;
    }

    const auto& selected_info = all_devices[request.device_index];
    if (!selected_info.supports_playback)
    {
        fail_start("The selected DeckLink port is input-only and cannot be used for output.");
        return;
    }
    if (!selected_info.active)
    {
        fail_start("The selected DeckLink port is inactive in the current Blackmagic profile.");
        return;
    }

    const int target_subdevice_index = selected_info.subdevice_index;

    IDeckLinkIterator* iterator = nullptr;
    HRESULT result = CoCreateInstance(
        CLSID_CDeckLinkIterator,
        nullptr,
        CLSCTX_ALL,
        IID_IDeckLinkIterator,
        reinterpret_cast<void**>(&iterator));
    if (result != S_OK || iterator == nullptr)
    {
        fail_start("Failed to create DeckLink device iterator. Check that Desktop Video is installed.");
        return;
    }

    IDeckLink* selected_device = nullptr;
    IDeckLink* current_device = nullptr;
    while (iterator->Next(&current_device) == S_OK)
    {
        bool matches = false;
        IDeckLinkProfileAttributes* attributes = nullptr;
        if (current_device->QueryInterface(IID_IDeckLinkProfileAttributes, reinterpret_cast<void**>(&attributes)) == S_OK && attributes != nullptr)
        {
            int64_t subdevice_value = -1;
            int64_t io_support_value = 0;
            int64_t duplex_value = bmdDuplexInactive;

            attributes->GetInt(BMDDeckLinkSubDeviceIndex, &subdevice_value);
            attributes->GetInt(BMDDeckLinkVideoIOSupport, &io_support_value);
            attributes->GetInt(BMDDeckLinkDuplex, &duplex_value);

            matches =
                static_cast<int>(subdevice_value) == target_subdevice_index &&
                (io_support_value & bmdDeviceSupportsPlayback) != 0 &&
                duplex_value != bmdDuplexInactive;

            attributes->Release();
        }

        if (matches)
        {
            selected_device = current_device;
            break;
        }
        current_device->Release();
    }
    iterator->Release();

    if (selected_device == nullptr)
    {
        fail_start("Selected DeckLink device was not found.");
        return;
    }

    IDeckLinkConfiguration* decklink_config = nullptr;
    selected_device->QueryInterface(IID_IDeckLinkConfiguration, reinterpret_cast<void**>(&decklink_config));

    IDeckLinkStatus* decklink_status = nullptr;
    selected_device->QueryInterface(IID_IDeckLinkStatus, reinterpret_cast<void**>(&decklink_status));

    int64_t busy_state = 0;
    if (decklink_status && decklink_status->GetInt(bmdDeckLinkStatusBusy, &busy_state) == S_OK &&
        (busy_state & bmdDevicePlaybackBusy) != 0)
    {
        if (decklink_status)
        {
            decklink_status->Release();
        }
        if (decklink_config)
        {
            decklink_config->Release();
        }
        selected_device->Release();
        fail_start("The selected DeckLink port is already busy with another playback stream.");
        return;
    }

    IDeckLinkOutput_v11_4* decklink_output = nullptr;
    result = selected_device->QueryInterface(IID_IDeckLinkOutput_v11_4, reinterpret_cast<void**>(&decklink_output));
    if (result != S_OK || decklink_output == nullptr)
    {
        if (decklink_status)
        {
            decklink_status->Release();
        }
        if (decklink_config)
        {
            decklink_config->Release();
        }
        selected_device->Release();
        fail_start("Selected device does not expose the required DeckLink output interface.");
        return;
    }

    if (decklink_config)
    {
        decklink_config->SetFlag(bmdDeckLinkConfigSMPTELevelAOutput, request.sdi_level_a ? TRUE : FALSE);
        decklink_config->SetFlag(bmdDeckLinkConfigOutput1080pAsPsF, FALSE);
    }

    DisplayModeInfo mode_info;
    const BMDDisplayMode display_mode = static_cast<BMDDisplayMode>(request.display_mode);
    if (!FindMatchingDisplayMode(decklink_output, display_mode, mode_info))
    {
        if (decklink_status)
        {
            decklink_status->Release();
        }
        if (decklink_config)
        {
            decklink_config->Release();
        }
        selected_device->Release();
        decklink_output->Release();
        fail_start("The selected DeckLink video standard is not supported by this output.");
        return;
    }

    BMDVideoOutputFlags video_flags = bmdVideoOutputFlagDefault;
    if (request.timecode_mode != static_cast<int>(OutputTimecodeMode::None))
    {
        video_flags = static_cast<BMDVideoOutputFlags>(video_flags | bmdVideoOutputRP188);
    }

    result = decklink_output->EnableVideoOutput(display_mode, video_flags);
    if (result != S_OK)
    {
        if (decklink_status)
        {
            decklink_status->Release();
        }
        if (decklink_config)
        {
            decklink_config->Release();
        }
        selected_device->Release();
        decklink_output->Release();
        fail_start("DeckLink EnableVideoOutput failed for the selected mode.");
        return;
    }

    VideoProcessor* processor = nullptr;
    int processing_preference = static_cast<int>(ProcessingPreference::CPU);
    {
        std::lock_guard<std::mutex> engine_lock(g_engine.mutex);
        processor = g_engine.processor.get();
        processing_preference = g_engine.settings.processing_preference;
    }

    bool use_nvidia_fast_path = false;
    ID3D11Texture2D* nvidia_playback_texture = nullptr;
    NvidiaPinnedMemoryAllocator* nvidia_allocator = nullptr;
#if defined(HAVE_NVIDIA_GPUDIRECT) && defined(_MSC_VER)
    const bool can_try_nvidia_fast_path =
        request.pixel_format == 0 &&
        processor != nullptr &&
        processing_preference == static_cast<int>(ProcessingPreference::DGPU) &&
        processor->isNvidiaGpu() &&
        NvidiaPinnedMemoryAllocator::IsSupported() &&
        processor->renderToBgraTexture(&nvidia_playback_texture, request.size.width(), request.size.height());
#else
    const bool can_try_nvidia_fast_path = false;
#endif

    BMDPixelFormat decklink_pixel_format =
        (request.pixel_format == 0) ? bmdFormat8BitYUV : bmdFormat10BitYUV;
    if (can_try_nvidia_fast_path && nvidia_playback_texture != nullptr)
    {
        decklink_pixel_format = bmdFormat8BitBGRA;
        use_nvidia_fast_path = true;
    }

    const int row_bytes = RowBytesForDeckLinkPixelFormat(decklink_pixel_format, request.size.width());
    if (row_bytes <= 0)
    {
        decklink_output->DisableVideoOutput();
        if (decklink_status)
        {
            decklink_status->Release();
        }
        if (decklink_config)
        {
            decklink_config->Release();
        }
        selected_device->Release();
        decklink_output->Release();
        fail_start("Unsupported DeckLink pixel format was selected.");
        return;
    }

    auto release_nvidia_resources = [&]()
    {
        if (nvidia_playback_texture)
        {
            nvidia_playback_texture->Release();
            nvidia_playback_texture = nullptr;
        }
        if (nvidia_allocator)
        {
            nvidia_allocator->Release();
            nvidia_allocator = nullptr;
        }
    };

    auto create_output_frame = [&](IDeckLinkMutableVideoFrame_v14_2_1** frame_out) -> HRESULT
    {
        if (!use_nvidia_fast_path)
        {
            return decklink_output->CreateVideoFrame(
                request.size.width(),
                request.size.height(),
                row_bytes,
                decklink_pixel_format,
                bmdFrameFlagDefault,
                frame_out);
        }

        if (!nvidia_allocator)
        {
#if defined(HAVE_NVIDIA_GPUDIRECT) && defined(_MSC_VER)
            nvidia_allocator = new NvidiaPinnedMemoryAllocator(
                g_engine.capture ? g_engine.capture->getDevice() : nullptr,
                nvidia_playback_texture,
                static_cast<unsigned>(request.size.width()),
                static_cast<unsigned>(request.size.height()),
                static_cast<unsigned>(row_bytes * request.size.height()),
                2);
#else
            return E_NOTIMPL;
#endif
        }

        if (!nvidia_allocator)
        {
            return E_OUTOFMEMORY;
        }

        IDeckLinkVideoBuffer* video_buffer = nullptr;
        if (nvidia_allocator->AllocateVideoBuffer(&video_buffer) != S_OK || !video_buffer)
        {
            return E_FAIL;
        }

        HRESULT frame_result = E_NOTIMPL;
#if defined(HAVE_NVIDIA_GPUDIRECT) && defined(_MSC_VER)
        IDeckLinkOutput* decklink_output_full = nullptr;
        if (selected_device->QueryInterface(IID_IDeckLinkOutput, reinterpret_cast<void**>(&decklink_output_full)) == S_OK &&
            decklink_output_full != nullptr)
        {
            frame_result = decklink_output_full->CreateVideoFrameWithBuffer(
                request.size.width(),
                request.size.height(),
                row_bytes,
                decklink_pixel_format,
                bmdFrameFlagDefault,
                video_buffer,
                reinterpret_cast<IDeckLinkMutableVideoFrame**>(frame_out));
            decklink_output_full->Release();
        }
#endif
        video_buffer->Release();
        return frame_result;
    };

    IDeckLinkMutableVideoFrame_v14_2_1* output_frame = nullptr;
    result = create_output_frame(&output_frame);
    if (result != S_OK || output_frame == nullptr)
    {
        release_nvidia_resources();
        decklink_output->DisableVideoOutput();
        if (decklink_status)
        {
            decklink_status->Release();
        }
        if (decklink_config)
        {
            decklink_config->Release();
        }
        selected_device->Release();
        decklink_output->Release();
        fail_start("DeckLink CreateVideoFrame failed.");
        return;
    }

    std::array<IDeckLinkMutableVideoFrame_v14_2_1*, 2> frame_pool = {output_frame, nullptr};
    result = create_output_frame(&frame_pool[1]);
    if (result != S_OK || frame_pool[1] == nullptr)
    {
        release_nvidia_resources();
        output_frame->Release();
        decklink_output->DisableVideoOutput();
        if (decklink_status)
        {
            decklink_status->Release();
        }
        if (decklink_config)
        {
            decklink_config->Release();
        }
        selected_device->Release();
        decklink_output->Release();
        fail_start("DeckLink failed to allocate the second scheduled frame.");
        return;
    }

    auto* callback = new ScheduledPlaybackCallback(*this);
    result = decklink_output->SetScheduledFrameCompletionCallback(callback);
    if (result != S_OK)
    {
        release_nvidia_resources();
        callback->Release();
        frame_pool[1]->Release();
        output_frame->Release();
        decklink_output->DisableVideoOutput();
        if (decklink_status)
        {
            decklink_status->Release();
        }
        if (decklink_config)
        {
            decklink_config->Release();
        }
        selected_device->Release();
        decklink_output->Release();
        fail_start("DeckLink could not install the scheduled playback callback.");
        return;
    }

    {
        std::lock_guard<std::mutex> lock(state_mutex_);
        start_success_ = true;
        start_completed_ = true;
        thread_error_.clear();
    }
    start_cv_.notify_one();

    auto last_frame_time = std::chrono::steady_clock::now();
    const int nominal_fps = NominalFramesPerSecond(mode_info);
    const BMDTimecodeFormat timecode_format = ResolveTimecodeFormat(
        static_cast<OutputTimecodeMode>(request.timecode_mode));
    uint64_t frame_counter = 0;
    scheduled_frames_[0] = frame_pool[0];
    scheduled_frames_[1] = frame_pool[1];
    frame_available_[0] = true;
    frame_available_[1] = true;
    free_frame_count_ = static_cast<int>(frame_pool.size());
    queued_frame_count_ = 0;
    last_frame_completed_ = std::chrono::steady_clock::now();

    auto fill_output_frame = [&](IDeckLinkMutableVideoFrame_v14_2_1* frame)
    {
        void* frame_bytes = nullptr;
        frame->GetBytes(&frame_bytes);

        if (timecode_format != static_cast<BMDTimecodeFormat>(0))
        {
            const uint64_t total_seconds = frame_counter / static_cast<uint64_t>(nominal_fps);
            const uint8_t hours = static_cast<uint8_t>((total_seconds / 3600) % 24);
            const uint8_t minutes = static_cast<uint8_t>((total_seconds / 60) % 60);
            const uint8_t seconds = static_cast<uint8_t>(total_seconds % 60);
            const uint8_t frames = static_cast<uint8_t>(frame_counter % static_cast<uint64_t>(nominal_fps));
            frame->SetTimecodeFromComponents(
                timecode_format,
                hours,
                minutes,
                seconds,
                frames,
                bmdTimecodeFlagDefault);
        }

        if (use_nvidia_fast_path && processor && nvidia_allocator)
        {
#if defined(HAVE_NVIDIA_GPUDIRECT) && defined(_MSC_VER)
            ID3D11Texture2D* bgra_texture = nullptr;
            const bool rendered = processor->renderToBgraTexture(&bgra_texture, request.size.width(), request.size.height());
            if (bgra_texture)
            {
                bgra_texture->Release();
            }
            if (rendered && nvidia_allocator->transferFrame(frame_bytes))
            {
                nvidia_allocator->waitSyncComplete(frame_bytes);
                nvidia_allocator->endSyncComplete(frame_bytes);
                return;
            }
#endif
        }

        if (processor &&
            decklink_pixel_format == bmdFormat8BitYUV &&
            processor->processToUyvy(frame_bytes, request.size.width(), request.size.height(), row_bytes))
        {
            return;
        }

        std::vector<uint8_t> preview_rgb;
        int preview_width = 0;
        int preview_height = 0;
        QRect roi;
        const bool have_frame = SnapshotPreviewFrame(preview_rgb, preview_width, preview_height, roi);

        if (have_frame)
        {
            if (decklink_pixel_format == bmdFormat8BitYUV)
            {
                CopyPreviewToUyvyFrame(preview_rgb, preview_width, preview_height, roi, frame_bytes,
                    request.size.width(), request.size.height(), row_bytes);
            }
            else if (decklink_pixel_format == bmdFormat8BitBGRA)
            {
                CopyPreviewToBgraFrame(preview_rgb, preview_width, preview_height, roi, frame_bytes,
                    request.size.width(), request.size.height(), row_bytes);
            }
            else
            {
                CopyPreviewToV210Frame(preview_rgb, preview_width, preview_height, roi, frame_bytes,
                    request.size.width(), request.size.height(), row_bytes);
            }
        }
        else if (decklink_pixel_format == bmdFormat8BitYUV)
        {
            FillUyvyBlack(frame_bytes, request.size.width(), request.size.height(), row_bytes);
        }
        else if (decklink_pixel_format == bmdFormat8BitBGRA)
        {
            FillBgraBlack(frame_bytes, request.size.width(), request.size.height(), row_bytes);
        }
        else
        {
            FillV210Black(frame_bytes, request.size.width(), request.size.height(), row_bytes);
        }
    };

    BMDTimeValue next_display_time = 0;
    for (auto* frame : frame_pool)
    {
        fill_output_frame(frame);
        result = decklink_output->ScheduleVideoFrame(
            frame,
            next_display_time,
            mode_info.frame_duration,
            mode_info.time_scale);
        if (result != S_OK)
        {
            SetLastError("DeckLink ScheduleVideoFrame failed during preroll.");
            stop_requested_ = true;
            break;
        }
        for (size_t i = 0; i < scheduled_frames_.size(); ++i)
        {
            if (scheduled_frames_[i] == frame)
            {
                frame_available_[i] = false;
                break;
            }
        }
        free_frame_count_.fetch_sub(1);
        queued_frame_count_.fetch_add(1);
        next_display_time += mode_info.frame_duration;
        ++frame_counter;
    }

    if (!stop_requested_.load())
    {
        result = decklink_output->StartScheduledPlayback(0, mode_info.time_scale, 1.0);
        if (result != S_OK)
        {
            SetLastError("DeckLink StartScheduledPlayback failed.");
            stop_requested_ = true;
        }
    }

    while (!stop_requested_.load())
    {
        std::unique_lock<std::mutex> lock(state_mutex_);
        frame_cv_.wait_for(lock, std::chrono::milliseconds(20), [this]
        {
            return stop_requested_.load() || free_frame_count_.load() > 0;
        });
        lock.unlock();

        if (stop_requested_.load())
        {
            break;
        }

        const auto now = std::chrono::steady_clock::now();
        const auto since_completion =
            std::chrono::duration_cast<std::chrono::milliseconds>(now - last_frame_completed_).count();
        if (queued_frame_count_.load() > 0 && since_completion > 500)
        {
            SetLastError("DeckLink scheduled playback watchdog timed out.");
            stop_requested_ = true;
            break;
        }

        for (size_t i = 0; i < frame_pool.size(); ++i)
        {
            if (free_frame_count_.load() <= 0)
            {
                break;
            }
            if (!frame_available_[i].exchange(false))
            {
                continue;
            }

            fill_output_frame(frame_pool[i]);
            result = decklink_output->ScheduleVideoFrame(
                frame_pool[i],
                next_display_time,
                mode_info.frame_duration,
                mode_info.time_scale);
            if (result != S_OK)
            {
                frame_available_[i] = true;
                SetLastError("DeckLink ScheduleVideoFrame failed.");
                stop_requested_ = true;
                break;
            }

            free_frame_count_.fetch_sub(1);
            queued_frame_count_.fetch_add(1);
            next_display_time += mode_info.frame_duration;
            ++frame_counter;

            const auto scheduled_now = std::chrono::steady_clock::now();
            const float elapsed = std::chrono::duration_cast<std::chrono::microseconds>(scheduled_now - last_frame_time).count();
            if (elapsed > 0.0f)
            {
                g_engine.output_fps = 1000000.0f / elapsed;
            }
            last_frame_time = scheduled_now;
        }
    }

    decklink_output->StopScheduledPlayback(0, nullptr, 0);
    decklink_output->SetScheduledFrameCompletionCallback(nullptr);
    callback->Release();
    frame_pool[0]->Release();
    frame_pool[1]->Release();
    scheduled_frames_[0] = nullptr;
    scheduled_frames_[1] = nullptr;
    frame_available_[0] = true;
    frame_available_[1] = true;
    release_nvidia_resources();
    decklink_output->DisableVideoOutput();
    decklink_output->Release();
    if (decklink_status)
    {
        decklink_status->Release();
    }
    if (decklink_config)
    {
        decklink_config->Release();
    }
    selected_device->Release();
    g_engine.output_running = false;
    g_engine.output_fps = 0.0f;

    if (should_uninitialize)
    {
        CoUninitialize();
    }
}

ENGINE_API bool Engine_Initialize()
{
    std::lock_guard<std::mutex> lock(g_engine.mutex);

    if (g_engine.initialized)
    {
        return true;
    }

    try
    {
        g_engine.capture = std::make_unique<ScreenCapture>();
        g_engine.processor = std::make_unique<VideoProcessor>();
        g_engine.output = std::make_unique<DeckLinkOutput>();

        g_engine.initialized = true;
        ClearLastError();
        return true;
    }
    catch (const std::exception &e)
    {
        SetLastError(std::string("Initialization failed: ") + e.what());
        return false;
    }
}

ENGINE_API void Engine_Shutdown()
{
    Engine_StopOutput();
    Engine_StopCapture();

    std::lock_guard<std::mutex> lock(g_engine.mutex);

    g_engine.capture.reset();
    g_engine.processor.reset();
    g_engine.output.reset();

    g_engine.initialized = false;
    ClearLastError();
}

ENGINE_API bool Engine_StartCapture(int monitor_index)
{
    std::lock_guard<std::mutex> lock(g_engine.mutex);

    if (!g_engine.initialized)
    {
        SetLastError("Engine not initialized");
        return false;
    }

    if (g_engine.capturing)
    {
        return true;
    }

    if (!g_engine.capture->initialize(monitor_index))
    {
        SetLastError("Failed to initialize screen capture");
        return false;
    }

    if (g_engine.processor)
    {
        g_engine.processor->initialize(g_engine.capture->getDevice(), g_engine.capture->getContext());
        g_engine.processor->setROI(g_engine.settings.roi);
        g_engine.processor->setPreference(static_cast<ProcessingPreference>(g_engine.settings.processing_preference));
        g_engine.processor->setOutputSize(QSize(g_engine.settings.output_width, g_engine.settings.output_height));
    }

    g_engine.capturing = true;
    g_engine.capture_stop_requested = false;
    g_engine.last_capture_time = std::chrono::steady_clock::now();
    g_engine.last_capture_heartbeat = std::chrono::steady_clock::now();
    g_engine.capture_thread = std::thread(CaptureThreadMain);
    ClearLastError();

    return true;
}

ENGINE_API void Engine_StopCapture()
{
    g_engine.capture_stop_requested = true;
    if (g_engine.capture_thread.joinable())
    {
        g_engine.capture_thread.join();
    }

    std::lock_guard<std::mutex> lock(g_engine.mutex);
    if (g_engine.capture)
    {
        g_engine.capture->release();
    }
    g_engine.capturing = false;
    g_engine.capture_fps = 0.0f;
    g_engine.last_capture_heartbeat = std::chrono::steady_clock::time_point{};

    std::lock_guard<std::mutex> preview_lock(g_engine.preview_mutex);
    g_engine.preview_buffer.clear();
    g_engine.preview_width = 0;
    g_engine.preview_height = 0;
    ClearLastError();
}

ENGINE_API bool Engine_IsCapturing()
{
    return g_engine.capturing.load();
}

ENGINE_API bool Engine_GetPreviewFrame(void **buffer, int *size, int *width, int *height)
{
    if (!g_engine.capturing)
    {
        return false;
    }

    std::lock_guard<std::mutex> lock(g_engine.preview_mutex);
    if (g_engine.preview_buffer.empty() || g_engine.preview_width <= 0 || g_engine.preview_height <= 0)
    {
        return false;
    }
    *buffer = g_engine.preview_buffer.data();
    *size = static_cast<int>(g_engine.preview_buffer.size());
    *width = g_engine.preview_width;
    *height = g_engine.preview_height;

    return true;
}

ENGINE_API void Engine_ReleasePreviewFrame()
{
    // Nothing to release - buffer is reused
}

ENGINE_API void Engine_SetROI(int x, int y, int width, int height)
{
    std::lock_guard<std::mutex> lock(g_engine.mutex);

    g_engine.settings.roi = QRect(x, y, width, height);
    if (g_engine.processor)
    {
        g_engine.processor->setROI(g_engine.settings.roi);
    }
}

ENGINE_API void Engine_GetROI(int *x, int *y, int *width, int *height)
{
    std::lock_guard<std::mutex> lock(g_engine.mutex);

    *x = g_engine.settings.roi.x();
    *y = g_engine.settings.roi.y();
    *width = g_engine.settings.roi.width();
    *height = g_engine.settings.roi.height();
}

ENGINE_API void Engine_SetProcessingMode(int processing_mode, int out_width, int out_height)
{
    std::lock_guard<std::mutex> lock(g_engine.mutex);

    if (processing_mode < static_cast<int>(ProcessingPreference::CPU) ||
        processing_mode > static_cast<int>(ProcessingPreference::DGPU))
    {
        processing_mode = static_cast<int>(ProcessingPreference::CPU);
    }

    g_engine.settings.processing_preference = processing_mode;
    g_engine.settings.output_width = out_width;
    g_engine.settings.output_height = out_height;

    if (g_engine.processor)
    {
        g_engine.processor->setPreference(static_cast<ProcessingPreference>(processing_mode));
        g_engine.processor->setOutputSize(QSize(out_width, out_height));
    }
}

ENGINE_API void Engine_SetCaptureFPS(int fps)
{
    std::lock_guard<std::mutex> lock(g_engine.mutex);
    g_engine.settings.capture_fps = fps;
}

ENGINE_API int Engine_GetProcessingBackend()
{
    std::lock_guard<std::mutex> lock(g_engine.mutex);

    if (g_engine.settings.processing_preference == static_cast<int>(ProcessingPreference::CPU))
    {
        return 0;
    }

    if (g_engine.processor)
    {
        return g_engine.processor->activeBackend();
    }

    return 0;
}

ENGINE_API int Engine_GetDeckLinkDevices(char *device_names, int max_devices)
{
    std::lock_guard<std::mutex> lock(g_engine.mutex);

    if (!g_engine.output)
    {
        return 0;
    }

    std::vector<std::string> devices = g_engine.output->enumerateDevices();
    char *ptr = device_names;
    int count = 0;

    for (const auto &dev : devices)
    {
        if (count >= max_devices)
            break;
        strcpy_s(ptr, dev.length() + 1, dev.c_str());
        ptr += dev.length() + 1;
        count++;
    }

    return count;
}

ENGINE_API int Engine_GetDeckLinkDeviceCount()
{
    std::lock_guard<std::mutex> lock(g_engine.mutex);

    if (!g_engine.output)
    {
        return 0;
    }

    return (int)g_engine.output->enumerateDevices().size();
}

ENGINE_API bool Engine_StartOutput(int device_index, int display_mode, int pixel_format, int buffer_size)
{
    DeckLinkOutput* output = nullptr;
    QSize output_size;
    bool sdi_level_a = false;
    bool audio_enabled = false;
    int audio_channels = 2;
    int timecode_mode = 0;
    {
        std::lock_guard<std::mutex> lock(g_engine.mutex);

        if (!g_engine.output)
        {
            SetLastError("Engine components not initialized");
            return false;
        }

        g_engine.settings.output_display_mode = display_mode;
        output = g_engine.output.get();
        output_size = QSize(g_engine.settings.output_width, g_engine.settings.output_height);
        sdi_level_a = g_engine.settings.sdi_level_a;
        audio_enabled = g_engine.settings.audio_enabled;
        audio_channels = g_engine.settings.audio_channels;
        timecode_mode = g_engine.settings.timecode_mode;
    }

    if (!output)
    {
        SetLastError("Engine components not initialized");
        return false;
    }

    bool result = output->startOutput(
        device_index,
        output_size,
        display_mode,
        pixel_format,
        buffer_size,
        sdi_level_a,
        audio_enabled,
        audio_channels,
        timecode_mode);

    if (result)
    {
        g_engine.output_running = true;
        ClearLastError();
    }
    else
    {
        if (g_engine.last_error.empty())
        {
            SetLastError("DeckLink output failed to start.");
        }
    }

    return result;
}

ENGINE_API void Engine_SetDeckLinkOutputOptions(int sdi_level_a, int audio_enabled, int audio_channels, int timecode_mode)
{
    std::lock_guard<std::mutex> lock(g_engine.mutex);
    g_engine.settings.sdi_level_a = (sdi_level_a != 0);
    g_engine.settings.audio_enabled = (audio_enabled != 0);
    g_engine.settings.audio_channels = std::max(2, audio_channels);
    g_engine.settings.timecode_mode = timecode_mode;
}

ENGINE_API void Engine_StopOutput()
{
    DeckLinkOutput* output = nullptr;
    {
        std::lock_guard<std::mutex> lock(g_engine.mutex);
        output = g_engine.output.get();
    }

    if (output)
    {
        output->stopOutput();
        g_engine.output_running = false;
        ClearLastError();
    }
}

ENGINE_API bool Engine_IsOutputRunning()
{
    return g_engine.output_running.load();
}

ENGINE_API void Engine_GetStats(float *capture_fps, float *output_fps, int *queue_fill)
{
    *capture_fps = g_engine.capture_fps;
    *output_fps = g_engine.output_fps;
    *queue_fill = g_engine.output ? g_engine.output->queuedFrames() : 0;
}

ENGINE_API const char *Engine_GetLastError()
{
    return g_engine.last_error.c_str();
}
