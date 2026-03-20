import sys
import os
import ctypes
import ctypes.wintypes
import json
import numpy as np
from PyQt6.QtWidgets import *
from PyQt6.QtCore import *
from PyQt6.QtGui import *
import time
import urllib.request
import urllib.error

def configure_native_dll_search_paths():
    """Add likely native runtime locations before loading the engine DLL."""
    search_paths = [
        os.getcwd(),
        os.path.dirname(os.path.abspath(__file__)),
        r"C:\Strawberry\c\bin",
    ]

    for path in search_paths:
        if not path or not os.path.isdir(path):
            continue
        try:
            os.add_dll_directory(path)
        except (AttributeError, FileNotFoundError, OSError):
            os.environ["PATH"] = path + os.pathsep + os.environ.get("PATH", "")

# Try to load real engine, fall back to mock
ENGINE_IS_MOCK = False
configure_native_dll_search_paths()
try:
    if os.path.exists("video_engine.dll"):
        engine = ctypes.CDLL("video_engine.dll")
        print("Loaded real C++ engine")
    else:
        from mock_engine import MockCDLL
        engine = MockCDLL("mock")
        ENGINE_IS_MOCK = True
        print("Using mock engine (video_engine.dll not found)")
except Exception as e:
    print(f"Error loading engine: {e}")
    from mock_engine import MockCDLL
    engine = MockCDLL("mock")
    ENGINE_IS_MOCK = True
    print("Using mock engine due to error")

OUTPUT_STANDARD_MAP = {
    "1080p24": 0x32347073,
    "1080p25": 0x48703235,
    "1080p30": 0x48703330,
    "1080p50": 0x48703530,
    "1080p60": 0x48703630,
    "1080i50": 0x48693530,
    "1080i60": 0x48693630,
    "720p50": 0x68703530,
    "720p60": 0x68703630,
}

PROCESSING_MODE_MAP = {
    "CPU": 0,
    "IGPU": 1,
    "DGPU": 2,
}

PROCESSING_BACKEND_LABEL = {
    0: "CPU",
    1: "IGPU",
    2: "DGPU",
}

APP_VERSION = "1.0.0"
UPDATE_FEED_URL = "https://api.github.com/repos/DDNews-ROI/DDNews-ROI/releases/latest"
RELEASES_PAGE_URL = "https://github.com/DDNews-ROI/DDNews-ROI/releases"

WDA_NONE = 0x0
WDA_MONITOR = 0x1
WDA_EXCLUDEFROMCAPTURE = 0x11

_user32 = None
if os.name == "nt":
    try:
        _user32 = ctypes.WinDLL("user32", use_last_error=True)
        _user32.SetWindowDisplayAffinity.argtypes = [ctypes.wintypes.HWND, ctypes.wintypes.DWORD]
        _user32.SetWindowDisplayAffinity.restype = ctypes.wintypes.BOOL
    except OSError:
        _user32 = None


def set_window_capture_exclusion(hwnd, exclude=True):
    """Best-effort request for Windows to omit a window from screen capture."""
    if not _user32 or not hwnd:
        return False

    affinity = WDA_EXCLUDEFROMCAPTURE if exclude else WDA_NONE
    if _user32.SetWindowDisplayAffinity(ctypes.wintypes.HWND(int(hwnd)), affinity):
        return True

    if exclude and ctypes.get_last_error() == 87:
        # Older Windows builds only support the monitor affinity fallback.
        return bool(_user32.SetWindowDisplayAffinity(ctypes.wintypes.HWND(int(hwnd)), WDA_MONITOR))

    return False

# Define function prototypes
def setup_function_prototypes():
    # Engine lifecycle
    engine.Engine_Initialize.argtypes = []
    engine.Engine_Initialize.restype = ctypes.c_bool
    
    engine.Engine_Shutdown.argtypes = []
    engine.Engine_Shutdown.restype = None
    
    # Screen capture
    engine.Engine_StartCapture.argtypes = [ctypes.c_int]
    engine.Engine_StartCapture.restype = ctypes.c_bool
    
    engine.Engine_StopCapture.argtypes = []
    engine.Engine_StopCapture.restype = None
    
    engine.Engine_IsCapturing.argtypes = []
    engine.Engine_IsCapturing.restype = ctypes.c_bool
    
    # Preview frame
    engine.Engine_GetPreviewFrame.argtypes = [
        ctypes.POINTER(ctypes.c_void_p),
        ctypes.POINTER(ctypes.c_int),
        ctypes.POINTER(ctypes.c_int),
        ctypes.POINTER(ctypes.c_int)
    ]
    engine.Engine_GetPreviewFrame.restype = ctypes.c_bool
    
    engine.Engine_ReleasePreviewFrame.argtypes = []
    engine.Engine_ReleasePreviewFrame.restype = None
    
    # ROI
    engine.Engine_SetROI.argtypes = [ctypes.c_int, ctypes.c_int, ctypes.c_int, ctypes.c_int]
    engine.Engine_SetROI.restype = None
    
    engine.Engine_GetROI.argtypes = [
        ctypes.POINTER(ctypes.c_int),
        ctypes.POINTER(ctypes.c_int),
        ctypes.POINTER(ctypes.c_int),
        ctypes.POINTER(ctypes.c_int)
    ]
    engine.Engine_GetROI.restype = None
    
    # Settings
    engine.Engine_SetProcessingMode.argtypes = [ctypes.c_int, ctypes.c_int, ctypes.c_int]
    engine.Engine_SetProcessingMode.restype = None
    
    engine.Engine_SetCaptureFPS.argtypes = [ctypes.c_int]
    engine.Engine_SetCaptureFPS.restype = None

    engine.Engine_GetProcessingBackend.argtypes = []
    engine.Engine_GetProcessingBackend.restype = ctypes.c_int
    
    # DeckLink devices
    engine.Engine_GetDeckLinkDevices.argtypes = [ctypes.c_char_p, ctypes.c_int]
    engine.Engine_GetDeckLinkDevices.restype = ctypes.c_int
    
    engine.Engine_GetDeckLinkDeviceCount.argtypes = []
    engine.Engine_GetDeckLinkDeviceCount.restype = ctypes.c_int
    
    # Output control
    engine.Engine_StartOutput.argtypes = [ctypes.c_int, ctypes.c_int, ctypes.c_int, ctypes.c_int]
    engine.Engine_StartOutput.restype = ctypes.c_bool

    engine.Engine_SetDeckLinkOutputOptions.argtypes = [
        ctypes.c_int,
        ctypes.c_int,
        ctypes.c_int,
        ctypes.c_int,
    ]
    engine.Engine_SetDeckLinkOutputOptions.restype = None
    
    engine.Engine_StopOutput.argtypes = []
    engine.Engine_StopOutput.restype = None
    
    engine.Engine_IsOutputRunning.argtypes = []
    engine.Engine_IsOutputRunning.restype = ctypes.c_bool

    # Stats
    engine.Engine_GetStats.argtypes = [
        ctypes.POINTER(ctypes.c_float),
        ctypes.POINTER(ctypes.c_float),
        ctypes.POINTER(ctypes.c_int)
    ]
    engine.Engine_GetStats.restype = None
    
    engine.Engine_GetLastError.argtypes = []
    engine.Engine_GetLastError.restype = ctypes.c_char_p

setup_function_prototypes()

