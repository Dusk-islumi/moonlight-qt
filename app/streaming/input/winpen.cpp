// Native pen passthrough for Windows (Wacom / Windows Ink tablets and pen displays).
//
// SDL2 only exposes pens as touch events without tilt, eraser, barrel button or
// hover, and it drops indirect digitizers (screenless tablets) entirely. Here we
// subclass the stream window and read WM_POINTER pen messages directly, then
// forward them with LiSendPenEvent() so Sunshine/Apollo can recreate a virtual
// pen tablet on the host with pressure, tilt, eraser, barrel button and hover.

#include "input.h"

#ifdef Q_OS_WIN32

#include <Limelight.h>
#include "SDL_compat.h"
#include <SDL_syswm.h>
#include "streaming/streamutils.h"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <commctrl.h>

#include <algorithm>
#include <cmath>
#include <vector>

static constexpr UINT_PTR k_PenSubclassId = 0x4D4C5045; // 'MLPE'
static constexpr double k_Pi = 3.14159265358979323846;

static LRESULT CALLBACK penSubclassProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam,
                                        UINT_PTR subclassId, DWORD_PTR refData)
{
    auto handler = reinterpret_cast<SdlInputHandler*>(refData);

    switch (msg) {
    case WM_POINTERENTER:
    case WM_POINTERLEAVE:
    case WM_POINTERDOWN:
    case WM_POINTERUP:
    case WM_POINTERUPDATE:
    case WM_POINTERCAPTURECHANGED:
        if (handler->handleWin32PenMessage(msg, wParam, lParam)) {
            // Consumed: skipping DefWindowProc/DefSubclassProc also stops Windows
            // from promoting the pen to mouse/touch input, so the host doesn't
            // receive a duplicate mouse click for every stroke.
            return 0;
        }
        break;

    case WM_NCDESTROY:
        handler->handleWin32PenMessage(msg, wParam, lParam);
        RemoveWindowSubclass(hwnd, penSubclassProc, subclassId);
        break;
    }

    return DefSubclassProc(hwnd, msg, wParam, lParam);
}

void SdlInputHandler::installWin32PenHook()
{
    if (m_Window == nullptr) {
        return;
    }

    SDL_SysWMinfo info;
    SDL_VERSION(&info.version);
    if (!SDL_GetWindowWMInfo(m_Window, &info) || info.subsystem != SDL_SYSWM_WINDOWS) {
        return;
    }

    HWND hwnd = info.info.win.window;
    if (SetWindowSubclass(hwnd, penSubclassProc, k_PenSubclassId, reinterpret_cast<DWORD_PTR>(this))) {
        m_PenHwnd = hwnd;
        m_PenInContact = m_PenHovering = false;
        m_ActiveWmTouches.clear();
        m_IgnoredWmTouches.clear();
        SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION,
                    "Native Win32 WM_POINTER hook enabled (pen=on, native_touch_wmpointer=%s, absoluteTouchMode=%s)",
                    m_NativeTouchWmPointer ? "enabled" : "disabled",
                    m_AbsoluteTouchMode ? "true" : "false");
    }
    else {
        SDL_LogWarn(SDL_LOG_CATEGORY_APPLICATION,
                    "SetWindowSubclass() failed for pen passthrough: %lu",
                    GetLastError());
    }
}

void SdlInputHandler::removeWin32PenHook()
{
    if (m_PenHwnd != nullptr) {
        RemoveWindowSubclass(static_cast<HWND>(m_PenHwnd), penSubclassProc, k_PenSubclassId);
        m_PenHwnd = nullptr;
    }
    m_PenInContact = m_PenHovering = false;
    m_ActiveWmTouches.clear();
    m_IgnoredWmTouches.clear();
}

