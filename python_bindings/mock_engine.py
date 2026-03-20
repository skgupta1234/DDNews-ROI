import ctypes
import numpy as np
import time
from dataclasses import dataclass

@dataclass
class MockFrame:
    data: np.ndarray
    timestamp: int
    width: int
    height: int

class MockEngine:
    """Mock C++ engine for testing without DeckLink hardware"""
    
    def __init__(self):
        self.initialized = False
        self.capturing = False
        self.output_running = False
        self.roi = (0, 0, 1920, 1080)
        self.processing_mode = (0, 1920, 1080)  # (mode, width, height)
        self.capture_fps = 60
        self.output_fps = 25
        self.queue_size = 0
        self.last_error = ""
        self._preview_buffer = None
        
        # Generate test pattern
        self.test_frame = self._create_test_pattern(1920, 1080)
        self.preview_frame = self._create_test_pattern(640, 360)
        
        # Stats
        self.capture_fps_actual = 59.8
        self.output_fps_actual = 24.9
        
        print("Mock Engine initialized - running in test mode")

    @staticmethod
    def _write_pointer_value(ptr, ctype, value):
        ctypes.cast(ptr, ctypes.POINTER(ctype))[0] = value
    
    def _create_test_pattern(self, width, height):
        """Create a colorful test pattern"""
        frame = np.zeros((height, width, 3), dtype=np.uint8)
        
        # Color bars
        bar_width = width // 8
        colors = [
            (255, 255, 255),  # White
            (255, 255, 0),    # Yellow
            (0, 255, 255),    # Cyan
            (0, 255, 0),      # Green
            (255, 0, 255),    # Magenta
            (255, 0, 0),      # Red
            (0, 0, 255),      # Blue
            (0, 0, 0)         # Black
        ]
        
        for i, color in enumerate(colors):
            x_start = i * bar_width
            x_end = (i + 1) * bar_width
            frame[:, x_start:x_end] = color
        
        # Add timestamp
        import cv2
        cv2.putText(frame, "TEST MODE - No DeckLink Hardware", 
                   (50, 50), cv2.FONT_HERSHEY_SIMPLEX, 1, (255, 255, 255), 2)
        cv2.putText(frame, time.strftime("%H:%M:%S"), 
                   (50, 100), cv2.FONT_HERSHEY_SIMPLEX, 1, (255, 255, 255), 2)
        
        return frame
    
    def Engine_Initialize(self):
        self.initialized = True
        return True
    
    def Engine_Shutdown(self):
        self.initialized = False
        self.capturing = False
    
    def Engine_StartCapture(self, monitor_index):
        self.capturing = True
        return True
    
    def Engine_StopCapture(self):
        self.capturing = False
    
    def Engine_IsCapturing(self):
        return self.capturing
    
    def Engine_GetPreviewFrame(self, buffer_ptr, size_ptr, width_ptr, height_ptr):
        """Return mock preview frame"""
        if not self.capturing:
            return False
        
        # Create frame with moving elements
        frame = self.preview_frame.copy()
        
        # Add moving dot to simulate activity
        t = time.time()
        x = int(320 + 200 * np.sin(t))
        y = int(180 + 150 * np.cos(t * 0.7))
        
        import cv2
        cv2.circle(frame, (x, y), 10, (0, 255, 0), -1)
        
        # Copy to buffer
        frame_data = frame.tobytes()

        # Keep the backing buffer alive until the next frame/release call.
        self._preview_buffer = ctypes.create_string_buffer(frame_data)
        self._write_pointer_value(
            buffer_ptr,
            ctypes.c_void_p,
            ctypes.addressof(self._preview_buffer),
        )
        self._write_pointer_value(size_ptr, ctypes.c_int, len(frame_data))
        self._write_pointer_value(width_ptr, ctypes.c_int, 640)
        self._write_pointer_value(height_ptr, ctypes.c_int, 360)
        
        return True
    
    def Engine_ReleasePreviewFrame(self):
        self._preview_buffer = None
    
    def Engine_SetROI(self, x, y, w, h):
        self.roi = (x, y, w, h)
    
    def Engine_GetROI(self, x_ptr, y_ptr, w_ptr, h_ptr):
        x, y, w, h = self.roi
        self._write_pointer_value(x_ptr, ctypes.c_int, x)
        self._write_pointer_value(y_ptr, ctypes.c_int, y)
        self._write_pointer_value(w_ptr, ctypes.c_int, w)
        self._write_pointer_value(h_ptr, ctypes.c_int, h)
    
    def Engine_SetProcessingMode(self, mode, width, height):
        self.processing_mode = (mode, width, height)

    def Engine_GetProcessingBackend(self):
        mode, _, _ = self.processing_mode
        return mode
    
    def Engine_SetCaptureFPS(self, fps):
        self.capture_fps = fps
    
    def Engine_GetDeckLinkDevices(self, device_names, max_devices):
        devices = ["Mock DeckLink Device 1", "Mock DeckLink Device 2"]
        result = ""
        for dev in devices[:max_devices]:
            result += dev + "\0"
        device_names.value = result.encode()
        return len(devices[:max_devices])
    
    def Engine_GetDeckLinkDeviceCount(self):
        return 2
    
    def Engine_StartOutput(self, device_index, fps, pixel_format, buffer_size):
        self.output_running = True
        self.output_fps = fps
        return True

    def Engine_SetDeckLinkOutputOptions(self, sdi_level_a, audio_enabled, audio_channels, timecode_mode):
        self.sdi_level_a = sdi_level_a
        self.audio_enabled = audio_enabled
        self.audio_channels = audio_channels
        self.timecode_mode = timecode_mode
    
    def Engine_StopOutput(self):
        self.output_running = False
    
    def Engine_IsOutputRunning(self):
        return self.output_running
    
    def Engine_GetStats(self, capture_fps_ptr, output_fps_ptr, queue_fill_ptr):
        self._write_pointer_value(capture_fps_ptr, ctypes.c_float, self.capture_fps_actual)
        self._write_pointer_value(output_fps_ptr, ctypes.c_float, self.output_fps_actual)
        self._write_pointer_value(queue_fill_ptr, ctypes.c_int, self.queue_size)
    
    def Engine_GetLastError(self):
        return self.last_error.encode()

