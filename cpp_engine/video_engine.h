#pragma once
#include <windows.h>
#include <cstdint>
#include <string>
#include <vector>

#ifdef VIDEO_ENGINE_EXPORTS
#define ENGINE_API __declspec(dllexport)
#else
#define ENGINE_API __declspec(dllimport)
#endif

extern "C"
{
    // Engine lifecycle
    ENGINE_API bool Engine_Initialize();
    ENGINE_API void Engine_Shutdown();

    // Screen capture
    ENGINE_API bool Engine_StartCapture(int monitor_index);
    ENGINE_API void Engine_StopCapture();
    ENGINE_API bool Engine_IsCapturing();

    // Frame access for Python
    ENGINE_API bool Engine_GetPreviewFrame(void **buffer, int *size, int *width, int *height);
    ENGINE_API void Engine_ReleasePreviewFrame();

    // ROI control
    ENGINE_API void Engine_SetROI(int x, int y, int width, int height);
    ENGINE_API void Engine_GetROI(int *x, int *y, int *width, int *height);

    // Processing settings
    ENGINE_API void Engine_SetProcessingMode(int processing_mode, int out_width, int out_height);
    ENGINE_API void Engine_SetCaptureFPS(int fps);
    ENGINE_API int Engine_GetProcessingBackend();

    // DeckLink device enumeration
    ENGINE_API int Engine_GetDeckLinkDevices(char *device_names, int max_devices);
    ENGINE_API int Engine_GetDeckLinkDeviceCount();

    // Output control
    ENGINE_API bool Engine_StartOutput(int device_index, int display_mode, int pixel_format, int buffer_size);
    ENGINE_API void Engine_StopOutput();
    ENGINE_API bool Engine_IsOutputRunning();
    ENGINE_API void Engine_SetDeckLinkOutputOptions(int sdi_level_a, int audio_enabled, int audio_channels, int timecode_mode);

    // Performance stats
    ENGINE_API void Engine_GetStats(float *capture_fps, float *output_fps, int *queue_fill);

    // Error handling
    ENGINE_API const char *Engine_GetLastError();
}