static bool computeVideoDestinationRect(HWND hwnd, int streamWidth, int streamHeight, SDL_Rect& dst)
{
    RECT clientRect;
    if (!GetClientRect(hwnd, &clientRect)) {
        return false;
    }

    SDL_Rect src;
    src.x = src.y = 0;
    src.w = streamWidth;
    src.h = streamHeight;
    dst.x = dst.y = 0;
    dst.w = clientRect.right - clientRect.left;
    dst.h = clientRect.bottom - clientRect.top;
    StreamUtils::scaleSourceToDestinationSurface(&src, &dst);
    return dst.w > 0 && dst.h > 0;
}

bool SdlInputHandler::handleWin32PenMessage(unsigned int msg, uintptr_t wParam, intptr_t)
{
    if (msg == WM_NCDESTROY) {
        m_PenHwnd = nullptr;
        m_PenInContact = m_PenHovering = false;
        m_ActiveWmTouches.clear();
        m_IgnoredWmTouches.clear();
        return false;
    }

    HWND hwnd = static_cast<HWND>(m_PenHwnd);
    if (hwnd == nullptr) {
        return false;
    }

    UINT32 pointerId = GET_POINTERID_WPARAM(wParam);
    POINTER_INPUT_TYPE pointerType;
    if (!GetPointerType(pointerId, &pointerType)) {
        return false;
    }

    if (pointerType == PT_TOUCH) {
        return handleWin32TouchMessage(msg, wParam, pointerId);
    }

    if (pointerType != PT_PEN) {
        return false;
    }

    bool penActive = m_PenInContact || m_PenHovering;

    if (msg == WM_POINTERCAPTURECHANGED) {
        if (penActive) {
            LiSendPenEvent(LI_TOUCH_EVENT_CANCEL, LI_TOOL_TYPE_PEN, 0, 0.0f, 0.0f, 0.0f,
                           0.0f, 0.0f, LI_ROT_UNKNOWN, LI_TILT_UNKNOWN);
        }
        m_PenInContact = m_PenHovering = false;
        return false;
    }

    if (!penActive) {
        // Only take over the pen while streaming to a host that understands pen
        // events and while input is captured. Otherwise let Windows turn it into
        // a mouse click as usual (that click is what activates input capture).
        if (!(LiGetHostFeatureFlags() & LI_FF_PEN_TOUCH_EVENTS) || !isCaptureActive()) {
            return false;
        }
    }

    // Let a pen-up we never saw the matching pen-down for fall through to
    // SDL, so it doesn't end up with a stuck mouse button.
    if (msg == WM_POINTERUP && !m_PenInContact) {
        return false;
    }

    if (msg == WM_POINTERLEAVE) {
        if (m_PenHovering && !m_PenInContact) {
            LiSendPenEvent(LI_TOUCH_EVENT_HOVER_LEAVE, LI_TOOL_TYPE_PEN, 0, 0.0f, 0.0f, 0.0f,
                           0.0f, 0.0f, LI_ROT_UNKNOWN, LI_TILT_UNKNOWN);
            m_PenHovering = false;
        }
        return true;
    }

    POINTER_PEN_INFO latest;
    if (!GetPointerPenInfo(pointerId, &latest)) {
        return penActive;
    }

    // Replay coalesced samples so fast strokes keep their full report rate.
    // History is returned newest-first.
    std::vector<POINTER_PEN_INFO> frames;
    UINT32 historyCount = latest.pointerInfo.historyCount;
    if (msg == WM_POINTERUPDATE && historyCount > 1) {
        frames.resize(historyCount);
        if (GetPointerPenInfoHistory(pointerId, &historyCount, frames.data())) {
            frames.resize(historyCount);
            std::reverse(frames.begin(), frames.end());
        }
        else {
            frames.assign(1, latest);
        }
    }
    else {
        frames.assign(1, latest);
    }

    SDL_Rect dst;
    if (!computeVideoDestinationRect(hwnd, m_StreamWidth, m_StreamHeight, dst)) {
        return true;
    }

    bool sentEvent = false;
    for (const POINTER_PEN_INFO& frame : frames) {
        const POINTER_FLAGS flags = frame.pointerInfo.pointerFlags;
        const bool inContact = (flags & POINTER_FLAG_INCONTACT) != 0;
        const bool inRange = (flags & POINTER_FLAG_INRANGE) != 0;

        // Window-relative -> video-relative, clamped to the video region
        POINT pt = frame.pointerInfo.ptPixelLocation;
        ScreenToClient(hwnd, &pt);
        float x = std::clamp((pt.x - dst.x) / (float)dst.w, 0.0f, 1.0f);
        float y = std::clamp((pt.y - dst.y) / (float)dst.h, 0.0f, 1.0f);

        uint8_t toolType = (frame.penFlags & (PEN_FLAG_INVERTED | PEN_FLAG_ERASER)) ?
                               LI_TOOL_TYPE_ERASER : LI_TOOL_TYPE_PEN;
        uint8_t buttons = (frame.penFlags & PEN_FLAG_BARREL) ? LI_PEN_BUTTON_PRIMARY : 0;

        // Windows reports pressure as 0..1024 (quantized from higher-res pens such as 4096-level)
        float pressure = 0.0f;
        if (frame.penMask & PEN_MASK_PRESSURE) {
            pressure = std::clamp(frame.pressure / 1024.0f, 0.0f, 1.0f);
        }

        // Convert Windows tilt X/Y into Moonlight's polar form: tilt is the angle
        // from vertical (0..90) and rotation is the azimuth (0..360). This is the
        // exact inverse of Sunshine's conversion back to tilt X/Y.
        uint16_t rotation = LI_ROT_UNKNOWN;
        uint8_t tilt = LI_TILT_UNKNOWN;
        if (frame.penMask & (PEN_MASK_TILT_X | PEN_MASK_TILT_Y)) {
            int rawTiltX = (frame.penMask & PEN_MASK_TILT_X) ? frame.tiltX : 0;
            int rawTiltY = (frame.penMask & PEN_MASK_TILT_Y) ? frame.tiltY : 0;
            double tiltX = std::clamp<int>(rawTiltX, -89, 89) * k_Pi / 180.0;
            double tiltY = std::clamp<int>(rawTiltY, -89, 89) * k_Pi / 180.0;
            double tanX = std::tan(tiltX);
            double tanY = std::tan(tiltY);

            double tiltDeg = std::atan(std::sqrt(tanX * tanX + tanY * tanY)) * 180.0 / k_Pi;
            double rotDeg = 0.0;
            if (tanX != 0.0 || tanY != 0.0) {
                rotDeg = std::atan2(-tanX, tanY) * 180.0 / k_Pi;
                if (rotDeg < 0.0) {
                    rotDeg += 360.0;
                }
            }

            tilt = (uint8_t)std::clamp<long>(std::lround(tiltDeg), 0, 90);
            rotation = (uint16_t)(std::lround(rotDeg) % 360);
        }

        uint8_t eventType;
        if (inContact) {
            eventType = m_PenInContact ? LI_TOUCH_EVENT_MOVE : LI_TOUCH_EVENT_DOWN;
            m_PenInContact = true;
            m_PenHovering = false;
        }
        else if (m_PenInContact) {
            eventType = LI_TOUCH_EVENT_UP;
            pressure = 0.0f;
            m_PenInContact = false;
            m_PenHovering = inRange;
        }
        else if (inRange) {
            // Hover distance isn't reported by Windows; 0.0 means unknown
            eventType = LI_TOUCH_EVENT_HOVER;
            pressure = 0.0f;
            m_PenHovering = true;
        }
        else if (m_PenHovering) {
            eventType = LI_TOUCH_EVENT_HOVER_LEAVE;
            pressure = 0.0f;
            m_PenHovering = false;
        }
        else {
            continue;
        }

        if (LiSendPenEvent(eventType, toolType, buttons, x, y, pressure,
                           0.0f, 0.0f, rotation, tilt) == 0) {
            sentEvent = true;
        }
    }

    if (sentEvent) {
        if (!m_LoggedWinPenActive) {
            SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION,
                        "Win32 WM_POINTER pen active (first pen event sent, pointerId=%u)",
                        pointerId);
            m_LoggedWinPenActive = true;
        }

        if (!m_DisabledTouchFeedback) {
            // Suppress Windows Ink tap/press-and-hold visuals over the stream
            disableTouchFeedback();
            m_DisabledTouchFeedback = true;
        }
    }

    return true;
}