# Create mock instance
mock_engine = MockEngine()

class MockFunction:
    def __init__(self, func):
        self.func = func
        self.argtypes = None
        self.restype = None

    def __call__(self, *args, **kwargs):
        return self.func(*args, **kwargs)

# Mock ctypes.CDLL replacement
class MockCDLL:
    def __init__(self, name):
        self.name = name
        self.Engine_Initialize = MockFunction(mock_engine.Engine_Initialize)
        self.Engine_Shutdown = MockFunction(mock_engine.Engine_Shutdown)
        self.Engine_StartCapture = MockFunction(mock_engine.Engine_StartCapture)
        self.Engine_StopCapture = MockFunction(mock_engine.Engine_StopCapture)
        self.Engine_IsCapturing = MockFunction(mock_engine.Engine_IsCapturing)
        self.Engine_GetPreviewFrame = MockFunction(mock_engine.Engine_GetPreviewFrame)
        self.Engine_ReleasePreviewFrame = MockFunction(mock_engine.Engine_ReleasePreviewFrame)
        self.Engine_SetROI = MockFunction(mock_engine.Engine_SetROI)
        self.Engine_GetROI = MockFunction(mock_engine.Engine_GetROI)
        self.Engine_SetProcessingMode = MockFunction(mock_engine.Engine_SetProcessingMode)
        self.Engine_GetProcessingBackend = MockFunction(mock_engine.Engine_GetProcessingBackend)
        self.Engine_SetCaptureFPS = MockFunction(mock_engine.Engine_SetCaptureFPS)
        self.Engine_GetDeckLinkDevices = MockFunction(mock_engine.Engine_GetDeckLinkDevices)
        self.Engine_GetDeckLinkDeviceCount = MockFunction(mock_engine.Engine_GetDeckLinkDeviceCount)
        self.Engine_StartOutput = MockFunction(mock_engine.Engine_StartOutput)
        self.Engine_SetDeckLinkOutputOptions = MockFunction(mock_engine.Engine_SetDeckLinkOutputOptions)
        self.Engine_StopOutput = MockFunction(mock_engine.Engine_StopOutput)
        self.Engine_IsOutputRunning = MockFunction(mock_engine.Engine_IsOutputRunning)
        self.Engine_GetStats = MockFunction(mock_engine.Engine_GetStats)
        self.Engine_GetLastError = MockFunction(mock_engine.Engine_GetLastError)
