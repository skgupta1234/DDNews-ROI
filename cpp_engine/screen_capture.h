#pragma once
#include <windows.h>
#include <dxgi1_2.h>
#include <d3d11.h>
#include <string>
#include <vector>

class ScreenCapture
{
public:
    ScreenCapture();
    ~ScreenCapture();

    bool initialize(int monitor_index = 0);
    void release();

    bool captureFrame(int timeout_ms = 16);
    bool copyToStaging();
    void unmapStaging();
    void releaseFrame();
    bool recover();

    const BYTE *getImageData() const { return mappedData_; }
    int getWidth() const { return width_; }
    int getHeight() const { return height_; }
    int getRowPitch() const { return rowPitch_; }
    ID3D11Texture2D *getGpuTexture() const { return acquiredTexture_; }
    ID3D11Device *getDevice() const { return d3dDevice_; }
    ID3D11DeviceContext *getContext() const { return d3dContext_; }
    int getMonitorIndex() const { return monitorIndex_; }

private:
    void releaseDuplicationOnly();

    // D3D11
    ID3D11Device *d3dDevice_ = nullptr;
    ID3D11DeviceContext *d3dContext_ = nullptr;
    IDXGIOutputDuplication *duplication_ = nullptr;

    // Frame data
    ID3D11Texture2D *acquiredTexture_ = nullptr;
    ID3D11Texture2D *stagingTexture_ = nullptr;
    DXGI_OUTDUPL_FRAME_INFO frameInfo_{};

    // Metadata
    int width_ = 0;
    int height_ = 0;
    int rowPitch_ = 0;
    const BYTE *mappedData_ = nullptr;

    bool initialized_ = false;
    int monitorIndex_ = 0;
};
