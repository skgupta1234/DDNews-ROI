#include "screen_capture.h"
#include <cassert>

ScreenCapture::ScreenCapture() = default;

ScreenCapture::~ScreenCapture()
{
    release();
}

bool ScreenCapture::initialize(int monitor_index)
{
    if (initialized_)
    {
        return true;
    }

    HRESULT hr = S_OK;

    // Create D3D11 device
    UINT creationFlags = D3D11_CREATE_DEVICE_VIDEO_SUPPORT;
    D3D_FEATURE_LEVEL featureLevels[] = {
        D3D_FEATURE_LEVEL_11_1,
        D3D_FEATURE_LEVEL_11_0};

    hr = D3D11CreateDevice(
        nullptr,                  // Adapter
        D3D_DRIVER_TYPE_HARDWARE, // Driver type
        nullptr,                  // Software
        creationFlags,            // Flags
        featureLevels,            // Feature levels
        ARRAYSIZE(featureLevels), // Num feature levels
        D3D11_SDK_VERSION,        // SDK version
        &d3dDevice_,              // Out device
        nullptr,                  // Out feature level
        &d3dContext_              // Out context
    );

    if (FAILED(hr))
    {
        return false;
    }

    // Get DXGI device
    IDXGIDevice *dxgiDevice = nullptr;
    hr = d3dDevice_->QueryInterface(__uuidof(IDXGIDevice), (void **)&dxgiDevice);
    if (FAILED(hr))
    {
        return false;
    }

    // Get adapter
    IDXGIAdapter *adapter = nullptr;
    hr = dxgiDevice->GetAdapter(&adapter);
    dxgiDevice->Release();

    if (FAILED(hr))
    {
        return false;
    }

    // Get output (monitor)
    IDXGIOutput *output = nullptr;
    hr = adapter->EnumOutputs(monitor_index, &output);
    adapter->Release();

    if (FAILED(hr))
    {
        return false;
    }

    // Get output1 interface for duplication
    IDXGIOutput1 *output1 = nullptr;
    hr = output->QueryInterface(__uuidof(IDXGIOutput1), (void **)&output1);
    output->Release();

    if (FAILED(hr))
    {
        return false;
    }

    // Create desktop duplication
    hr = output1->DuplicateOutput(d3dDevice_, &duplication_);
    output1->Release();

    if (FAILED(hr))
    {
        return false;
    }

    monitorIndex_ = monitor_index;
    initialized_ = true;
    return true;
}

void ScreenCapture::releaseDuplicationOnly()
{
    releaseFrame();

    if (duplication_)
    {
        duplication_->Release();
        duplication_ = nullptr;
    }
}

void ScreenCapture::release()
{
    unmapStaging();
    releaseDuplicationOnly();

    if (stagingTexture_)
    {
        stagingTexture_->Release();
        stagingTexture_ = nullptr;
    }

    if (d3dContext_)
    {
        d3dContext_->Release();
        d3dContext_ = nullptr;
    }

    if (d3dDevice_)
    {
        d3dDevice_->Release();
        d3dDevice_ = nullptr;
    }

    initialized_ = false;
}

bool ScreenCapture::recover()
{
    if (!initialized_ || !d3dDevice_)
    {
        return false;
    }

    releaseDuplicationOnly();

    IDXGIDevice *dxgiDevice = nullptr;
    HRESULT hr = d3dDevice_->QueryInterface(__uuidof(IDXGIDevice), reinterpret_cast<void **>(&dxgiDevice));
    if (FAILED(hr))
    {
        return false;
    }

    IDXGIAdapter *adapter = nullptr;
    hr = dxgiDevice->GetAdapter(&adapter);
    dxgiDevice->Release();
    if (FAILED(hr))
    {
        return false;
    }

    IDXGIOutput *output = nullptr;
    hr = adapter->EnumOutputs(monitorIndex_, &output);
    adapter->Release();
    if (FAILED(hr))
    {
        return false;
    }

    IDXGIOutput1 *output1 = nullptr;
    hr = output->QueryInterface(__uuidof(IDXGIOutput1), reinterpret_cast<void **>(&output1));
    output->Release();
    if (FAILED(hr))
    {
        return false;
    }

    hr = output1->DuplicateOutput(d3dDevice_, &duplication_);
    output1->Release();
    return SUCCEEDED(hr);
}

bool ScreenCapture::captureFrame(int timeout_ms)
{
    if (!initialized_ || !duplication_)
    {
        return false;
    }

    releaseFrame();

    IDXGIResource *resource = nullptr;
    HRESULT hr = duplication_->AcquireNextFrame(timeout_ms, &frameInfo_, &resource);

    if (hr == DXGI_ERROR_WAIT_TIMEOUT)
    {
        return false;
    }

    if (hr == DXGI_ERROR_ACCESS_LOST)
    {
        return recover() && captureFrame(timeout_ms);
    }

    if (FAILED(hr))
    {
        return false;
    }

    // Get texture from resource
    hr = resource->QueryInterface(__uuidof(ID3D11Texture2D), (void **)&acquiredTexture_);
    resource->Release();

    if (FAILED(hr))
    {
        return false;
    }

    // Get texture description
    D3D11_TEXTURE2D_DESC desc;
    acquiredTexture_->GetDesc(&desc);
    width_ = desc.Width;
    height_ = desc.Height;

    return true;
}

bool ScreenCapture::copyToStaging()
{
    if (!acquiredTexture_)
    {
        return false;
    }

    // Create staging texture if needed
    D3D11_TEXTURE2D_DESC sourceDesc;
    acquiredTexture_->GetDesc(&sourceDesc);

    bool needsNewStaging = (stagingTexture_ == nullptr);
    if (!needsNewStaging)
    {
        D3D11_TEXTURE2D_DESC stagingDesc;
        stagingTexture_->GetDesc(&stagingDesc);
        needsNewStaging =
            stagingDesc.Width != sourceDesc.Width ||
            stagingDesc.Height != sourceDesc.Height ||
            stagingDesc.Format != sourceDesc.Format;
    }

    if (needsNewStaging)
    {
        if (stagingTexture_)
        {
            stagingTexture_->Release();
            stagingTexture_ = nullptr;
        }

        sourceDesc.Usage = D3D11_USAGE_STAGING;
        sourceDesc.BindFlags = 0;
        sourceDesc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        sourceDesc.MiscFlags = 0;

        HRESULT hr = d3dDevice_->CreateTexture2D(&sourceDesc, nullptr, &stagingTexture_);
        if (FAILED(hr))
        {
            return false;
        }
    }

    // Copy to staging
    d3dContext_->CopyResource(stagingTexture_, acquiredTexture_);

    // Map staging texture
    D3D11_MAPPED_SUBRESOURCE mapped;
    HRESULT hr = d3dContext_->Map(stagingTexture_, 0, D3D11_MAP_READ, 0, &mapped);
    if (FAILED(hr))
    {
        return false;
    }

    mappedData_ = static_cast<const BYTE *>(mapped.pData);
    rowPitch_ = mapped.RowPitch;

    return true;
}

void ScreenCapture::unmapStaging()
{
    if (stagingTexture_ && mappedData_)
    {
        d3dContext_->Unmap(stagingTexture_, 0);
        mappedData_ = nullptr;
    }
}

void ScreenCapture::releaseFrame()
{
    if (duplication_ && acquiredTexture_)
    {
        duplication_->ReleaseFrame();
        acquiredTexture_->Release();
        acquiredTexture_ = nullptr;
    }
}
