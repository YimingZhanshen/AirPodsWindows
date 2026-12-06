//
// AirPodsWindows - AirPods Desktop User Experience Enhancement Program.
// Copyright (C) 2021-2022 SpriteOvO
//
// This program is free software: you can redistribute it and/or modify
// it under the terms of the GNU General Public License as published by
// the Free Software Foundation, either version 3 of the License, or
// (at your option) any later version.
//
// This program is distributed in the hope that it will be useful,
// but WITHOUT ANY WARRANTY; without even the implied warranty of
// MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
// GNU General Public License for more details.
//
// You should have received a copy of the GNU General Public License
// along with this program.  If not, see <https://www.gnu.org/licenses/>.
//

#include "TaskbarStatus.h"
#include "TaskbarGeometry.h"

#include <QWindow>
#include <QApplication>
#include <QStringList>

#include "../Core/OS/Windows.h"
#include "Theme.h"

namespace {

// Start, search, the widgets dashboard and the flyouts live in their own
// processes; their host windows can span the whole monitor even though they
// only draw a corner panel, so they must never count as a fullscreen app.
bool IsShellExperienceHost(const std::optional<std::wstring> &processName)
{
    if (!processName.has_value()) {
        return false;
    }
    static const QStringList kHosts = {
        "explorer.exe",      "StartMenuExperienceHost.exe",
        "SearchHost.exe",    "ShellExperienceHost.exe",
        "TextInputHost.exe", "Widgets.exe",
    };
    return kHosts.contains(QString::fromStdWString(processName.value()), Qt::CaseInsensitive);
}

} // namespace

//
// Windows 10
//
// +-------------------------------------------------------------------------------------------+
// |                                       Shell_TaryWnd                                       |
// |                  +---------------------------------------------------------+              |
// |                  |                      ReBarWindow32                      |              |
// |  Start and Pins  | +------------------------------------+ +--------------+ |  Tray Icons  |
// |                  | |           MSTaskSwWClass           | |  Our Window  | |              |
// |                  | +------------------------------------+ +--------------+ |              |
// |                  +---------------------------------------------------------+              |
// +-------------------------------------------------------------------------------------------+
//
// Windows 11
//
// +-------------------------------------------------------------------------------------------+
// |                                       Shell_TaryWnd                                       |
// | +--------------------------------------------------------------------------+              |
// | |                               ReBarWindow32                              |              |
// | |                  +------------------------------------+ +--------------+ |  Tray Icons  |
// | |  Start and Pins  |           MSTaskSwWClass           | |  Our Window  | |              |
// | |                  +------------------------------------+ +--------------+ |              |
// | +--------------------------------------------------------------------------+              |
// +-------------------------------------------------------------------------------------------+
//
// ----------
// * All these windows are the same height.
//

std::optional<TaskBarInfo> GetTaskBarInfo()
{
    std::optional<TaskBarInfo> result;

    do {
        HWND hShellTrayWnd = FindWindowW(L"Shell_TrayWnd", nullptr);
        if (hShellTrayWnd == nullptr) {
            LOG(Warn, "Find window 'Shell_TrayWnd' failed.");
            break;
        }

        HWND hReBarWindow32 = FindWindowExW(hShellTrayWnd, nullptr, L"ReBarWindow32", nullptr);
        if (hReBarWindow32 == nullptr) {
            LOG(Warn, "Find window 'ReBarWindow32' failed.");
            break;
        }

        HWND hMSTaskSwWClass = FindWindowExW(hReBarWindow32, nullptr, L"MSTaskSwWClass", nullptr);
        if (hMSTaskSwWClass == nullptr) {
            LOG(Warn, "Find window 'MSTaskSwWClass' failed.");
            break;
        }

        RECT rectShellTrayWnd{}, rectTrayNotifyWnd{}, rectReBarWindow32{}, rectMSTaskSwWClass{},
            rectMSTaskSwWClassForParent{};

        if (!GetWindowRect(hShellTrayWnd, &rectShellTrayWnd)) {
            LOG(Warn, "Failed to get the rect of window 'Shell_TrayWnd'.");
            break;
        }

        HWND hTrayNotifyWnd = FindWindowExW(hShellTrayWnd, nullptr, L"TrayNotifyWnd", nullptr);
        if (hTrayNotifyWnd == nullptr || !GetWindowRect(hTrayNotifyWnd, &rectTrayNotifyWnd)) {
            rectTrayNotifyWnd = RECT{};
        }

        if (!GetWindowRect(hReBarWindow32, &rectReBarWindow32)) {
            LOG(Warn, "Failed to get the rect of window 'ReBarWindow32'.");
            break;
        }

        if (!GetWindowRect(hMSTaskSwWClass, &rectMSTaskSwWClass)) {
            LOG(Warn, "Failed to get the rect of window 'MSTaskSwWClass'.");
            break;
        }

        rectMSTaskSwWClassForParent = rectMSTaskSwWClass;
        if (MapWindowPoints(
                HWND_DESKTOP, hReBarWindow32, (POINT *)&rectMSTaskSwWClassForParent, 2) == 0)
        {
            LOG(Warn, "Failed to get the rect of the parent of window 'MSTaskSwWClass'.");
            break;
        }

        using Core::OS::Windows::Window::RectToQRect;

        auto qrectShellTrayWnd = RectToQRect(rectReBarWindow32);

        result = TaskBarInfo{
            .isHorizontal = qrectShellTrayWnd.width() > qrectShellTrayWnd.height(),
            .hShellTrayWnd = hShellTrayWnd,
            .hReBarWindow32 = hReBarWindow32,
            .hMSTaskSwWClass = hMSTaskSwWClass,
            .rectShellTrayWnd = RectToQRect(rectShellTrayWnd),
            .rectTrayNotifyWnd = RectToQRect(rectTrayNotifyWnd),
            .rectReBarWindow32 = RectToQRect(rectReBarWindow32),
            .rectMSTaskSwWClass = RectToQRect(rectMSTaskSwWClass),
            .rectMSTaskSwWClassForParent = RectToQRect(rectMSTaskSwWClassForParent),
        };

    } while (false);

    return result;
}