bool SdlInputHandler::handleWin32TouchMessage(unsigned int msg, uintptr_t, uint32_t pointerId)
{
    // Opt-in only and strictly limited to absolute touch mode.
    // Never intercept relative touch (virtual trackpad) mode.
    if (!m_NativeTouchWmPointer || !m_AbsoluteTouchMode) {
        return false;
    }

    HWND hwnd = static_cast<HWND>(m_PenHwnd);
    if (hwnd == nullptr) {
        return false;
    }

    if (msg == WM_POINTERCAPTURECHANGED) {
        if (m_ActiveWmTouches.remove(pointerId)) {
            LiSendTouchEvent(LI_TOUCH_EVENT_CANCEL, pointerId, 0.0f, 0.0f, 0.0f,
                             0.0f, 0.0f, LI_ROT_UNKNOWN);
        }
        m_IgnoredWmTouches.remove(pointerId);
        return false;
    }

    // Consume follow-up messages for palm/non-confident contacts we already rejected
    // so Windows does not turn them into mouse clicks or cursor jumps.
    if (m_IgnoredWmTouches.contains(pointerId)) {
        if (msg == WM_POINTERUP || msg == WM_POINTERLEAVE) {
            m_IgnoredWmTouches.remove(pointerId);
        }
        return true;
    }

    bool isTracked = m_ActiveWmTouches.contains(pointerId);
    bool canTakeOver = (LiGetHostFeatureFlags() & LI_FF_PEN_TOUCH_EVENTS) != 0 && isCaptureActive();

    if (!isTracked) {
        if (!canTakeOver) {
            return false;
        }

        // Let a touch-up we never saw the matching touch-down for fall through to
        // SDL, so it doesn't end up with a stuck mouse button.
        if (msg == WM_POINTERUP) {
            return false;
        }
    }

    if (msg == WM_POINTERLEAVE) {
        if (m_ActiveWmTouches.remove(pointerId)) {
            LiSendTouchEvent(LI_TOUCH_EVENT_CANCEL, pointerId, 0.0f, 0.0f, 0.0f,
                             0.0f, 0.0f, LI_ROT_UNKNOWN);
        }
        return isTracked || canTakeOver;
    }

    POINTER_TOUCH_INFO latest;
    if (!GetPointerTouchInfo(pointerId, &latest)) {
        return isTracked;
    }

    // Replay coalesced samples oldest-first (history is returned newest-first).
    std::vector<POINTER_TOUCH_INFO> frames;
    UINT32 historyCount = latest.pointerInfo.historyCount;
    if (msg == WM_POINTERUPDATE && historyCount > 1) {
        frames.resize(historyCount);
        if (GetPointerTouchInfoHistory(pointerId, &historyCount, frames.data())) {
            frames.resize(historyCount);
            std::reverse(frames.begin(), frames.end());
        }
        else {
            frames.assign(1, latest);
        }
    }
    else {
        frames.assign(1, latest);
    }

    SDL_Rect dst;
    if (!computeVideoDestinationRect(hwnd, m_StreamWidth, m_StreamHeight, dst)) {
        return true;
    }

    bool sentEvent = false;
    for (const POINTER_TOUCH_INFO& frame : frames) {
        const POINTER_FLAGS flags = frame.pointerInfo.pointerFlags;
        const bool inContact = (flags & POINTER_FLAG_INCONTACT) != 0;
        const bool canceled = (flags & POINTER_FLAG_CANCELED) != 0;
        const bool confident = (flags & POINTER_FLAG_CONFIDENCE) != 0;

        // Palm rejection & OS cancellation: cancel tracked contact or swallow untracked
        // non-confident contact so palm touches never jump the cursor or click.
        if (canceled || !confident) {
            if (m_ActiveWmTouches.remove(pointerId)) {
                LiSendTouchEvent(LI_TOUCH_EVENT_CANCEL, pointerId, 0.0f, 0.0f, 0.0f,
                                 0.0f, 0.0f, LI_ROT_UNKNOWN);
                SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION,
                            "[TouchDiag/WM_POINTER] event=CANCEL pointerId=%u active=%d (canceled=%d confident=%d)",
                            pointerId, (int)m_ActiveWmTouches.count(), canceled ? 1 : 0, confident ? 1 : 0);
            }
            if (inContact && !canceled) {
                m_IgnoredWmTouches.insert(pointerId);
            }
            break;
        }

        POINT pt = frame.pointerInfo.ptPixelLocation;
        ScreenToClient(hwnd, &pt);
        float x = std::clamp((pt.x - dst.x) / (float)dst.w, 0.0f, 1.0f);
        float y = std::clamp((pt.y - dst.y) / (float)dst.h, 0.0f, 1.0f);

        float pressure = 0.0f;
        if (frame.touchMask & TOUCH_MASK_PRESSURE) {
            pressure = std::clamp(frame.pressure / 1024.0f, 0.0f, 1.0f);
        }

        float contactAreaMajor = 0.0f;
        float contactAreaMinor = 0.0f;
        if (frame.touchMask & TOUCH_MASK_CONTACTAREA) {
            float w = std::clamp((frame.rcContact.right - frame.rcContact.left) / (float)dst.w, 0.0f, 1.0f);
            float h = std::clamp((frame.rcContact.bottom - frame.rcContact.top) / (float)dst.h, 0.0f, 1.0f);
            contactAreaMajor = (std::max)(w, h);
            contactAreaMinor = (std::min)(w, h);
        }

        uint16_t rotation = (frame.touchMask & TOUCH_MASK_ORIENTATION) ?
                                (uint16_t)(frame.orientation % 360) : LI_ROT_UNKNOWN;

        uint8_t eventType;
        if (inContact) {
            bool wasTracked = m_ActiveWmTouches.contains(pointerId);
            eventType = wasTracked ? LI_TOUCH_EVENT_MOVE : LI_TOUCH_EVENT_DOWN;
            if (!wasTracked) {
                m_ActiveWmTouches.insert(pointerId);
                SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION,
                            "[TouchDiag/WM_POINTER] event=DOWN pointerId=%u active=%d norm=(%.3f,%.3f)",
                            pointerId, (int)m_ActiveWmTouches.count(), x, y);
            }
        }
        else if (m_ActiveWmTouches.contains(pointerId)) {
            eventType = LI_TOUCH_EVENT_UP;
            pressure = 0.0f;
            m_ActiveWmTouches.remove(pointerId);
            SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION,
                        "[TouchDiag/WM_POINTER] event=UP pointerId=%u active=%d norm=(%.3f,%.3f)",
                        pointerId, (int)m_ActiveWmTouches.count(), x, y);
        }
        else {
            continue;
        }

        if (LiSendTouchEvent(eventType, pointerId, x, y, pressure,
                             contactAreaMajor, contactAreaMinor, rotation) == 0) {
            sentEvent = true;
        }
    }

    if (sentEvent && !m_DisabledTouchFeedback) {
        disableTouchFeedback();
        m_DisabledTouchFeedback = true;
    }

    return true;
}

#endif // Q_OS_WIN32