class ROISelector(QLabel):
    """Custom ROI selector overlay"""
    
    roiChanged = pyqtSignal(QRect)
    
    def __init__(self, parent=None):
        super().__init__(parent)
        self.roi = QRect(200, 100, 400, 225)  # Default 16:9 region
        self.dragging = False
        self.resizing = False
        self.resize_handle = None
        self.drag_start = QPoint()
        self.drag_start_roi = QRect()
        self.setMouseTracking(True)
        self.setStyleSheet("background: transparent;")
        
        # Handle size
        self.handle_size = 8
        
    def paintEvent(self, event):
        if self.width() <= 0 or self.height() <= 0:
            return
            
        painter = QPainter(self)
        painter.setRenderHint(QPainter.RenderHint.Antialiasing)

        # Draw a subtle selector canvas so this panel reads like a position map.
        frame_rect = self.rect().adjusted(1, 1, -1, -1)
        painter.fillRect(frame_rect, QColor(10, 10, 10))

        grid_pen = QPen(QColor(255, 255, 255, 28), 1)
        painter.setPen(grid_pen)
        for x in range(1, 4):
            x_pos = int(frame_rect.left() + frame_rect.width() * x / 4)
            painter.drawLine(x_pos, frame_rect.top(), x_pos, frame_rect.bottom())
        for y in range(1, 4):
            y_pos = int(frame_rect.top() + frame_rect.height() * y / 4)
            painter.drawLine(frame_rect.left(), y_pos, frame_rect.right(), y_pos)

        guide_pen = QPen(QColor(0, 200, 255, 60), 1, Qt.PenStyle.DashLine)
        painter.setPen(guide_pen)
        painter.drawLine(frame_rect.center().x(), frame_rect.top(), frame_rect.center().x(), frame_rect.bottom())
        painter.drawLine(frame_rect.left(), frame_rect.center().y(), frame_rect.right(), frame_rect.center().y())

        painter.setPen(QPen(QColor(255, 170, 0, 120), 2))
        painter.setBrush(Qt.BrushStyle.NoBrush)
        painter.drawRoundedRect(frame_rect, 10, 10)
        
        # Create semi-transparent overlay
        overlay = QColor(0, 0, 0, 100)
        painter.fillRect(self.rect(), overlay)
        
        # Clear ROI area (make it transparent)
        painter.setCompositionMode(QPainter.CompositionMode.CompositionMode_Clear)
        painter.fillRect(self.roi, Qt.GlobalColor.transparent)
        painter.setCompositionMode(QPainter.CompositionMode.CompositionMode_SourceOver)
        
        # Draw ROI rectangle
        pen = QPen(QColor(255, 255, 0), 3)
        pen.setStyle(Qt.PenStyle.DashLine)
        painter.setPen(pen)
        painter.setBrush(Qt.BrushStyle.NoBrush)
        painter.drawRect(self.roi)
        
        # Draw handles
        painter.setPen(QPen(QColor(255, 255, 255), 1))
        painter.setBrush(QBrush(QColor(192, 192, 192)))

        handle_thickness = max(4, self.handle_size // 2)
        handle_length = self.handle_size * 3

        # Corner handles as L-shaped bars.
        painter.drawRect(self.roi.left(), self.roi.top() - handle_thickness // 2, handle_length, handle_thickness)
        painter.drawRect(self.roi.left() - handle_thickness // 2, self.roi.top(), handle_thickness, handle_length)

        painter.drawRect(self.roi.right() - handle_length, self.roi.top() - handle_thickness // 2, handle_length, handle_thickness)
        painter.drawRect(self.roi.right() - handle_thickness // 2, self.roi.top(), handle_thickness, handle_length)

        painter.drawRect(self.roi.left(), self.roi.bottom() - handle_thickness // 2, handle_length, handle_thickness)
        painter.drawRect(self.roi.left() - handle_thickness // 2, self.roi.bottom() - handle_length, handle_thickness, handle_length)

        painter.drawRect(self.roi.right() - handle_length, self.roi.bottom() - handle_thickness // 2, handle_length, handle_thickness)
        painter.drawRect(self.roi.right() - handle_thickness // 2, self.roi.bottom() - handle_length, handle_thickness, handle_length)

        # Edge handles as centered bars.
        center_top = QPoint(self.roi.center().x(), self.roi.top())
        center_bottom = QPoint(self.roi.center().x(), self.roi.bottom())
        center_left = QPoint(self.roi.left(), self.roi.center().y())
        center_right = QPoint(self.roi.right(), self.roi.center().y())

        painter.drawRect(center_top.x() - handle_length // 2, center_top.y() - handle_thickness // 2, handle_length, handle_thickness)
        painter.drawRect(center_bottom.x() - handle_length // 2, center_bottom.y() - handle_thickness // 2, handle_length, handle_thickness)
        painter.drawRect(center_left.x() - handle_thickness // 2, center_left.y() - handle_length // 2, handle_thickness, handle_length)
        painter.drawRect(center_right.x() - handle_thickness // 2, center_right.y() - handle_length // 2, handle_thickness, handle_length)
        
        # Draw size text
        painter.setPen(Qt.GlobalColor.white)
        painter.setFont(QFont("Arial", 8))
        text = f"{self.roi.width()}x{self.roi.height()}"
        text_rect = painter.fontMetrics().boundingRect(text)
        text_pos = QPoint(self.roi.right() - text_rect.width() - 5,
                         self.roi.bottom() - 5)
        painter.drawText(text_pos, text)

        painter.setPen(QColor(200, 200, 200, 130))
        painter.setFont(QFont("Arial", 7))
        painter.drawText(
            frame_rect.adjusted(8, 6, -8, -6),
            int(Qt.AlignmentFlag.AlignLeft | Qt.AlignmentFlag.AlignTop),
            "Screen map",
        )
    
    def mousePressEvent(self, event):
        if event.button() == Qt.MouseButton.LeftButton:
            pos = event.pos()
            self.resize_handle = self.get_resize_handle(pos)
            
            if self.resize_handle:
                self.resizing = True
            elif self.roi.contains(pos):
                self.dragging = True
                
            self.drag_start = pos
            self.drag_start_roi = QRect(self.roi)
            event.accept()
    
    def mouseMoveEvent(self, event):
        pos = event.pos()
        
        # Update cursor
        handle = self.get_resize_handle(pos)
        if handle:
            if handle in ['tl', 'br']:
                self.setCursor(Qt.CursorShape.SizeFDiagCursor)
            elif handle in ['tr', 'bl']:
                self.setCursor(Qt.CursorShape.SizeBDiagCursor)
            elif handle in ['t', 'b']:
                self.setCursor(Qt.CursorShape.SizeVerCursor)
            elif handle in ['l', 'r']:
                self.setCursor(Qt.CursorShape.SizeHorCursor)
        elif self.roi.contains(pos):
            self.setCursor(Qt.CursorShape.SizeAllCursor)
        else:
            self.setCursor(Qt.CursorShape.ArrowCursor)
        
        # Handle dragging
        if self.dragging and event.buttons() == Qt.MouseButton.LeftButton:
            delta = pos - self.drag_start
            new_roi = QRect(self.drag_start_roi)
            new_roi.translate(delta)
            self.set_roi(new_roi)
            
        # Handle resizing
        elif self.resizing and event.buttons() == Qt.MouseButton.LeftButton:
            delta = pos - self.drag_start
            new_roi = QRect(self.drag_start_roi)
            
            if self.resize_handle == 'tl':
                new_roi.setTopLeft(self.drag_start_roi.topLeft() + delta)
            elif self.resize_handle == 'tr':
                new_roi.setTopRight(self.drag_start_roi.topRight() + delta)
            elif self.resize_handle == 'bl':
                new_roi.setBottomLeft(self.drag_start_roi.bottomLeft() + delta)
            elif self.resize_handle == 'br':
                new_roi.setBottomRight(self.drag_start_roi.bottomRight() + delta)
            elif self.resize_handle == 't':
                new_roi.setTop(self.drag_start_roi.top() + delta.y())
            elif self.resize_handle == 'b':
                new_roi.setBottom(self.drag_start_roi.bottom() + delta.y())
            elif self.resize_handle == 'l':
                new_roi.setLeft(self.drag_start_roi.left() + delta.x())
            elif self.resize_handle == 'r':
                new_roi.setRight(self.drag_start_roi.right() + delta.x())
            
            self.set_roi(new_roi)
    
    def mouseReleaseEvent(self, event):
        self.dragging = False
        self.resizing = False
        self.setCursor(Qt.CursorShape.ArrowCursor)
    
    def get_resize_handle(self, pos):
        """Determine which resize handle is at position"""
        handle_size = self.handle_size * 2
        
        # Check corners
        if QRect(self.roi.topLeft() - QPoint(handle_size//2, handle_size//2),
                QSize(handle_size, handle_size)).contains(pos):
            return 'tl'
        if QRect(self.roi.topRight() - QPoint(handle_size//2, handle_size//2),
                QSize(handle_size, handle_size)).contains(pos):
            return 'tr'
        if QRect(self.roi.bottomLeft() - QPoint(handle_size//2, handle_size//2),
                QSize(handle_size, handle_size)).contains(pos):
            return 'bl'
        if QRect(self.roi.bottomRight() - QPoint(handle_size//2, handle_size//2),
                QSize(handle_size, handle_size)).contains(pos):
            return 'br'
        
        # Check edges
        center = self.roi.center()
        if abs(pos.y() - self.roi.top()) < handle_size and \
           abs(pos.x() - center.x()) < self.roi.width()//2:
            return 't'
        if abs(pos.y() - self.roi.bottom()) < handle_size and \
           abs(pos.x() - center.x()) < self.roi.width()//2:
            return 'b'
        if abs(pos.x() - self.roi.left()) < handle_size and \
           abs(pos.y() - center.y()) < self.roi.height()//2:
            return 'l'
        if abs(pos.x() - self.roi.right()) < handle_size and \
           abs(pos.y() - center.y()) < self.roi.height()//2:
            return 'r'
        
        return None
    
    def set_roi(self, new_roi):
        """Set ROI with bounds checking"""
        bounds = self.rect().adjusted(0, 0, -1, -1)
        
        # Clamp to image bounds
        new_roi.setLeft(max(bounds.left(), new_roi.left()))
        new_roi.setTop(max(bounds.top(), new_roi.top()))
        new_roi.setRight(min(bounds.right(), new_roi.right()))
        new_roi.setBottom(min(bounds.bottom(), new_roi.bottom()))
        
        # Enforce minimum size
        if new_roi.width() < 50:
            new_roi.setWidth(50)
        if new_roi.height() < 28:  # 50 * 9/16 ≈ 28
            new_roi.setHeight(28)
        
        if new_roi.right() > bounds.right():
            new_roi.moveRight(bounds.right())
        if new_roi.bottom() > bounds.bottom():
            new_roi.moveBottom(bounds.bottom())

        if new_roi != self.roi:
            self.roi = new_roi
            self.update()
            self.roiChanged.emit(self.roi)


class ScreenROIOverlay(QWidget):
    """Transparent on-screen ROI overlay synced with the internal selector."""

    roiChanged = pyqtSignal(QRect)

    def __init__(self, parent=None):
        super().__init__(parent)
        self.roi = QRect(200, 100, 400, 225)
        self.dragging = False
        self.resizing = False
        self.resize_handle = None
        self.drag_start = QPoint()
        self.drag_start_roi = QRect()
        self.handle_size = 10
        self._bounds = QRect()
        self._capture_exclusion_requested = True
        self._capture_exclusion_active = False

        self.setAttribute(Qt.WidgetAttribute.WA_TranslucentBackground, True)
        self.setAttribute(Qt.WidgetAttribute.WA_ShowWithoutActivating, True)
        self.setWindowFlags(
            Qt.WindowType.FramelessWindowHint |
            Qt.WindowType.Tool |
            Qt.WindowType.WindowStaysOnTopHint
        )
        self.setMouseTracking(True)

    def set_overlay_bounds(self, bounds):
        self._bounds = QRect(bounds)
        self.setGeometry(bounds)
        self.set_roi(self.roi, emit_signal=False)

    def set_capture_excluded(self, excluded):
        self._capture_exclusion_requested = excluded
        self._capture_exclusion_active = False
        if self.isVisible():
            self._capture_exclusion_active = self._apply_capture_exclusion()

    def is_capture_exclusion_active(self):
        return self._capture_exclusion_active

    def _apply_capture_exclusion(self):
        if not self._capture_exclusion_requested:
            return set_window_capture_exclusion(self.winId(), False)
        return set_window_capture_exclusion(self.winId(), True)

    def showEvent(self, event):
        super().showEvent(event)
        self._capture_exclusion_active = self._apply_capture_exclusion()

    def paintEvent(self, event):
        if self.width() <= 0 or self.height() <= 0:
            return

        painter = QPainter(self)
        painter.setRenderHint(QPainter.RenderHint.Antialiasing)

        pen = QPen(QColor(255, 255, 0), 4)
        pen.setStyle(Qt.PenStyle.SolidLine)
        painter.setPen(pen)
        painter.setBrush(Qt.BrushStyle.NoBrush)
        painter.drawRect(self.roi)

        painter.setPen(QPen(QColor(255, 255, 255), 1))
        painter.setBrush(QBrush(QColor(192, 192, 192, 220)))
        handle_thickness = max(4, self.handle_size // 2)
        handle_length = self.handle_size * 3

        painter.drawRect(self.roi.left(), self.roi.top() - handle_thickness // 2, handle_length, handle_thickness)
        painter.drawRect(self.roi.left() - handle_thickness // 2, self.roi.top(), handle_thickness, handle_length)

        painter.drawRect(self.roi.right() - handle_length, self.roi.top() - handle_thickness // 2, handle_length, handle_thickness)
        painter.drawRect(self.roi.right() - handle_thickness // 2, self.roi.top(), handle_thickness, handle_length)

        painter.drawRect(self.roi.left(), self.roi.bottom() - handle_thickness // 2, handle_length, handle_thickness)
        painter.drawRect(self.roi.left() - handle_thickness // 2, self.roi.bottom() - handle_length, handle_thickness, handle_length)

        painter.drawRect(self.roi.right() - handle_length, self.roi.bottom() - handle_thickness // 2, handle_length, handle_thickness)
        painter.drawRect(self.roi.right() - handle_thickness // 2, self.roi.bottom() - handle_length, handle_thickness, handle_length)

        center_top = QPoint(self.roi.center().x(), self.roi.top())
        center_bottom = QPoint(self.roi.center().x(), self.roi.bottom())
        center_left = QPoint(self.roi.left(), self.roi.center().y())
        center_right = QPoint(self.roi.right(), self.roi.center().y())

        painter.drawRect(center_top.x() - handle_length // 2, center_top.y() - handle_thickness // 2, handle_length, handle_thickness)
        painter.drawRect(center_bottom.x() - handle_length // 2, center_bottom.y() - handle_thickness // 2, handle_length, handle_thickness)
        painter.drawRect(center_left.x() - handle_thickness // 2, center_left.y() - handle_length // 2, handle_thickness, handle_length)
        painter.drawRect(center_right.x() - handle_thickness // 2, center_right.y() - handle_length // 2, handle_thickness, handle_length)

    def mousePressEvent(self, event):
        if event.button() != Qt.MouseButton.LeftButton:
            return
        pos = event.pos()
        self.resize_handle = self.get_resize_handle(pos)
        if self.resize_handle:
            self.resizing = True
        elif self.roi.contains(pos):
            self.dragging = True
        else:
            event.ignore()
            return

        self.drag_start = pos
        self.drag_start_roi = QRect(self.roi)
        event.accept()

    def mouseMoveEvent(self, event):
        pos = event.pos()
        handle = self.get_resize_handle(pos)
        if handle:
            if handle in ['tl', 'br']:
                self.setCursor(Qt.CursorShape.SizeFDiagCursor)
            elif handle in ['tr', 'bl']:
                self.setCursor(Qt.CursorShape.SizeBDiagCursor)
            elif handle in ['t', 'b']:
                self.setCursor(Qt.CursorShape.SizeVerCursor)
            elif handle in ['l', 'r']:
                self.setCursor(Qt.CursorShape.SizeHorCursor)
        elif self.roi.contains(pos):
            self.setCursor(Qt.CursorShape.SizeAllCursor)
        else:
            self.setCursor(Qt.CursorShape.ArrowCursor)

        if self.dragging and event.buttons() == Qt.MouseButton.LeftButton:
            delta = pos - self.drag_start
            new_roi = QRect(self.drag_start_roi)
            new_roi.translate(delta)
            self.set_roi(new_roi)
        elif self.resizing and event.buttons() == Qt.MouseButton.LeftButton:
            delta = pos - self.drag_start
            new_roi = QRect(self.drag_start_roi)
            if self.resize_handle == 'tl':
                new_roi.setTopLeft(self.drag_start_roi.topLeft() + delta)
            elif self.resize_handle == 'tr':
                new_roi.setTopRight(self.drag_start_roi.topRight() + delta)
            elif self.resize_handle == 'bl':
                new_roi.setBottomLeft(self.drag_start_roi.bottomLeft() + delta)
            elif self.resize_handle == 'br':
                new_roi.setBottomRight(self.drag_start_roi.bottomRight() + delta)
            elif self.resize_handle == 't':
                new_roi.setTop(self.drag_start_roi.top() + delta.y())
            elif self.resize_handle == 'b':
                new_roi.setBottom(self.drag_start_roi.bottom() + delta.y())
            elif self.resize_handle == 'l':
                new_roi.setLeft(self.drag_start_roi.left() + delta.x())
            elif self.resize_handle == 'r':
                new_roi.setRight(self.drag_start_roi.right() + delta.x())
            self.set_roi(new_roi)

    def mouseReleaseEvent(self, event):
        self.dragging = False
        self.resizing = False
        self.resize_handle = None
        self.setCursor(Qt.CursorShape.ArrowCursor)

    def get_resize_handle(self, pos):
        handle_size = self.handle_size * 2
        if QRect(self.roi.topLeft() - QPoint(handle_size//2, handle_size//2),
                 QSize(handle_size, handle_size)).contains(pos):
            return 'tl'
        if QRect(self.roi.topRight() - QPoint(handle_size//2, handle_size//2),
                 QSize(handle_size, handle_size)).contains(pos):
            return 'tr'
        if QRect(self.roi.bottomLeft() - QPoint(handle_size//2, handle_size//2),
                 QSize(handle_size, handle_size)).contains(pos):
            return 'bl'
        if QRect(self.roi.bottomRight() - QPoint(handle_size//2, handle_size//2),
                 QSize(handle_size, handle_size)).contains(pos):
            return 'br'

        center = self.roi.center()
        if abs(pos.y() - self.roi.top()) < handle_size and abs(pos.x() - center.x()) < self.roi.width() // 2:
            return 't'
        if abs(pos.y() - self.roi.bottom()) < handle_size and abs(pos.x() - center.x()) < self.roi.width() // 2:
            return 'b'
        if abs(pos.x() - self.roi.left()) < handle_size and abs(pos.y() - center.y()) < self.roi.height() // 2:
            return 'l'
        if abs(pos.x() - self.roi.right()) < handle_size and abs(pos.y() - center.y()) < self.roi.height() // 2:
            return 'r'
        return None

    def set_roi(self, new_roi, emit_signal=True):
        bounds = self.rect().adjusted(0, 0, -1, -1)
        if bounds.width() <= 0 or bounds.height() <= 0:
            return

        new_roi = QRect(new_roi)
        new_roi.setLeft(max(bounds.left(), new_roi.left()))
        new_roi.setTop(max(bounds.top(), new_roi.top()))
        new_roi.setRight(min(bounds.right(), new_roi.right()))
        new_roi.setBottom(min(bounds.bottom(), new_roi.bottom()))

        if new_roi.width() < 50:
            new_roi.setWidth(50)
        if new_roi.height() < 28:
            new_roi.setHeight(28)

        if new_roi.right() > bounds.right():
            new_roi.moveRight(bounds.right())
        if new_roi.bottom() > bounds.bottom():
            new_roi.moveBottom(bounds.bottom())

        if new_roi != self.roi:
            self.roi = new_roi
            self.update()
            if emit_signal:
                self.roiChanged.emit(self.roi)

class StatsWidget(QWidget):
    """Widget for displaying performance stats"""
    
    def __init__(self, parent=None):
        super().__init__(parent)
        self.capture_fps = 0.0
        self.output_fps = 0.0
        self.queue_fill = 0
        self.setFixedHeight(34)
        self.setMinimumWidth(320)
        
    def update_stats(self, capture_fps, output_fps, queue_fill):
        self.capture_fps = capture_fps
        self.output_fps = output_fps
        self.queue_fill = queue_fill
        self.update()
    
    def paintEvent(self, event):
        painter = QPainter(self)
        painter.setRenderHint(QPainter.RenderHint.Antialiasing)
        
        # Draw background
        painter.fillRect(self.rect(), QColor(34, 37, 43))
        
        # Draw text
        painter.setPen(Qt.GlobalColor.white)
        painter.setFont(QFont("Consolas", 9))
        
        y = 21
        painter.drawText(10, y, f"Capture {self.capture_fps:.1f} fps")
        painter.drawText(122, y, f"Output {self.output_fps:.1f} fps")
        painter.drawText(230, y, f"Queue {self.queue_fill}/4")
        
        # Draw queue bar
        bar_rect = QRect(max(300, self.width() - 112), 8, 92, 18)
        painter.setPen(QPen(Qt.GlobalColor.white, 1))
        painter.setBrush(Qt.BrushStyle.NoBrush)
        painter.drawRect(bar_rect)
        
        if self.queue_fill > 0:
            fill_width = int(bar_rect.width() * self.queue_fill / 4)
            fill_rect = QRect(bar_rect.x(), bar_rect.y(), fill_width, bar_rect.height())
            
            # Color based on fill level
            if self.queue_fill <= 2:
                color = QColor(0, 255, 0, 100)  # Green
            elif self.queue_fill == 3:
                color = QColor(255, 255, 0, 100)  # Yellow
            else:
                color = QColor(255, 0, 0, 100)  # Red
            
            painter.fillRect(fill_rect, color)

class MainWindow(QMainWindow):
    def __init__(self):
        super().__init__()
        self.setWindowTitle("DDNews-ROI")
        self.setGeometry(320, 80, 940, 620)
        self.setFixedSize(940, 620)
        self._updating_roi = False
        self.frame_width = 640
        self.frame_height = 360
        self.selector_content_rect = QRect(0, 0, 320, 180)
        self._updating_external_overlay = False
        self._overlay_capture_warning_shown = False
        self._last_update_info = None
        self._last_device_list = None
        self.external_roi_overlay = ScreenROIOverlay()
        self.external_roi_overlay.roiChanged.connect(self.on_external_roi_changed)
        self._locked_output_widgets = []
        
        # Set application style
        self.setStyleSheet("""
            QMainWindow {
                background-color: #1e1e1e;
            }
            QLabel {
                color: #ffffff;
            }
            QGroupBox {
                color: #ffffff;
                border: 2px solid #333;
                border-radius: 5px;
                margin-top: 10px;
                font-weight: bold;
            }
            QGroupBox::title {
                subcontrol-origin: margin;
                left: 10px;
                padding: 0 5px 0 5px;
            }
            QComboBox, QSpinBox, QPushButton {
                background-color: #24282f;
                color: #ffffff;
                border: 1px solid #4e5866;
                padding: 6px 8px;
                border-radius: 6px;
                min-height: 20px;
            }
            QComboBox:hover, QSpinBox:hover, QPushButton:hover {
                border-color: #2aa3ff;
                background-color: #2d3440;
            }
            QComboBox:focus, QSpinBox:focus {
                border-color: #5cc8ff;
                background-color: #303846;
            }
            QComboBox::drop-down {
                border: none;
                width: 28px;
            }
            QComboBox::down-arrow {
                image: none;
                border-left: 5px solid transparent;
                border-right: 5px solid transparent;
                border-top: 6px solid #b7dfff;
                margin-right: 8px;
            }
            QComboBox QAbstractItemView {
                background-color: #1b1f26;
                color: #f3f7fb;
                border: 1px solid #4e5866;
                selection-background-color: #1f6feb;
                selection-color: #ffffff;
                outline: 0;
                padding: 4px;
            }
            QComboBox QAbstractItemView::item {
                min-height: 28px;
                padding: 6px 10px;
                background-color: #1b1f26;
                color: #f3f7fb;
            }
            QComboBox QAbstractItemView::item:selected {
                background-color: #1f6feb;
                color: #ffffff;
            }
            QComboBox QAbstractItemView::item:hover {
                background-color: #2b3542;
                color: #ffffff;
            }
            QSpinBox::up-button, QSpinBox::down-button {
                background-color: #313843;
                border: 1px solid #4e5866;
                width: 15px;
            }
            QSpinBox::up-button:hover, QSpinBox::down-button:hover {
                background-color: #3b4552;
            }
            QSpinBox::up-button:pressed, QSpinBox::down-button:pressed,
            QComboBox:pressed, QPushButton:pressed {
                background-color: #1d8fe1;
                border-color: #7dd3ff;
            }
            QCheckBox {
                color: #d7e0ea;
                spacing: 8px;
            }
            QCheckBox::indicator {
                width: 16px;
                height: 16px;
                border-radius: 4px;
                border: 1px solid #4e5866;
                background-color: #20242b;
            }
            QCheckBox::indicator:checked {
                background-color: #1f6feb;
                border-color: #79c0ff;
            }
            QStatusBar {
                color: #ffffff;
                background-color: #007acc;
            }
            QTabWidget::pane {
                border: 1px solid #333;
                background-color: #252526;
            }
            QScrollArea {
                background-color: #252526;
                border: none;
            }
            QScrollArea > QWidget > QWidget {
                background-color: #252526;
                color: #ffffff;
            }
            QScrollBar:vertical {
                background-color: #1f2329;
                width: 10px;
                margin: 2px;
                border-radius: 5px;
            }
            QScrollBar::handle:vertical {
                background-color: #4a5563;
                min-height: 24px;
                border-radius: 5px;
            }
            QScrollBar::handle:vertical:hover {
                background-color: #5b6878;
            }
            QScrollBar::add-line:vertical, QScrollBar::sub-line:vertical,
            QScrollBar::add-page:vertical, QScrollBar::sub-page:vertical {
                background: none;
                border: none;
            }
            QTabBar::tab {
                background-color: #24282f;
                color: #ffffff;
                padding: 9px 18px;
                margin-right: 2px;
                border-top-left-radius: 6px;
                border-top-right-radius: 6px;
            }
            QTabBar::tab:hover {
                background-color: #2e3743;
            }
            QTabBar::tab:selected {
                background-color: #1f6feb;
            }
        """)
        
        # Initialize engine
        if not engine.Engine_Initialize():
            self.show_error_dialog("Error", "Failed to initialize engine")
            sys.exit(1)
        
        # Start capture by default
        engine.Engine_StartCapture(0)
        
        # Setup UI
        self.setup_ui()
        self.setup_animations()
        
        # Setup timers
        self.setup_timers()
        
        # Load settings
        self.load_initial_settings()
    
    def setup_ui(self):
        """Create the user interface"""
        central = QWidget()
        self.setCentralWidget(central)
        main_layout = QVBoxLayout(central)
        main_layout.setSpacing(10)
        
        # Top section - Preview and selector
        top_widget = QWidget()
        top_layout = QHBoxLayout(top_widget)
        top_layout.setSpacing(12)
        top_layout.setContentsMargins(0, 0, 0, 0)
        
        # Main preview area
        preview_group = QGroupBox("Live Preview")
        preview_layout = QVBoxLayout(preview_group)
        preview_layout.setContentsMargins(8, 16, 8, 8)
        preview_layout.setSpacing(0)

        self.preview_label = QLabel()
        self.preview_label.setMinimumSize(560, 315)
        self.preview_label.setSizePolicy(QSizePolicy.Policy.Expanding, QSizePolicy.Policy.Expanding)
        self.preview_label.setStyleSheet("border: 1px solid #007acc; background-color: #000; padding: 0px;")
        self.preview_label.setAlignment(Qt.AlignmentFlag.AlignCenter)
        preview_layout.addWidget(self.preview_label)
        
        # Right column - screen selector and device settings
        right_column = QWidget()
        right_layout = QVBoxLayout(right_column)
        right_layout.setSpacing(12)
        right_layout.setContentsMargins(0, 0, 0, 0)
        right_column.setMinimumWidth(300)
        right_column.setMaximumWidth(300)
        right_column.setSizePolicy(QSizePolicy.Policy.Preferred, QSizePolicy.Policy.Expanding)
        
        selector_group = QGroupBox("Screen Selector")
        selector_layout = QVBoxLayout(selector_group)
        selector_layout.setContentsMargins(8, 16, 8, 8)
        selector_layout.setSpacing(6)
        selector_group.setFixedHeight(198)
        
        self.selector_label = QLabel()
        self.selector_label.setFixedSize(228, 128)
        self.selector_label.setStyleSheet(
            "border: 2px solid #ffaa00; "
            "background-color: #111; "
            "color: #888;"
        )
        self.selector_label.setAlignment(Qt.AlignmentFlag.AlignCenter)
        self.selector_label.setText("ROI map")
        selector_layout.addWidget(self.selector_label, alignment=Qt.AlignmentFlag.AlignHCenter)

        self.roi_selector = ROISelector(self.selector_label)
        self.roi_selector.setGeometry(self.selector_label.rect())
        self.roi_selector.roiChanged.connect(self.on_roi_changed)

        self.reset_button = QPushButton("Reset ROI")
        self.reset_button.setFixedHeight(26)
        self.reset_button.setMaximumWidth(92)
        self.reset_button.clicked.connect(self.reset_roi)
        selector_layout.addWidget(self.reset_button, alignment=Qt.AlignmentFlag.AlignRight)
        right_layout.addWidget(selector_group)

        roi_group = QGroupBox("ROI Controls")
        roi_layout = QVBoxLayout(roi_group)
        roi_layout.setContentsMargins(8, 14, 8, 6)
        roi_layout.setSpacing(4)
        roi_group.setFixedHeight(112)

        roi_scroll = QScrollArea()
        roi_scroll.setWidgetResizable(True)
        roi_scroll.setFrameShape(QFrame.Shape.NoFrame)
        roi_scroll.setHorizontalScrollBarPolicy(Qt.ScrollBarPolicy.ScrollBarAlwaysOff)
        roi_scroll.setVerticalScrollBarPolicy(Qt.ScrollBarPolicy.ScrollBarAlwaysOff)

        coord_widget = QWidget()
        coord_layout = QGridLayout(coord_widget)
        coord_layout.setContentsMargins(0, 0, 0, 0)
        coord_layout.setHorizontalSpacing(6)
        coord_layout.setVerticalSpacing(4)
        coord_layout.setColumnMinimumWidth(0, 42)
        coord_layout.setColumnMinimumWidth(2, 42)
        coord_layout.setColumnStretch(1, 1)
        coord_layout.setColumnStretch(3, 1)

        x_label = QLabel("X")
        x_label.setStyleSheet("color: #a9b8c8; font-size: 10px;")
        x_label.setAlignment(Qt.AlignmentFlag.AlignVCenter | Qt.AlignmentFlag.AlignLeft)
        coord_layout.addWidget(x_label, 0, 0)
        self.roi_x = QSpinBox()
        self.roi_x.setRange(0, 10000)
        self.roi_x.setFixedWidth(74)
        self.roi_x.valueChanged.connect(self.on_roi_spinbox_changed)
        coord_layout.addWidget(self.roi_x, 0, 1)

        y_label = QLabel("Y")
        y_label.setStyleSheet("color: #a9b8c8; font-size: 10px;")
        y_label.setAlignment(Qt.AlignmentFlag.AlignVCenter | Qt.AlignmentFlag.AlignLeft)
        coord_layout.addWidget(y_label, 0, 2)
        self.roi_y = QSpinBox()
        self.roi_y.setRange(0, 10000)
        self.roi_y.setFixedWidth(74)
        self.roi_y.valueChanged.connect(self.on_roi_spinbox_changed)
        coord_layout.addWidget(self.roi_y, 0, 3)

        w_label = QLabel("Width")
        w_label.setStyleSheet("color: #a9b8c8; font-size: 10px;")
        w_label.setAlignment(Qt.AlignmentFlag.AlignVCenter | Qt.AlignmentFlag.AlignLeft)
        coord_layout.addWidget(w_label, 1, 0)
        self.roi_w = QSpinBox()
        self.roi_w.setRange(10, 10000)
        self.roi_w.setFixedWidth(74)
        self.roi_w.valueChanged.connect(self.on_roi_spinbox_changed)
        coord_layout.addWidget(self.roi_w, 1, 1)

        h_label = QLabel("Height")
        h_label.setStyleSheet("color: #a9b8c8; font-size: 10px;")
        h_label.setAlignment(Qt.AlignmentFlag.AlignVCenter | Qt.AlignmentFlag.AlignLeft)
        coord_layout.addWidget(h_label, 1, 2)
        self.roi_h = QSpinBox()
        self.roi_h.setRange(10, 10000)
        self.roi_h.setFixedWidth(74)
        self.roi_h.valueChanged.connect(self.on_roi_spinbox_changed)
        coord_layout.addWidget(self.roi_h, 1, 3)

        self.lock_aspect = QCheckBox("Lock 16:9")
        self.lock_aspect.setChecked(True)
        self.lock_aspect.stateChanged.connect(self.on_aspect_lock_changed)
        coord_layout.addWidget(self.lock_aspect, 2, 0, 1, 2)

        self.show_screen_roi = QCheckBox("On-screen ROI")
        self.show_screen_roi.stateChanged.connect(self.on_screen_roi_toggled)
        coord_layout.addWidget(self.show_screen_roi, 2, 2, 1, 2)
        coord_layout.setRowStretch(3, 1)

        roi_scroll.setWidget(coord_widget)
        roi_layout.addWidget(roi_scroll)
        right_layout.addWidget(roi_group)
        
        top_layout.addWidget(right_column)
        top_layout.setStretch(0, 1)
        top_layout.addWidget(preview_group)
        top_layout.setStretch(1, 5)
        top_widget.setFixedHeight(324)
        
        main_layout.addWidget(top_widget)
        
        # Middle section - Settings tabs
        self.tabs = QTabWidget()
        
        # Input settings tab
        input_content = QWidget()
        input_layout = QGridLayout(input_content)
        input_layout.setContentsMargins(12, 10, 12, 10)
        input_layout.setHorizontalSpacing(10)
        input_layout.setVerticalSpacing(8)
        
        input_layout.addWidget(QLabel("Capture Frame Rate:"), 0, 0)
        self.capture_fps = QComboBox()
        self.capture_fps.addItems(["25", "50", "60", "75"])
        self.capture_fps.setCurrentText("75")
        self.capture_fps.currentTextChanged.connect(self.on_capture_fps_changed)
        input_layout.addWidget(self.capture_fps, 0, 1)
        
        input_layout.addWidget(QLabel("Processing Mode:"), 1, 0)
        self.proc_mode = QComboBox()
        self.proc_mode.addItems(["CPU", "IGPU", "DGPU"])
        self.proc_mode.currentTextChanged.connect(self.on_proc_mode_changed)
        input_layout.addWidget(self.proc_mode, 1, 1)
        
        input_layout.addWidget(QLabel("Monitor:"), 2, 0)
        self.monitor_combo = QComboBox()
        self.monitor_combo.addItems(["Monitor 1", "Monitor 2", "Monitor 3"])
        input_layout.addWidget(self.monitor_combo, 2, 1)
        
        input_layout.setRowStretch(3, 1)
        input_tab = QScrollArea()
        input_tab.setWidgetResizable(True)
        input_tab.setFrameShape(QFrame.Shape.NoFrame)
        input_tab.setHorizontalScrollBarPolicy(Qt.ScrollBarPolicy.ScrollBarAlwaysOff)
        input_tab.setWidget(input_content)
        self.tabs.addTab(input_tab, "Input Settings")
        
        # Output settings tab
        output_content = QWidget()
        output_layout = QGridLayout(output_content)
        output_layout.setContentsMargins(12, 10, 12, 10)
        output_layout.setHorizontalSpacing(10)
        output_layout.setVerticalSpacing(8)
        
        output_layout.addWidget(QLabel("Output Standard:"), 0, 0)
        self.output_fps = QComboBox()
        self.output_fps.addItems([
            "1080p24",
            "1080p25",
            "1080p30",
            "1080i50",
            "1080i60",
            "1080p50",
            "1080p60",
            "720p50",
            "720p60",
        ])
        self.output_fps.setCurrentText("1080p25")
        self.output_fps.currentTextChanged.connect(self.on_output_standard_changed)
        output_layout.addWidget(self.output_fps, 0, 1)
        
        output_layout.addWidget(QLabel("Resolution:"), 1, 0)
        self.output_res = QComboBox()
        resolutions = [
            "1920x1080",
            "1280x720",
            "1024x576",
            "720x576",
            "720x480"
        ]
        self.output_res.addItems(resolutions)
        self.output_res.setCurrentText("1920x1080")
        self.output_res.currentTextChanged.connect(self.on_output_res_changed)
        output_layout.addWidget(self.output_res, 1, 1)
        
        output_layout.addWidget(QLabel("Pixel Format:"), 2, 0)
        self.pixel_format = QComboBox()
        self.pixel_format.addItems(["8-bit YUV 4:2:2", "10-bit YUV 4:2:2"])
        output_layout.addWidget(self.pixel_format, 2, 1)

        output_layout.addWidget(QLabel("3G-SDI Mapping:"), 3, 0)
        self.sdi_level = QComboBox()
        self.sdi_level.addItems(["Level B (Normal)", "Level A"])
        output_layout.addWidget(self.sdi_level, 3, 1)

        output_layout.addWidget(QLabel("Embedded Audio:"), 4, 0)
        self.audio_output = QComboBox()
        self.audio_output.addItems(["Off", "2 Channels", "8 Channels", "16 Channels"])
        output_layout.addWidget(self.audio_output, 4, 1)

        output_layout.addWidget(QLabel("Timecode:"), 5, 0)
        self.timecode_mode = QComboBox()
        self.timecode_mode.addItems(["None", "RP188 VITC1", "RP188 Any"])
        output_layout.addWidget(self.timecode_mode, 5, 1)

        output_layout.addWidget(QLabel("Frame Buffer Size:"), 6, 0)
        self.buffer_size = QComboBox()
        self.buffer_size.addItems(["1", "2", "3", "4"])
        self.buffer_size.setCurrentText("2")
        output_layout.addWidget(self.buffer_size, 6, 1)

        output_layout.addWidget(QLabel("Output Device:"), 7, 0)
        self.device_combo = QComboBox()
        self.device_combo.setMaxVisibleItems(12)
        device_view = QListView()
        device_view.setVerticalScrollMode(QAbstractItemView.ScrollMode.ScrollPerPixel)
        device_view.setUniformItemSizes(True)
        self.device_combo.setView(device_view)
        output_layout.addWidget(self.device_combo, 7, 1)

        self.refresh_devices_btn = QPushButton("Refresh Devices")
        self.refresh_devices_btn.clicked.connect(self.refresh_devices)
        output_layout.addWidget(self.refresh_devices_btn, 8, 0, 1, 2)
        
        output_layout.setRowStretch(9, 1)
        output_tab = QScrollArea()
        output_tab.setWidgetResizable(True)
        output_tab.setFrameShape(QFrame.Shape.NoFrame)
        output_tab.setHorizontalScrollBarPolicy(Qt.ScrollBarPolicy.ScrollBarAlwaysOff)
        output_tab.setWidget(output_content)
        self.tabs.addTab(output_tab, "Output Settings")
        
        # Advanced tab
        advanced_content = QWidget()
        advanced_layout = QVBoxLayout(advanced_content)
        advanced_layout.setContentsMargins(12, 10, 12, 10)
        advanced_layout.setSpacing(8)
        
        # Log viewer
        advanced_layout.addWidget(QLabel("System Log:"))
        self.log_view = QTextEdit()
        self.log_view.setReadOnly(True)
        self.log_view.setMaximumHeight(95)
        self.log_view.setStyleSheet("background-color: #1e1e1e; color: #00ff00; font-family: Consolas;")
        advanced_layout.addWidget(self.log_view)
        
        # Debug options
        updates_group = QGroupBox("Version & Updates")
        updates_layout = QGridLayout(updates_group)
        updates_layout.setHorizontalSpacing(10)
        updates_layout.setVerticalSpacing(6)

        updates_layout.addWidget(QLabel("Current Version:"), 0, 0)
        self.current_version_label = QLabel(APP_VERSION)
        updates_layout.addWidget(self.current_version_label, 0, 1)

        updates_layout.addWidget(QLabel("Update Status:"), 1, 0)
        self.update_status_label = QLabel("Not checked")
        updates_layout.addWidget(self.update_status_label, 1, 1)

        self.check_updates_btn = QPushButton("Check for Updates")
        self.check_updates_btn.clicked.connect(self.on_check_for_updates)
        updates_layout.addWidget(self.check_updates_btn, 2, 0, 1, 2)

        advanced_layout.addWidget(updates_group)
        advanced_layout.addStretch()
        advanced_tab = QScrollArea()
        advanced_tab.setWidgetResizable(True)
        advanced_tab.setFrameShape(QFrame.Shape.NoFrame)
        advanced_tab.setHorizontalScrollBarPolicy(Qt.ScrollBarPolicy.ScrollBarAlwaysOff)
        advanced_tab.setWidget(advanced_content)
        
        self.tabs.addTab(advanced_tab, "Advanced")
        self.tabs.setFixedHeight(158)
        
        main_layout.addWidget(self.tabs)
        
        # Bottom controls and stats
        bottom_layout = QHBoxLayout()
        bottom_layout.setSpacing(10)
        
        self.start_button = QPushButton("Start Output")
        self.start_button.setFixedHeight(34)
        self.start_button.setStyleSheet("""
            QPushButton {
                background-color: #3fb950;
                color: white;
                font-size: 13px;
                font-weight: bold;
                border: 1px solid #74d88b;
                border-radius: 8px;
            }
            QPushButton:hover {
                background-color: #49c761;
                border-color: #9be9a8;
            }
            QPushButton:pressed {
                background-color: #2f9e44;
                border-color: #c2ffd1;
            }
        """)
        self.start_button.clicked.connect(self.on_start_stop)
        self.start_button.setMinimumWidth(170)
        bottom_layout.addWidget(self.start_button)
        
        self.quit_button = QPushButton("Quit")
        self.quit_button.setFixedHeight(34)
        self.quit_button.clicked.connect(self.close)
        self.quit_button.setMinimumWidth(110)
        bottom_layout.addWidget(self.quit_button)

        self.stats_widget = StatsWidget()
        bottom_layout.addWidget(self.stats_widget, 1)
        
        main_layout.addLayout(bottom_layout)
        
        # Status bar
        self.status_label = QLabel("Ready")
        self.statusBar().addWidget(self.status_label)
        self.statusBar().setStyleSheet("background-color: #007acc; color: white;")

        self._locked_output_widgets = [
            self.capture_fps,
            self.proc_mode,
            self.monitor_combo,
            self.output_fps,
            self.output_res,
            self.pixel_format,
            self.sdi_level,
            self.audio_output,
            self.timecode_mode,
            self.buffer_size,
            self.device_combo,
            self.refresh_devices_btn,
        ]
        
        # Log message
        self.log("Application started")
        if ENGINE_IS_MOCK:
            self.log("Running in mock mode - live desktop capture is unavailable until video_engine.dll is built", "warning")

    def setup_animations(self):
        """Add lightweight glow animations to clickable controls."""
        animated_widgets = [
            self.start_button,
            self.reset_button,
            self.quit_button,
            self.refresh_devices_btn,
            self.check_updates_btn,
        ]
        for widget in animated_widgets:
            self._attach_click_animation(widget)

    def _attach_click_animation(self, widget):
        effect = QGraphicsDropShadowEffect(self)
        effect.setBlurRadius(0)
        effect.setOffset(0, 0)
        effect.setColor(QColor(31, 111, 235, 0))
        widget.setGraphicsEffect(effect)

        animation = QPropertyAnimation(effect, b"blurRadius", self)
        animation.setDuration(180)
        animation.setStartValue(0)
        animation.setKeyValueAt(0.35, 18)
        animation.setEndValue(0)
        animation.setEasingCurve(QEasingCurve.Type.OutCubic)

        def trigger_glow():
            effect.setColor(QColor(92, 200, 255, 180))
            animation.stop()
            animation.start()

        widget.clicked.connect(trigger_glow)

    def show_error_dialog(self, title, message):
        box = QMessageBox(self)
        box.setIcon(QMessageBox.Icon.Critical)
        box.setWindowTitle(title)
        box.setText(message)
        box.setStyleSheet("""
            QMessageBox {
                background-color: #000000;
            }
            QMessageBox QLabel {
                color: #ffffff;
                background-color: #000000;
            }
            QMessageBox QPushButton {
                background-color: #111111;
                color: #ffffff;
                border: 1px solid #4a4a4a;
                padding: 6px 14px;
                border-radius: 6px;
                min-width: 88px;
            }
            QMessageBox QPushButton:hover {
                background-color: #1c1c1c;
                border-color: #7a7a7a;
            }
            QMessageBox QPushButton:pressed {
                background-color: #2a2a2a;
            }
        """)
        box.exec()

    def show_update_dialog(self, update_info):
        box = QMessageBox(self)
        box.setIcon(QMessageBox.Icon.Information)
        box.setWindowTitle("Software Update")

        current_version = update_info.get("current_version", APP_VERSION)
        latest_version = update_info.get("latest_version", current_version)
        notes = update_info.get("notes", "").strip() or "No release notes available."
        update_available = bool(update_info.get("update_available", False))
        status_text = (
            f"Current Version: {current_version}\n"
            f"Latest Version: {latest_version}\n\n"
        )
        if update_available:
            status_text += "What is New:\n" + notes
        else:
            status_text += "You are using the latest version."
            if notes:
                status_text += "\n\nRelease Notes:\n" + notes

        box.setText(status_text)
        install_button = box.addButton("Install Update", QMessageBox.ButtonRole.AcceptRole)
        cancel_button = box.addButton("Cancel", QMessageBox.ButtonRole.RejectRole)
        install_button.setEnabled(update_available)
        box.setStyleSheet("""
            QMessageBox {
                background-color: #000000;
            }
            QMessageBox QLabel {
                color: #ffffff;
                background-color: #000000;
                min-width: 420px;
            }
            QMessageBox QPushButton {
                background-color: #111111;
                color: #ffffff;
                border: 1px solid #4a4a4a;
                padding: 6px 14px;
                border-radius: 6px;
                min-width: 110px;
            }
            QMessageBox QPushButton:hover {
                background-color: #1c1c1c;
                border-color: #7a7a7a;
            }
            QMessageBox QPushButton:pressed {
                background-color: #2a2a2a;
            }
            QMessageBox QPushButton:disabled {
                color: #7a7a7a;
                border-color: #2b2b2b;
            }
        """)
        box.exec()

        if box.clickedButton() == install_button and update_available:
            QDesktopServices.openUrl(QUrl(update_info.get("download_url", RELEASES_PAGE_URL)))
            self.log("Opening update download page")

    def fetch_update_info(self):
        if "DDNews-ROI/DDNews-ROI" in UPDATE_FEED_URL or "DDNews-ROI/DDNews-ROI" in RELEASES_PAGE_URL:
            raise RuntimeError("Update source is not configured yet.")

        request = urllib.request.Request(
            UPDATE_FEED_URL,
            headers={"Accept": "application/vnd.github+json", "User-Agent": "DDNews-ROI-Updater"},
        )
        with urllib.request.urlopen(request, timeout=8) as response:
            payload = json.loads(response.read().decode("utf-8"))

        latest_version = str(payload.get("tag_name", "")).lstrip("v") or APP_VERSION
        notes = payload.get("body", "") or ""
        download_url = RELEASES_PAGE_URL
        for asset in payload.get("assets", []):
            asset_url = asset.get("browser_download_url")
            if asset_url:
                download_url = asset_url
                break

        return {
            "current_version": APP_VERSION,
            "latest_version": latest_version,
            "notes": notes,
            "download_url": download_url,
            "update_available": latest_version != APP_VERSION,
        }

    def on_check_for_updates(self):
        self.update_status_label.setText("Checking...")
        QApplication.processEvents()

        try:
            update_info = self.fetch_update_info()
            self._last_update_info = update_info
            if update_info["update_available"]:
                self.update_status_label.setText(f"Update available: {update_info['latest_version']}")
                self.log(f"Update available: {update_info['latest_version']}")
            else:
                self.update_status_label.setText("Up to date")
                self.log("No update available")
            self.show_update_dialog(update_info)
        except (urllib.error.URLError, urllib.error.HTTPError, TimeoutError, json.JSONDecodeError, OSError, RuntimeError) as exc:
            self.update_status_label.setText("Check failed")
            self.show_error_dialog("Update Check Failed", f"Could not check for updates.\n\n{exc}")
            self.log(f"Update check failed: {exc}", "error")

    
    def setup_timers(self):
        """Setup update timers"""
        # Preview timer (30 fps for UI)
        self.preview_timer = QTimer()
        self.preview_timer.timeout.connect(self.update_preview)
        self.preview_timer.start(33)  # ~30 fps
        
        # Stats timer (2 fps)
        self.stats_timer = QTimer()
        self.stats_timer.timeout.connect(self.update_stats)
        self.stats_timer.start(500)  # 2 fps
        
        # Auto-refresh devices
        self.refresh_timer = QTimer()
        self.refresh_timer.timeout.connect(self.refresh_devices)
        self.refresh_timer.start(5000)  # Every 5 seconds
    
    def load_initial_settings(self):
        """Load initial settings"""
        # Get current ROI from engine
        x = ctypes.c_int()
        y = ctypes.c_int()
        w = ctypes.c_int()
        h = ctypes.c_int()
        engine.Engine_GetROI(ctypes.byref(x), ctypes.byref(y), 
                            ctypes.byref(w), ctypes.byref(h))
        
        self._set_roi_controls(QRect(x.value, y.value, w.value, h.value))
        self._sync_external_roi_overlay()
        
        # Refresh device list
        self.refresh_devices()
    
    def refresh_devices(self):
        """Refresh DeckLink device list"""
        if engine.Engine_IsOutputRunning():
            return
        buffer = ctypes.create_string_buffer(4096)
        count = engine.Engine_GetDeckLinkDevices(buffer, 10)

        current_text = self.device_combo.currentText()
        new_devices = []
        self.device_combo.clear()
        if count > 0:
            devices = [dev for dev in buffer.raw.decode('utf-8', errors='ignore').split('\x00') if dev]
            new_devices = devices[:count]
            for dev in new_devices:
                if dev:
                    self.device_combo.addItem(dev)
            if current_text:
                index = self.device_combo.findText(current_text)
                if index >= 0:
                    self.device_combo.setCurrentIndex(index)
            if self._last_device_list != new_devices:
                self.log(f"Found {count} DeckLink device(s)")
        else:
            new_devices = []
            self.device_combo.addItem("No DeckLink devices found")
            if self._last_device_list != new_devices:
                if ENGINE_IS_MOCK:
                    self.log("No DeckLink hardware detected - using mock mode", "warning")
                else:
                    self.log("No DeckLink devices detected by the native engine", "warning")

        self._last_device_list = new_devices

    def set_settings_locked(self, locked):
        for widget in self._locked_output_widgets:
            widget.setEnabled(not locked)
    
    def update_preview(self):
        """Update preview frame"""
        buffer_ptr = ctypes.c_void_p()
        size = ctypes.c_int()
        width = ctypes.c_int()
        height = ctypes.c_int()
        
        if engine.Engine_GetPreviewFrame(ctypes.byref(buffer_ptr),
                                        ctypes.byref(size),
                                        ctypes.byref(width),
                                        ctypes.byref(height)):
            self.frame_width = max(1, width.value)
            self.frame_height = max(1, height.value)
            
            # Convert to numpy array
            frame_data = np.ctypeslib.as_array(
                (ctypes.c_ubyte * size.value).from_address(buffer_ptr.value)
            )
            
            # Reshape to RGB image
            frame = frame_data.reshape((height.value, width.value, 3))
            
            # Convert to QImage
            h, w, ch = frame.shape
            bytes_per_line = ch * w
            frame_roi = self._normalize_frame_roi(self._current_frame_roi())
            cropped = frame[
                frame_roi.y():frame_roi.y() + frame_roi.height(),
                frame_roi.x():frame_roi.x() + frame_roi.width()
            ]
            if cropped.size == 0:
                cropped = frame

            cropped = np.ascontiguousarray(cropped)
            crop_h, crop_w, crop_ch = cropped.shape
            qt_image = QImage(
                cropped.data,
                crop_w,
                crop_h,
                crop_ch * crop_w,
                QImage.Format.Format_RGB888
            )
            
            pixmap = QPixmap.fromImage(qt_image)
            preview_target = self.preview_label.contentsRect().size()
            if pixmap.width() > preview_target.width() or pixmap.height() > preview_target.height():
                live_output = engine.Engine_IsOutputRunning()
                pixmap = pixmap.scaled(
                    preview_target,
                    Qt.AspectRatioMode.KeepAspectRatio,
                    Qt.TransformationMode.FastTransformation if live_output else Qt.TransformationMode.SmoothTransformation
                )
            
            self.preview_label.setPixmap(pixmap)
            self.selector_content_rect = self.selector_label.rect()
            self.roi_selector.setGeometry(self.selector_content_rect)
            self.roi_selector.raise_()
            self.roi_selector.update()
            self._sync_external_roi_overlay()

            engine.Engine_ReleasePreviewFrame()
    
    def update_stats(self):
        """Update performance stats"""
        capture_fps = ctypes.c_float()
        output_fps = ctypes.c_float()
        queue_fill = ctypes.c_int()
        
        engine.Engine_GetStats(ctypes.byref(capture_fps),
                              ctypes.byref(output_fps),
                              ctypes.byref(queue_fill))
        
        self.stats_widget.update_stats(
            capture_fps.value,
            output_fps.value,
            queue_fill.value
        )
        
        # Update status bar
        if engine.Engine_IsOutputRunning():
            self.status_label.setText(f"Output running - {output_fps.value:.1f} fps")
        elif ENGINE_IS_MOCK:
            self.status_label.setText("Mock mode - showing test pattern, not the live desktop")
        else:
            self.status_label.setText("Ready - output stopped")
    
    def on_roi_changed(self, roi):
        """Handle ROI change from selector"""
        if self._updating_roi:
            return

        self._updating_roi = True
        try:
            frame_roi = self._display_roi_to_frame(roi)

            # Update spinboxes
            self._set_roi_spinboxes(frame_roi)
            
            # Update engine
            engine.Engine_SetROI(
                frame_roi.x(),
                frame_roi.y(),
                frame_roi.width(),
                frame_roi.height(),
            )
            
            self.log(
                f"ROI changed: {frame_roi.x()},{frame_roi.y()} "
                f"{frame_roi.width()}x{frame_roi.height()}"
            )
        finally:
            self._updating_roi = False
    
    def on_roi_spinbox_changed(self):
        """Handle ROI change from spinboxes"""
        if self._updating_roi:
            return

        self._updating_roi = True
        try:
            x = self.roi_x.value()
            y = self.roi_y.value()
            w = self.roi_w.value()
            h = self.roi_h.value()
            
            # Maintain aspect ratio if locked
            if self.lock_aspect.isChecked():
                sender = self.sender()
                if sender == self.roi_w:
                    h = int(w * 9 / 16)
                elif sender == self.roi_h:
                    w = int(h * 16 / 9)
                self._set_roi_spinboxes(QRect(x, y, w, h))
            
            # Update ROI selector
            roi = QRect(x, y, w, h)
            self.roi_selector.set_roi(self._frame_roi_to_display(roi))
            
            # Update engine
            engine.Engine_SetROI(x, y, w, h)
        finally:
            self._updating_roi = False
    
    def on_aspect_lock_changed(self):
        """Handle aspect ratio lock change"""
        if self.lock_aspect.isChecked():
            # Adjust current ROI to 16:9
            w = self.roi_w.value()
            h = int(w * 9 / 16)
            self._set_roi_controls(QRect(self.roi_x.value(), self.roi_y.value(), w, h))

    def on_screen_roi_toggled(self):
        self._sync_external_roi_overlay()

    def on_external_roi_changed(self, overlay_roi):
        if self._updating_external_overlay:
            return

        screen_geo = self._overlay_screen_geometry()
        if screen_geo.width() <= 0 or screen_geo.height() <= 0:
            return

        frame_roi = QRect(
            int(round((overlay_roi.x() / max(1, screen_geo.width())) * self.frame_width)),
            int(round((overlay_roi.y() / max(1, screen_geo.height())) * self.frame_height)),
            max(1, int(round((overlay_roi.width() / max(1, screen_geo.width())) * self.frame_width))),
            max(1, int(round((overlay_roi.height() / max(1, screen_geo.height())) * self.frame_height))),
        )
        frame_roi = self._normalize_frame_roi(frame_roi)
        self._set_roi_controls(frame_roi)

    def _overlay_screen_geometry(self):
        screen = QApplication.primaryScreen()
        return screen.geometry() if screen else QRect(0, 0, self.frame_width, self.frame_height)

    def _frame_roi_to_screen(self, roi):
        screen_geo = self._overlay_screen_geometry()
        return QRect(
            int(round((roi.x() / max(1, self.frame_width)) * screen_geo.width())),
            int(round((roi.y() / max(1, self.frame_height)) * screen_geo.height())),
            max(1, int(round((roi.width() / max(1, self.frame_width)) * screen_geo.width()))),
            max(1, int(round((roi.height() / max(1, self.frame_height)) * screen_geo.height()))),
        )

    def _sync_external_roi_overlay(self):
        screen_geo = self._overlay_screen_geometry()
        self._updating_external_overlay = True
        try:
            self.external_roi_overlay.set_overlay_bounds(screen_geo)
            self.external_roi_overlay.set_roi(self._frame_roi_to_screen(self._current_frame_roi()), emit_signal=False)
            self._update_external_roi_visibility()
        finally:
            self._updating_external_overlay = False

    def _update_external_roi_visibility(self):
        if not self.show_screen_roi.isChecked():
            self.external_roi_overlay.hide()
            return

        self.external_roi_overlay.set_capture_excluded(True)
        self.external_roi_overlay.show()
        self.external_roi_overlay.raise_()

        if self.external_roi_overlay.is_capture_exclusion_active():
            self._overlay_capture_warning_shown = False
            return

        if engine.Engine_IsOutputRunning():
            self.external_roi_overlay.hide()
            if not self._overlay_capture_warning_shown:
                self.log(
                    "On-screen ROI overlay is hidden during output because Windows did not grant capture exclusion. "
                    "The ROI remains visible in the app preview.",
                    "warning",
                )
                self._overlay_capture_warning_shown = True

    def _set_roi_spinboxes(self, roi):
        blockers = [
            QSignalBlocker(self.roi_x),
            QSignalBlocker(self.roi_y),
            QSignalBlocker(self.roi_w),
            QSignalBlocker(self.roi_h),
        ]
        self.roi_x.setValue(roi.x())
        self.roi_y.setValue(roi.y())
        self.roi_w.setValue(roi.width())
        self.roi_h.setValue(roi.height())
        del blockers

    def _set_roi_controls(self, roi):
        self._updating_roi = True
        self._set_roi_spinboxes(roi)
        self.roi_selector.set_roi(self._frame_roi_to_display(roi))
        self._updating_roi = False
        engine.Engine_SetROI(roi.x(), roi.y(), roi.width(), roi.height())
        self._sync_external_roi_overlay()

    def _current_frame_roi(self):
        return QRect(
            self.roi_x.value(),
            self.roi_y.value(),
            self.roi_w.value(),
            self.roi_h.value(),
        )

    def _normalize_frame_roi(self, roi):
        x = max(0, min(roi.x(), self.frame_width - 1))
        y = max(0, min(roi.y(), self.frame_height - 1))
        w = max(1, min(roi.width(), self.frame_width - x))
        h = max(1, min(roi.height(), self.frame_height - y))
        return QRect(x, y, w, h)

    def _frame_roi_to_display(self, roi):
        selector_rect = self.selector_content_rect
        if selector_rect.width() <= 0 or selector_rect.height() <= 0:
            return QRect(roi)

        scale_x = selector_rect.width() / max(1, self.frame_width)
        scale_y = selector_rect.height() / max(1, self.frame_height)
        return QRect(
            int(round(roi.x() * scale_x)),
            int(round(roi.y() * scale_y)),
            max(1, int(round(roi.width() * scale_x))),
            max(1, int(round(roi.height() * scale_y))),
        )

    def _display_roi_to_frame(self, roi):
        selector_rect = self.selector_content_rect
        if selector_rect.width() <= 0 or selector_rect.height() <= 0:
            return QRect(roi)

        scale_x = max(1, self.frame_width) / selector_rect.width()
        scale_y = max(1, self.frame_height) / selector_rect.height()
        return QRect(
            int(round(roi.x() * scale_x)),
            int(round(roi.y() * scale_y)),
            max(1, int(round(roi.width() * scale_x))),
            max(1, int(round(roi.height() * scale_y))),
        )
    
    def on_capture_fps_changed(self, fps):
        """Handle capture FPS change"""
        engine.Engine_SetCaptureFPS(int(fps))
        self.log(f"Capture FPS set to {fps}")
    
    def on_proc_mode_changed(self, mode):
        """Handle processing mode change"""
        res = self.output_res.currentText().split('x')
        w, h = int(res[0]), int(res[1])
        engine.Engine_SetProcessingMode(PROCESSING_MODE_MAP.get(mode, 0), w, h)
        self._log_processing_selection(mode)
    
    def on_output_res_changed(self, res):
        """Handle output resolution change"""
        w, h = map(int, res.split('x'))
        engine.Engine_SetProcessingMode(PROCESSING_MODE_MAP.get(self.proc_mode.currentText(), 0), w, h)
        self.log(f"Output resolution: {res}")

    def _log_processing_selection(self, requested_mode):
        backend = engine.Engine_GetProcessingBackend()
        actual_mode = PROCESSING_BACKEND_LABEL.get(backend, "CPU")
        if requested_mode == "CPU":
            self.log("Processing mode: CPU")
            return

        if actual_mode == requested_mode:
            self.log(f"Processing mode: {requested_mode} ({requested_mode} acceleration available)")
            return

        self.log(
            f"Processing mode: {requested_mode} requested, but {requested_mode} acceleration is unavailable. "
            f"{actual_mode} path will be used.",
            "warning",
        )

    def on_output_standard_changed(self, standard):
        """Keep the output resolution aligned with the selected video standard."""
        standard_resolution = {
            "1080p24": "1920x1080",
            "1080p25": "1920x1080",
            "1080p30": "1920x1080",
            "1080i50": "1920x1080",
            "1080i60": "1920x1080",
            "1080p50": "1920x1080",
            "1080p60": "1920x1080",
            "720p50": "1280x720",
            "720p60": "1280x720",
        }
        target_res = standard_resolution.get(standard)
        if target_res and self.output_res.currentText() != target_res:
            self.output_res.setCurrentText(target_res)
        self.log(f"Output standard: {standard}")
    
    def on_start_stop(self):
        """Handle start/stop button"""
        if self.start_button.text() == "Start Output":
            # Get settings
            device_idx = self.device_combo.currentIndex()
            output_standard = self.output_fps.currentText()
            self.on_output_standard_changed(output_standard)
            display_mode = OUTPUT_STANDARD_MAP.get(output_standard, OUTPUT_STANDARD_MAP["1080p25"])
            pixel_fmt = 0 if "8-bit" in self.pixel_format.currentText() else 1
            buffer = int(self.buffer_size.currentText())
            sdi_level_a = 1 if self.sdi_level.currentText() == "Level A" else 0
            audio_text = self.audio_output.currentText()
            audio_enabled = 0 if audio_text == "Off" else 1
            audio_channels = 2
            if audio_text.startswith("8"):
                audio_channels = 8
            elif audio_text.startswith("16"):
                audio_channels = 16
            timecode_map = {
                "None": 0,
                "RP188 VITC1": 1,
                "RP188 Any": 2,
            }
            engine.Engine_SetDeckLinkOutputOptions(
                sdi_level_a,
                audio_enabled,
                audio_channels,
                timecode_map.get(self.timecode_mode.currentText(), 0),
            )
            
            # Start output
            if engine.Engine_StartOutput(device_idx, display_mode, pixel_fmt, buffer):
                self.start_button.setText("Stop Output")
                self.start_button.setStyleSheet("""
                    QPushButton {
                        background-color: #da3633;
                        color: white;
                        font-size: 14px;
                        font-weight: bold;
                        border: 1px solid #ff938a;
                        border-radius: 8px;
                    }
                    QPushButton:hover {
                        background-color: #f85149;
                        border-color: #ffb3ad;
                    }
                    QPushButton:pressed {
                        background-color: #b62324;
                        border-color: #ffd2ce;
                    }
                """)
                self.refresh_timer.stop()
                self.set_settings_locked(True)
                self._update_external_roi_visibility()
                backend = engine.Engine_GetProcessingBackend()
                self.log(f"Output backend: {PROCESSING_BACKEND_LABEL.get(backend, 'CPU')}")
                self.log("Output started")
            else:
                error = engine.Engine_GetLastError()
                if error:
                    error = error.decode('utf-8')
                else:
                    error = "Unknown error"
                self.show_error_dialog("Error", f"Failed to start output: {error}")
                self.log(f"Output start failed: {error}", "error")
        else:
            # Stop output
            engine.Engine_StopOutput()
            self.start_button.setText("Start Output")
            self.start_button.setStyleSheet("""
                QPushButton {
                    background-color: #3fb950;
                    color: white;
                    font-size: 14px;
                    font-weight: bold;
                    border: 1px solid #74d88b;
                    border-radius: 8px;
                }
                QPushButton:hover {
                    background-color: #49c761;
                    border-color: #9be9a8;
                }
                QPushButton:pressed {
                    background-color: #2f9e44;
                    border-color: #c2ffd1;
                }
            """)
            self.set_settings_locked(False)
            self.refresh_timer.start(5000)
            self._update_external_roi_visibility()
            self.log("Output stopped")
    
    def reset_roi(self):
        """Reset ROI to full screen"""
        # Get screen size from engine or use default
        roi = QRect(0, 0, 1920, 1080)
        self._set_roi_controls(roi)
        self.log("ROI reset to full screen")
    
    def log(self, message, level="info"):
        """Add message to log"""
        timestamp = time.strftime("%H:%M:%S")
        
        if level == "error":
            color = "#ff0000"
        elif level == "warning":
            color = "#ffff00"
        else:
            color = "#00ff00"
        
        formatted = f'<span style="color: {color}">[{timestamp}] {message}</span><br>'
        
        # Append to log view
        cursor = self.log_view.textCursor()
        cursor.movePosition(QTextCursor.MoveOperation.End)
        cursor.insertHtml(formatted)
        self.log_view.setTextCursor(cursor)
        self.log_view.ensureCursorVisible()
    
    def closeEvent(self, event):
        """Handle window close"""
        self.log("Shutting down...")
        self.external_roi_overlay.hide()
        
        # Stop timers
        self.preview_timer.stop()
        self.stats_timer.stop()
        self.refresh_timer.stop()
        
        # Stop output and capture
        engine.Engine_StopOutput()
        engine.Engine_StopCapture()
        
        # Shutdown engine
        engine.Engine_Shutdown()
        
        event.accept()

def main():
    app = QApplication(sys.argv)
    app.setStyle('Fusion')
    
    # Set application icon (if available)
    icon_path = os.path.join(os.path.dirname(os.path.abspath(__file__)), "app_icon.ico")
    if os.path.exists(icon_path):
        app.setWindowIcon(QIcon(icon_path))
    
    window = MainWindow()
    window.show()
    
    sys.exit(app.exec())

if __name__ == "__main__":
    main()