namespace Gui {

TaskbarStatus::TaskbarStatus(QWidget *parent) : QDialog{parent}
{
    using Utils::Qt::SetPaletteColor;

    _ui.setupUi(this);

    _isWin11OrGreater = Core::OS::Windows::System::Is11OrGreater();
    LOG(Info, "Is Windows 11 or greater: '{}'", _isWin11OrGreater);

    connect(this, &TaskbarStatus::OnSettingsChangedSafely, this, &TaskbarStatus::OnSettingsChanged);

    _updateTimer.callOnTimeout([this] { OnUpdateTimer(); });

    //
    // `Qt::FramelessWindowHint` will cause a qt internal error:
    //
    // "UpdateLayeredWindowIndirect failed for ptDst=(1346, 0), size=(80x40), dirty=(80x40 0, 0)
    // (The parameter is incorrect.)"
    //
    // It is printed at
    // Match the alpha-composition behavior of Qt's Windows backing store.
    //
    // We remove the flag `Qt::FramelessWindowHint` to make it call `BitBlt` instead of
    // `UpdateLayeredWindowIndirect`, and probably thanks to the later `setParent` call (I guess),
    // the actual effect will be the same as if the flag was set.
    //
    setWindowFlags(
        windowFlags() | Qt::Tool /* | Qt::FramelessWindowHint*/ | Qt::WindowStaysOnTopHint);

    // Lives inside the shell's taskbar window; DWM attributes are not for it.
    setProperty(Theme::Manager::kSkipDwmProperty, true);

    layout()->setContentsMargins(5, 5, 5, 5);

    _icon.left->SetText("L");
    _icon.right->SetText("R");
    _battery.left->setBatterySize(25, 10);
    _battery.left->setShowText(false);
    _battery.right->setBatterySize(25, 10);
    _battery.right->setShowText(false);

    ApplyTheme();
    connect(
        &Theme::Manager::Instance(), &Theme::Manager::Changed, this, &TaskbarStatus::ApplyTheme);

    _ui.horizontalLayoutLeft->insertWidget(0, _icon.left);
    _ui.horizontalLayoutLeft->addWidget(_battery.left);
    _ui.horizontalLayoutRight->insertWidget(0, _icon.right);
    _ui.horizontalLayoutRight->addWidget(_battery.right);
}

TaskbarStatus::~TaskbarStatus()
{
    _isStateReady = false;
    UpdateVisible();
}

void TaskbarStatus::UpdateState(const Core::AirPods::State &state)
{
    _status = Status::Updating;
    _airPodsState = state;
    Repaint();
}

void TaskbarStatus::SetToolTip(const QString &text)
{
    setToolTip(text);
}

void TaskbarStatus::ApplyTheme()
{
    using Utils::Qt::SetPaletteColor;

    const auto &theme = Theme::Manager::Instance();
    const auto &colors = theme.Colors();

    // The taskbar follows `SystemUsesLightTheme`, which is independent of the apps theme.
    const bool darkTaskbar = theme.IsSystemDark();
    const QColor foreground = darkTaskbar ? QColor{"#FFFFFF"} : QColor{"#1B1B1B"};
    const QColor iconForeground = darkTaskbar ? QColor{"#1B1B1B"} : QColor{"#FFFFFF"};
    const QColor batteryBorder = darkTaskbar ? QColor{"#C8C8C8"} : QColor{"#5A5A5A"};

    SetPaletteColor(_ui.labelLeft, QPalette::WindowText, foreground);
    SetPaletteColor(_ui.labelRight, QPalette::WindowText, foreground);

    for (auto *icon : {_icon.left, _icon.right}) {
        icon->SetBgColor(foreground);
        icon->SetFgColor(iconForeground);
        icon->update();
    }

    for (auto *battery : {_battery.left, _battery.right}) {
        battery->setChargingIconColor(foreground);
        battery->setBorderColor(batteryBorder);
        battery->setNormalColor(colors.batteryNormal);
        battery->setAlarmColor(colors.batteryAlarm);
        battery->setBorderRadius(3);
        battery->setBackgroundRadius(2);
    }

    update();
}

void TaskbarStatus::UpdateVisible()
{
    if (_behavior != TaskbarStatusBehavior::Disable && _isStateReady) {
        if (!_isActuallyEnabled) {
            if (Enable()) {
                _isActuallyEnabled = true;
            }
        }
    }
    else {
        if (_isActuallyEnabled) {
            if (Disable()) {
                _isActuallyEnabled = false;
            }
        }
    }
}

bool TaskbarStatus::Enable()
{
    const auto optInfo = GetTaskBarInfo();
    if (!optInfo.has_value()) {
        LOG(Error, "Try to enable, but failed to `GetTaskBarInfo()`");
        return false;
    }
    const auto &info = optInfo.value();

    // Windows 11 renders the visible taskbar on a composition surface layered
    // above every ReBarWindow32 child, so the classic reparented window is
    // occluded there (visible, painted, never seen). Detect that taskbar and
    // pin a top-level window above the tray instead.
    _topmostOverlay = _isWin11OrGreater &&
                      FindWindowExW(
                          info.hShellTrayWnd, nullptr,
                          L"Windows.UI.Composition.DesktopWindowContentBridge", nullptr) != nullptr;
    if (_topmostOverlay) {
        const auto dpi = static_cast<int>(GetDpiForWindow(info.hShellTrayWnd));
        // A top-level overlay needs the frameless shape the child window got
        // from its parent; transparency without the flag leaves a native frame.
        setWindowFlags(
            windowFlags() | Qt::FramelessWindowHint | Qt::WindowDoesNotAcceptFocus |
            Qt::NoDropShadowWindowHint);
        setAttribute(Qt::WA_TranslucentBackground);
        setAttribute(Qt::WA_ShowWithoutActivating);
        if (info.isHorizontal) {
            setFixedSize(
                kFixedWidth, TaskbarGeometry::NativeToLogical(info.rectShellTrayWnd.height(), dpi));
        }
        else {
            setFixedSize(
                TaskbarGeometry::NativeToLogical(info.rectShellTrayWnd.width(), dpi), kFixedHeight);
        }
        _isFirstTimeout = true;
        _updateTimer.start(kInitialUpdateInterval);
        show();
        UpdatePos(info, true);
        AttachOverlayOwner(info.hShellTrayWnd);
        return true;
    }

    winId(); // makes `windowHandle()` have a value
    windowHandle()->setParent(QWindow::fromWinId(reinterpret_cast<WId>(info.hReBarWindow32)));
    setAttribute(Qt::WA_TranslucentBackground);
    UpdatePos(info, true);
    _isFirstTimeout = true;
    _updateTimer.start(kInitialUpdateInterval);
    show();
    return true;
}

bool TaskbarStatus::Disable()
{
    if (_topmostOverlay) {
        hide();
        _updateTimer.stop();
        return true;
    }

    const auto optInfo = GetTaskBarInfo();
    if (!optInfo.has_value()) {
        LOG(Error, "Try to disable, but failed to `GetTaskBarInfo()`");
        return false;
    }
    const auto &info = optInfo.value();

    hide();
    _updateTimer.stop();
    UpdatePos(info, false);
    return true;
}

void TaskbarStatus::AttachOverlayOwner(HWND hShellTrayWnd)
{
    // While Start or Search is open the shell lifts its own windows into a
    // band above normal topmost windows; an owned window is lifted together
    // with its owner, which keeps the battery visible over the taskbar.
    SetWindowLongPtrW(
        reinterpret_cast<HWND>(winId()), GWLP_HWNDPARENT,
        reinterpret_cast<LONG_PTR>(hShellTrayWnd));
}

void TaskbarStatus::RecreateOverlayWindow(const TaskBarInfo &info)
{
    hide();
    // Changing the window type is the reliable way to force Qt to drop its
    // native window; the following winId() creates a fresh one, which accepts
    // the owner assignment again.
    const auto flags = windowFlags();
    setWindowFlags((flags & ~Qt::WindowType_Mask) | Qt::Window);
    setWindowFlags(flags);
    winId();
    AttachOverlayOwner(info.hShellTrayWnd);
    UpdatePos(info, true);
    show();
    AttachOverlayOwner(info.hShellTrayWnd);
}

void TaskbarStatus::UpdatePos(const TaskBarInfo &info, bool enable)
{
    LOG(Trace, "The taskbar is '{}'", info.isHorizontal ? "horizontal" : "vertical");

    if (_topmostOverlay) {
        if (!enable) {
            return;
        }
        const auto dpi = static_cast<int>(GetDpiForWindow(info.hShellTrayWnd));
        const int margin = TaskbarGeometry::LogicalToNative(8, dpi);
        const QRect &taskbarRect = info.rectShellTrayWnd;
        int x{};
        int y{};
        int widthNative{};
        int heightNative{};
        if (info.isHorizontal) {
            widthNative = TaskbarGeometry::LogicalToNative(kFixedWidth, dpi);
            heightNative = taskbarRect.height();
            const int anchor = info.rectTrayNotifyWnd.isValid()
                                   ? info.rectTrayNotifyWnd.left()
                                   : taskbarRect.left() + taskbarRect.width();
            x = std::max(taskbarRect.left(), anchor - widthNative - margin);
            y = taskbarRect.top();
        }
        else {
            widthNative = taskbarRect.width();
            heightNative = TaskbarGeometry::LogicalToNative(kFixedHeight, dpi);
            const int anchor = info.rectTrayNotifyWnd.isValid()
                                   ? info.rectTrayNotifyWnd.top()
                                   : taskbarRect.top() + taskbarRect.height();
            x = taskbarRect.left();
            y = std::max(taskbarRect.top(), anchor - heightNative - margin);
        }
        SetWindowPos(
            reinterpret_cast<HWND>(winId()), HWND_TOPMOST, x, y, widthNative, heightNative,
            SWP_NOACTIVATE);
        _cachedLength = info.isHorizontal ? taskbarRect.width() : taskbarRect.height();
        return;
    }

    const auto &rectMSTaskSwWClassForParent = info.rectMSTaskSwWClassForParent;
    const auto &rectReBarWindow32 = info.rectReBarWindow32;
    const auto dpi = static_cast<int>(GetDpiForWindow(info.hReBarWindow32));
    const auto layout = TaskbarGeometry::CalculateLayout(
        rectReBarWindow32.size(), rectMSTaskSwWClassForParent, dpi, info.isHorizontal,
        QSize{kFixedWidth, kFixedHeight});

    if (enable) {
        if (!_isWin11OrGreater) {
            const auto &taskButtons = layout.taskButtonsNative;
            MoveWindow(
                info.hMSTaskSwWClass, taskButtons.left(), taskButtons.top(), taskButtons.width(),
                taskButtons.height(), true);
        }

        move(layout.statusLogical.topLeft());
        setFixedSize(layout.statusLogical.size());
        _cachedLength = info.isHorizontal ? rectReBarWindow32.width() : rectReBarWindow32.height();
    }
    else {
        if (!_isWin11OrGreater) {
            const auto restored = TaskbarGeometry::RestoreTaskButtons(
                rectReBarWindow32.size(), rectMSTaskSwWClassForParent, info.isHorizontal);
            MoveWindow(
                info.hMSTaskSwWClass, restored.left(), restored.top(), restored.width(),
                restored.height(), true);
        }
    }
}

void TaskbarStatus::Unavailable()
{
    _status = Status::Unavailable;
    _airPodsState.reset();
    Repaint();
}

void TaskbarStatus::Disconnect()
{
    _status = Status::Disconnected;
    _airPodsState.reset();
    Repaint();
}

void TaskbarStatus::Unbind()
{
    _status = Status::Unbind;
    _airPodsState.reset();
    Repaint();
}

void TaskbarStatus::Repaint()
{
    switch (_status) {
    case Status::Unavailable:
    case Status::Disconnected:
    case Status::Unbind: {
        _isStateReady = false;
        break;
    }
    case Status::Updating: {
        if (!_airPodsState.has_value()) {
            _isStateReady = false;
            break;
        }
        const auto &state = _airPodsState.value();

        if (state.pods.left.battery.Available()) {
            const auto batteryValue = state.pods.left.battery.Value();

            _ui.labelLeft->setText(QString{"%1%"}.arg(batteryValue));
            _battery.left->setValue(batteryValue);
            _battery.left->setCharging(state.pods.left.isCharging);

            _icon.left->show();
            if (_behavior == TaskbarStatusBehavior::Text) {
                _ui.labelLeft->show();
                _battery.left->hide();
            }
            else {
                _ui.labelLeft->hide();
                _battery.left->show();
            }
        }
        else {
            _icon.left->hide();
            _ui.labelLeft->hide();
            _battery.left->hide();
        }

        if (state.pods.right.battery.Available() && !Core::AirPods::HasSingleBattery(state.model)) {
            const auto batteryValue = state.pods.right.battery.Value();

            _ui.labelRight->setText(QString{"%1%"}.arg(batteryValue));
            _battery.right->setValue(batteryValue);
            _battery.right->setCharging(state.pods.right.isCharging);

            _icon.right->show();
            if (_behavior == TaskbarStatusBehavior::Text) {
                _ui.labelRight->show();
                _battery.right->hide();
            }
            else {
                _ui.labelRight->hide();
                _battery.right->show();
            }
        }
        else {
            _icon.right->hide();
            _ui.labelRight->hide();
            _battery.right->hide();
        }

        _isStateReady = true;
        break;
    }
    default:
        APD_ASSERT(false);
    }

    UpdateVisible();
}

void TaskbarStatus::OnUpdateTimer()
{
    const auto optInfo = GetTaskBarInfo();
    if (!optInfo.has_value()) {
        LOG(Trace, "Try to update, but failed to `GetTaskBarInfo()`");
        if (_topmostOverlay && _isActuallyEnabled) {
            // The shell is gone (restart/explorer restart): do not leave a
            // stray window floating over the desktop.
            ShowWindow(reinterpret_cast<HWND>(winId()), SW_HIDE);
        }
        return;
    }
    const auto &info = optInfo.value();

    const auto currentLength =
        _topmostOverlay
            ? (info.isHorizontal ? info.rectShellTrayWnd.width() : info.rectShellTrayWnd.height())
            : (info.isHorizontal ? info.rectReBarWindow32.width()
                                 : info.rectReBarWindow32.height());
    bool taskbarResized = _cachedLength != currentLength;
    bool needToUpdate = taskbarResized || _isFirstTimeout;

    // We update the position again at the second time after the window is displayed, because the
    // first update may cause some shifting, I guess it's `setParent` causing some weird Qt bugs.
    if (_isFirstTimeout) {
        _isFirstTimeout = false;
        _updateTimer.setInterval(kIdleUpdateInterval);
    }

    if (taskbarResized) {
        LOG(Info, "Taskbar resized, status window need to update position");
    }

    if (needToUpdate) {
        UpdatePos(info, true);
    }
    if (_topmostOverlay) {
        // The overlay rides the shell's z-order band only while it stays owned
        // by the taskbar. Qt and the shell can drop that ownership, and an
        // aged layered window then refuses the owner assignment
        // (ERROR_INVALID_PARAMETER), so a window recreate is the way back.
        const auto hwnd = reinterpret_cast<HWND>(winId());
        if (GetWindow(hwnd, GW_OWNER) != info.hShellTrayWnd) {
            AttachOverlayOwner(info.hShellTrayWnd);
            if (GetWindow(hwnd, GW_OWNER) != info.hShellTrayWnd) {
                if (_recreateBackoffTicks > 0) {
                    --_recreateBackoffTicks;
                }
                else if (++_ownerAttachMisses >= 2) {
                    _ownerAttachMisses = 0;
                    _recreateBackoffTicks = 8;
                    LOG(Info, "Taskbar overlay lost its taskbar owner; recreating the window");
                    RecreateOverlayWindow(info);
                }
            }
            else {
                _ownerAttachMisses = 0;
            }
        }
        else {
            _ownerAttachMisses = 0;
        }
        UpdateOverlayVisibility(info);
    }
}

void TaskbarStatus::UpdateOverlayVisibility(const TaskBarInfo &info)
{
    if (!_isActuallyEnabled) {
        return;
    }

    bool showOverlay = true;
    const char *hideReason = "";
    QRect monitorRect;
    MONITORINFO monitorInfo{};
    monitorInfo.cbSize = sizeof(monitorInfo);
    const HMONITOR monitor = MonitorFromWindow(info.hShellTrayWnd, MONITOR_DEFAULTTONEAREST);
    if (GetMonitorInfoW(monitor, &monitorInfo)) {
        monitorRect = QRect{
            QPoint{monitorInfo.rcMonitor.left, monitorInfo.rcMonitor.top},
            QPoint{monitorInfo.rcMonitor.right - 1, monitorInfo.rcMonitor.bottom - 1}};
        // An auto-hide taskbar slides almost entirely off screen.
        const QRect visiblePart = monitorRect.intersected(info.rectShellTrayWnd);
        if (visiblePart.isEmpty() || visiblePart.height() <= 2) {
            showOverlay = false;
            hideReason = "the taskbar is not on screen";
        }
    }

    if (showOverlay && !monitorRect.isNull()) {
        const HWND foreground = GetForegroundWindow();
        if (foreground != nullptr) {
            DWORD foregroundPid{};
            GetWindowThreadProcessId(foreground, &foregroundPid);
            // Shell windows (taskbar, Start, tray flyouts) live in explorer and
            // some of them carry huge hit-test rects; the battery must stay put
            // while the user operates the taskbar.
            DWORD shellPid{};
            if (const HWND shellWindow = GetShellWindow(); shellWindow != nullptr) {
                GetWindowThreadProcessId(shellWindow, &shellPid);
            }
            if (foregroundPid != 0 && foregroundPid != GetCurrentProcessId() &&
                foregroundPid != shellPid &&
                !IsShellExperienceHost(Core::OS::Windows::Process::GetNameById(foregroundPid)))
            {
                RECT foregroundRect{};
                if (GetWindowRect(foreground, &foregroundRect)) {
                    const QRect windowRect{
                        QPoint{foregroundRect.left, foregroundRect.top},
                        QPoint{foregroundRect.right - 1, foregroundRect.bottom - 1}};
                    // A fullscreen app covers the whole monitor; the battery
                    // must never float above it.
                    if (windowRect.contains(monitorRect)) {
                        showOverlay = false;
                        hideReason = "a fullscreen window is in the foreground";
                    }
                }
            }
        }
    }

    if (showOverlay != _overlayShown) {
        _overlayShown = showOverlay;
        if (showOverlay) {
            LOG(Info, "Taskbar overlay shown");
        }
        else {
            LOG(Info, "Taskbar overlay hidden: {}", hideReason);
        }
    }

    const HWND hwnd = reinterpret_cast<HWND>(winId());
    if (showOverlay) {
        SetWindowPos(
            hwnd, HWND_TOPMOST, 0, 0, 0, 0,
            SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_SHOWWINDOW);
    }
    else {
        ShowWindow(hwnd, SW_HIDE);
    }
}

void TaskbarStatus::OnSettingsChanged(TaskbarStatusBehavior value)
{
    _behavior = value;
    Repaint();
}

void TaskbarStatus::paintEvent(QPaintEvent *event)
{
    QPainter painter{this};

#if defined APD_DEBUG
    if (_drawDebugBorder) {
        painter.setPen(QPen{Qt::red, 1.5f});
        painter.drawRect(rect());
    }
#endif

    //
    // Make transparent areas accept mouse events (only if we have not `setParent`)
    //
    // painter.setPen(Qt::NoPen);
    // painter.setBrush(Qt::black);
    // painter.setOpacity(0.5);
    // painter.drawRect(rect());

    QDialog::paintEvent(event);
}

void TaskbarStatus::mouseReleaseEvent(QMouseEvent *event)
{
    const auto button = event->button();

    if (button == Qt::LeftButton) {
#if defined APD_DEBUG
        _drawDebugBorder = !_drawDebugBorder;
        LOG(Debug, "_drawDebugBorder: {}", _drawDebugBorder);
        repaint();
#endif
        emit ShowMainWindowRequested();
    }
    else if (button == Qt::RightButton) {
        emit ShowTrayMenuRequested(event->globalPosition().toPoint());
    }

    QDialog::mouseReleaseEvent(event);
}

} // namespace Gui
