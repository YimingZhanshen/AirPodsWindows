#include <algorithm>
#include <atomic>
#include <optional>
#include <vector>

#include <QAbstractItemView>
#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QCursor>
#include <QDialogButtonBox>
#include <QDesktopServices>
#include <QDir>
#include <QElapsedTimer>
#include <QFontDatabase>
#include <QLabel>
#include <QListWidget>
#include <QRawFont>
#include <QRadioButton>
#include <QScrollArea>
#include <QScrollBar>
#include <QScreen>
#include <QTest>
#include <QTranslator>
#include <QPlainTextEdit>
#include <QMenu>
#include <QProcess>
#include <QAbstractButton>
#include <QProgressBar>
#include <QPushButton>
#include <QSignalSpy>
#include <QSlider>
#include <QStackedWidget>
#include <QStyleOptionComboBox>
#include <QTextLayout>
#include <QThread>
#include <QUrl>
#include <QTimer>
#include <QPainter>

#include <magic_enum.hpp>

#include "Source/Core/AAPDeviceInfo.h"
#include "Source/Core/QuickConnect.h"
#include "Source/Core/Settings.h"
#include "Source/Core/AirPods.h"
#include "AAPTestSupport.h"
#include "Source/Core/SettingsRepository.h"
#include "Source/Gui/MainWindow.h"
#include "Source/Gui/Widget/ActivityIndicator.h"
#include "Source/Gui/Widget/Battery.h"
#include "Source/Gui/Widget/DeviceStill.h"
#include "Source/Gui/Widget/AnimationView.h"
#include "Source/Gui/MainWindowPresentation.h"
#include "Source/Gui/Widget/FadeOverlay.h"
#include "Source/Gui/Widget/HeadTrackingCard.h"
#include "Source/Gui/SettingsWindow.h"
#include "Source/Gui/Theme.h"
#include "Source/Gui/TrayIcon.h"
#include "Source/Gui/UpdateWindow.h"

class UpdateUrlRecorder : public QObject
{
    Q_OBJECT
public:
    QList<QUrl> urls;
    UpdateUrlRecorder()
    {
        QDesktopServices::setUrlHandler("https", this, "Open");
    }
    ~UpdateUrlRecorder() override
    {
        QDesktopServices::unsetUrlHandler("https");
    }
public Q_SLOTS:
    void Open(const QUrl &url)
    {
        urls.push_back(url);
    }
};

namespace {
void VerifySmoothPopupCorners(QWidget *popup, const QString &fileName)
{
    const auto outputDir = QStringLiteral(APD_BINARY_DIR "/UiValidation/");
    QVERIFY(QDir{}.mkpath(outputDir));
    const auto image = popup->grab().toImage();
    QVERIFY(image.save(outputDir + fileName));
    QVERIFY(image.hasAlphaChannel());
    const int cornerSize = qRound(10 * image.devicePixelRatio());
    // Every corner must have a transparent exterior and intermediate alpha along the curve.
    // An opaque native background or a binary region mask fails these pixel checks.
    for (const bool right : {false, true}) {
        for (const bool bottom : {false, true}) {
            const auto pixelAt = [&](int x, int y) {
                return image.pixel(
                    right ? image.width() - 1 - x : x, bottom ? image.height() - 1 - y : y);
            };
            QCOMPARE(qAlpha(pixelAt(0, 0)), 0);
            QCOMPARE(qAlpha(pixelAt(cornerSize, cornerSize)), 255);
            int blendedPixels = 0;
            for (int y = 0; y < cornerSize; ++y) {
                for (int x = 0; x < cornerSize; ++x) {
                    const int alpha = qAlpha(pixelAt(x, y));
                    blendedPixels += alpha > 0 && alpha < 255;
                }
            }
            QVERIFY(blendedPixels > 0);
        }
    }
}

Core::Update::ReleaseInfo UpdateFixture()
{
    Core::Update::ReleaseInfo info;
    info.version = QVersionNumber{2, 12, 345};
    info.url = "https://example.invalid/release";
    info.isPreRelease = true;
    info.fileName = "simulated.exe";
    info.downloadUrl = "https://example.invalid/simulated.exe";
    info.fileSize = 4000000000u;
    info.sha256 = QString(64, QChar{'0'});
    info.changeLog =
        "Improved device connections.\nFixed battery status updates.\n<b>Plain text, not HTML</b>";
    return info;
}

struct SimulatedDownload {
    std::atomic<int> stage{0};
    std::atomic<int> calls{0};

    bool Run(const Core::Update::ReleaseInfo &, const Core::Update::FnProgress &progress)
    {
        ++calls;
        for (;;) {
            const auto current = stage.load();
            if (current >= 4) {
                return current == 4;
            }
            const size_t total = current == 0 ? 0 : 4000000000u;
            const size_t downloaded = current == 0 ? 0 : current == 1 ? 3000000000u : total;
            if (!progress(downloaded, total)) {
                return false;
            }
            QThread::msleep(10);
        }
    }

    Gui::UpdateWindow::DownloadFunction Function()
    {
        return [this](const auto &info, const auto &progress) { return Run(info, progress); };
    }
};

// Manager without the scanner running: the popup tests drive the production signal chain from
// the manager side while the Bluetooth scanner thread and BLE hardware stay out of the test.
class PopupTestManager : public Core::AirPods::Manager
{
public:
    using Core::AirPods::Manager::Manager;

    void SimulateLidToggled(bool opened)
    {
        emit LidToggled(opened);
    }
    void SimulateDisconnected()
    {
        emit Disconnected();
    }
};
} // namespace

class UiRenderingTests : public QObject
{
    Q_OBJECT

private Q_SLOTS:
    void LidPopupAppearsWithoutActivatingWithinOneSecond()
    {
        QWidget holder;
        holder.show();
        QVERIFY(QTest::qWaitForWindowExposed(&holder));
        holder.activateWindow();
        QVERIFY(QTest::qWaitForWindowActive(&holder));
        auto *activeWindow = QApplication::activeWindow();

        Gui::MainWindow window;
        Core::AirPods::State state;
        state.model = Core::AirPods::Model::AirPods_Pro_2;
        state.displayName = QStringLiteral("AirPods Pro");
        window.UpdateState(state);
        window.ShowWithoutActivating();
        QTRY_VERIFY_WITH_TIMEOUT(window.isVisible(), 1000);
        QCOMPARE(QApplication::activeWindow(), activeWindow);
        window.close();
        QTRY_VERIFY(!window.isVisible());
    }

    // D6: the acceptance above is exercised through the exact wiring the application installs
    // (`MainWindow::ConnectLidPopup`, called from `ApdApplication::ConnectAirPodsManager`), so a
    // regression in that chain, not just in the widget, fails the suite.
    void LidPopupWiringShowsInsideOneSecondWithoutActivation()
    {
        QWidget holder;
        holder.show();
        QVERIFY(QTest::qWaitForWindowExposed(&holder));
        holder.activateWindow();
        QVERIFY(QTest::qWaitForWindowActive(&holder));
        auto *activeWindow = QApplication::activeWindow();

        PopupTestManager manager;
        Gui::MainWindow window;
        Core::AirPods::State state;
        state.model = Core::AirPods::Model::AirPods_Pro_2;
        state.displayName = QStringLiteral("AirPods Pro");
        window.UpdateState(state);
        window.ConnectLidPopup(&manager);

        // Manager-side lid announcement; nothing here calls the window directly.
        QElapsedTimer elapsed;
        elapsed.start();
        manager.SimulateLidToggled(true);
        QTRY_VERIFY_WITH_TIMEOUT(window.isVisible(), 1000);
        QVERIFY(elapsed.elapsed() <= 1000);
        QCOMPARE(QApplication::activeWindow(), activeWindow);

        // The wired show goes through the same screen picking: the settled popup sits inside
        // the cursor's screen with the 24 px margin (registered at DPI 1/1.25/1.5/2 in CMake).
        if (const auto *targetScreen = QGuiApplication::screenAt(QCursor::pos());
            targetScreen != nullptr)
        {
            QTest::qWait(700); // let the slide-in animation reach its target
            const auto expected =
                Gui::PopupPosition(targetScreen->availableGeometry(), window.size(), {24, 24});
            QCOMPARE(window.pos(), expected);
            QVERIFY(targetScreen->availableGeometry().intersects(window.frameGeometry()));
        }

        // The lid closing releases the popup through the same chain.
        manager.SimulateLidToggled(false);
        QTRY_VERIFY(!window.isVisible());
        QCOMPARE(QApplication::activeWindow(), activeWindow);
    }

    void LidPopupWiringHonorsPopupOnLidOpenSetting()
    {
        PopupTestManager manager;
        Gui::MainWindow window;
        window.ConnectLidPopup(&manager);

        {
            auto settings = Core::Settings::ModifiableAccess();
            settings->popup_on_lid_open = false;
        }
        manager.SimulateLidToggled(true);
        QTest::qWait(400); // the queued delivery has run; the policy declined the popup
        QVERIFY(!window.isVisible());

        {
            auto settings = Core::Settings::ModifiableAccess();
            settings->popup_on_lid_open = true;
        }
        manager.SimulateLidToggled(true);
        QTRY_VERIFY_WITH_TIMEOUT(window.isVisible(), 1000);

        manager.SimulateLidToggled(false);
        QTRY_VERIFY(!window.isVisible());
    }

    void LidPopupWiringReleasesOpenLidHoldOnDisconnect()
    {
        PopupTestManager manager;
        Gui::MainWindow window;
        auto *autoHide = window.findChild<QTimer *>("autoHideTimer");
        auto *lidSafety = window.findChild<QTimer *>("lidSafetyTimer");
        QVERIFY(autoHide != nullptr);
        QVERIFY(lidSafety != nullptr);

        Core::AirPods::State state;
        state.model = Core::AirPods::Model::AirPods_4;
        state.displayName = QStringLiteral("AirPods");
        state.caseBox.isBothPodsInCase = true;
        state.caseBox.isLidOpened = true;
        window.UpdateState(state);
        window.ConnectLidPopup(&manager);

        manager.SimulateLidToggled(true);
        QTRY_VERIFY(window.isVisible());
        QTest::qWait(700); // shown and held by the open lid: only the 90 s cap is armed
        QVERIFY(lidSafety->isActive());
        QVERIFY(!autoHide->isActive());

        // The manager-side disconnection (also the advertisement-loss path) releases the hold,
        // so the popup leaves instead of waiting for a lid close that can never be observed.
        manager.SimulateDisconnected();
        QTRY_VERIFY(!lidSafety->isActive());
        QVERIFY(autoHide->isActive());
    }

    void LidPopupCloseButtonHidesPopupWithoutDeletingIt()
    {
        Gui::MainWindow window;
        Core::AirPods::State state;
        state.model = Core::AirPods::Model::AirPods_4;
        state.displayName = QStringLiteral("AirPods");
        window.UpdateState(state);
        window.Show();
        QTRY_VERIFY(window.isVisible());

        auto *closeButton = window.findChild<Gui::Widget::CloseButton *>();
        QVERIFY(closeButton != nullptr);
        QTest::mouseClick(closeButton, Qt::LeftButton);
        QTRY_VERIFY_WITH_TIMEOUT(!window.isVisible(), 1500);

        // The hidden popup survives for the next lid opening (it is reused, not destroyed).
        QVERIFY(!window.testAttribute(Qt::WA_DeleteOnClose));
        window.Show();
        QTRY_VERIFY(window.isVisible());
    }

    void PopupFitsEveryAvailableScreen()
    {
        const auto originalCursor = QCursor::pos();
        Gui::MainWindow window;
        Core::AirPods::State state;
        state.model = Core::AirPods::Model::AirPods_4;
        state.displayName = QStringLiteral("AirPods");
        window.UpdateState(state);

        const auto screens = QGuiApplication::screens();
        QVERIFY(!screens.isEmpty());
        for (const auto *targetScreen : screens) {
            QCursor::setPos(targetScreen->availableGeometry().center());
            window.Show();
            QTRY_VERIFY(window.isVisible());
            QTest::qWait(600);
            QCOMPARE(window.screen(), targetScreen);
            const auto expected =
                Gui::PopupPosition(targetScreen->availableGeometry(), window.size(), {24, 24});
            QCOMPARE(window.pos(), expected);
            QVERIFY(targetScreen->availableGeometry().intersects(window.frameGeometry()));
            window.close();
            QTRY_VERIFY(!window.isVisible());
        }
        QCursor::setPos(originalCursor);
    }

    void MainWindowShowsOnlyOneMaxBattery()
    {
        Gui::MainWindow window;
        Core::AirPods::State state;
        state.model = Core::AirPods::Model::AirPods_Max_USB_C;
        state.displayName = QStringLiteral("AirPods Max");
        state.pods.left.battery = Core::AirPods::Battery{80};
        state.pods.right.battery = Core::AirPods::Battery{20};
        state.caseBox.battery = Core::AirPods::Battery{90};
        window.UpdateState(state);
        window.Show();
        QTRY_VERIFY(window.isVisible());

        QList<Gui::Widget::Battery *> visible;
        for (auto *battery : window.findChildren<Gui::Widget::Battery *>()) {
            if (battery->isVisibleTo(&window)) {
                visible.append(battery);
            }
        }
        QCOMPARE(visible.size(), 1);
        QCOMPARE(visible.front()->getValue(), 80U);
        QCOMPARE(visible.front()->getBadge(), Gui::Widget::Battery::Badge::None);
    }

    // D2: hover notes for the fused battery path. The pure-BLE presentation keeps
    // its old look with no tooltip at all.
    void BatteryRingsNoteAapSourceAndSourceConflict()
    {
        Gui::MainWindow window;
        Core::AirPods::State state;
        state.model = Core::AirPods::Model::AirPods_Pro_2;
        state.displayName = QStringLiteral("AirPods Pro");
        state.pods.left.battery = Core::AirPods::Battery{87};
        state.pods.left.batterySource = Core::AirPods::BatterySource::AAP;
        state.pods.left.sourceConflict = true;
        state.pods.right.battery = Core::AirPods::Battery{85};
        state.pods.right.batterySource = Core::AirPods::BatterySource::AAP;
        state.caseBox.battery = Core::AirPods::Battery{50};
        window.UpdateState(state);

        const auto batteries = window.findChildren<Gui::Widget::Battery *>();
        QCOMPARE(batteries.size(), 3);
        const auto batteryFor = [&batteries](Gui::Widget::Battery::Badge badge) {
            for (const auto *battery : batteries) {
                if (battery->getBadge() == badge) {
                    return battery;
                }
            }
            return static_cast<const Gui::Widget::Battery *>(nullptr);
        };
        const auto *left = batteryFor(Gui::Widget::Battery::Badge::Left);
        const auto *right = batteryFor(Gui::Widget::Battery::Badge::Right);
        const auto *caseBox = batteryFor(Gui::Widget::Battery::Badge::Case);
        QVERIFY(left != nullptr);
        QVERIFY(right != nullptr);
        QVERIFY(caseBox != nullptr);
        const QString conflicting = left->toolTip();
        QVERIFY2(
            conflicting.contains(QStringLiteral("Battery source: AAP / BLE")),
            qPrintable(conflicting));
        QVERIFY(conflicting.contains(QStringLiteral("different battery values")));
        const QString agreed = right->toolTip();
        QVERIFY(agreed.contains(QStringLiteral("Battery source: AAP")));
        QVERIFY(!agreed.contains(QStringLiteral("different")));
        QVERIFY(caseBox->toolTip().isEmpty());

        // A BLE-only state clears the notes again.
        Core::AirPods::State bleOnly;
        bleOnly.model = Core::AirPods::Model::AirPods_Pro_2;
        bleOnly.displayName = QStringLiteral("AirPods Pro");
        bleOnly.pods.left.battery = Core::AirPods::Battery{90};
        bleOnly.pods.right.battery = Core::AirPods::Battery{80};
        window.UpdateState(bleOnly);
        const auto resetBatteries = window.findChildren<Gui::Widget::Battery *>();
        for (auto *battery : resetBatteries) {
            QVERIFY2(battery->toolTip().isEmpty(), qPrintable(battery->toolTip()));
        }
    }

    void TrayTooltipMarksAapSourceAndConflict()
    {
        Core::QuickConnect::Controller quickConnect{
            std::make_shared<Core::QuickConnect::NullBackend>()};
        Gui::TrayIcon tray{[] { return 0; }, quickConnect};
        auto *trayIcon = tray.findChild<QSystemTrayIcon *>();
        QVERIFY(trayIcon != nullptr);

        Core::AirPods::State state;
        state.model = Core::AirPods::Model::AirPods_Pro_2;
        state.displayName = QStringLiteral("AirPods Pro");
        state.pods.left.battery = Core::AirPods::Battery{87};
        state.pods.left.batterySource = Core::AirPods::BatterySource::AAP;
        state.pods.left.sourceConflict = true;
        state.pods.right.battery = Core::AirPods::Battery{85};
        state.pods.right.batterySource = Core::AirPods::BatterySource::AAP;
        state.caseBox.battery = Core::AirPods::Battery{50};
        tray.UpdateState(state);

        const QString fused = trayIcon->toolTip();
        QVERIFY2(fused.contains(QStringLiteral("Left: 87% (AAP / BLE)")), qPrintable(fused));
        QVERIFY(fused.contains(QStringLiteral("Right: 85% (AAP)")));
        QVERIFY(!fused.contains(QStringLiteral("Case: 50% (AAP)")));
        QVERIFY(fused.contains(QStringLiteral("AAP and BLE report different battery values.")));

        // Driver-less BLE path: tooltip stays byte-identical to the pre-D2 text.
        Core::AirPods::State bleOnly;
        bleOnly.model = Core::AirPods::Model::AirPods_Pro_2;
        bleOnly.displayName = QStringLiteral("AirPods Pro");
        bleOnly.pods.left.battery = Core::AirPods::Battery{90};
        bleOnly.pods.right.battery = Core::AirPods::Battery{80};
        bleOnly.caseBox.battery = Core::AirPods::Battery{50};
        tray.UpdateState(bleOnly);
        const QString plain = trayIcon->toolTip();
        QVERIFY(!plain.contains(QStringLiteral("(AAP)")));
        QVERIFY(!plain.contains(QStringLiteral("different battery values")));
        QVERIFY(plain.contains(QStringLiteral("Left: 90%")));
    }

    void NoiseControlSubmenuUsesPopupSurface()
    {
        Core::QuickConnect::Controller quickConnect{
            std::make_shared<Core::QuickConnect::NullBackend>()};
        Gui::TrayIcon tray{[] { return 0; }, quickConnect};

        QMenu *submenu = nullptr;
        const auto menus = tray.findChildren<QMenu *>();
        for (auto *menu : menus) {
            for (auto *action : menu->actions()) {
                if (action->menu() != nullptr) {
                    submenu = action->menu();
                    break;
                }
            }
            if (submenu != nullptr) {
                break;
            }
        }

        QVERIFY(submenu != nullptr);
        QVERIFY(submenu->testAttribute(Qt::WA_TranslucentBackground));
        QVERIFY(!submenu->autoFillBackground());
        QVERIFY(submenu->property(Gui::Theme::Manager::kSkipDwmProperty).toBool());
    }

    void TrayQuitExitsWithBatteryWindowVisible()
    {
        QProcess child;
        child.setProcessChannelMode(QProcess::MergedChannels);
        child.start(QCoreApplication::applicationFilePath(), {"--tray-quit-probe"});
        QVERIFY(child.waitForStarted());
        if (!child.waitForFinished(5000)) {
            child.kill();
            child.waitForFinished();
            QFAIL("Tray Quit left the probe process running");
        }
        QCOMPARE(child.exitStatus(), QProcess::NormalExit);
        QCOMPARE(child.exitCode(), 0);
    }

    void ManagerRollbackRestoresSettingsControlAndPersistsBaseline()
    {
        Core::QuickConnect::Controller quickConnect{
            std::make_shared<Core::QuickConnect::NullBackend>()};
        Core::AirPods::Manager manager;
        auto transport = std::make_shared<AAPTestSupport::FakeTransport>();
        QVERIFY(transport->Connect(1, {}));
        transport->SetSendError(true);
        manager._aapMgr._transport.store(transport);
        manager._aapMgr._attempt = Core::AAP::AAPAttempt{1, 21};
        manager._aapMgr._connected = true;
        manager._aapMgr._commandBroker->BeginSession(21);
        manager._aapMgr._commandBroker->OnEcho({Core::AAP::AAPCommandKind::SetPpeCapLevel, 25}, 21);
        {
            std::lock_guard lock{manager._aapWorkerMutex};
            manager._aapConnectInProgress = true;
            manager._aapActiveAttempt = manager._aapMgr._attempt;
        }
        Gui::SettingsWindow settings{[] { return 0; }, quickConnect};
        settings.SetAirPodsManagerProvider(
            [&manager]() -> Core::AirPods::Manager & { return manager; });
        manager.OnPpeCapLevelChanged(75);
        auto *slider = settings.findChild<QSlider *>("hsPpeCapLevel");
        QVERIFY(slider != nullptr);
        slider->setValue(75);
        QTRY_COMPARE(slider->value(), 25);
        QCOMPARE(Core::Settings::GetCurrent().ppe_cap_level, uint8_t{25});
        QCOMPARE(
            manager._aapMgr.DesiredCommand(Core::AAP::AAPCommandKind::SetPpeCapLevel),
            std::optional<uint32_t>{25});
        manager._aapMgr._connected = false;
        manager._aapMgr._transport.store(nullptr);
        manager._aapMgr._commandBroker->EndSession();
        std::lock_guard lock{manager._aapWorkerMutex};
        manager._aapConnectInProgress = false;
        manager._aapActiveAttempt = {};
    }

    void FirstSessionRollbackRefreshesMissingBaseline()
    {
        Core::QuickConnect::Controller quickConnect{
            std::make_shared<Core::QuickConnect::NullBackend>()};
        Core::AirPods::Manager manager;
        auto transport = std::make_shared<AAPTestSupport::FakeTransport>();
        QVERIFY(transport->Connect(1, {}));
        transport->SetSendError(true);
        manager._aapMgr._transport.store(transport);
        manager._aapMgr._attempt = Core::AAP::AAPAttempt{1, 22};
        manager._aapMgr._connected = true;
        manager._aapMgr._commandBroker->BeginSession(22);
        {
            std::lock_guard lock{manager._aapWorkerMutex};
            manager._aapConnectInProgress = true;
            manager._aapActiveAttempt = manager._aapMgr._attempt;
        }
        Gui::SettingsWindow settings{[] { return 0; }, quickConnect};
        settings.SetAirPodsManagerProvider(
            [&manager]() -> Core::AirPods::Manager & { return manager; });
        manager.OnPpeCapLevelChanged(75);
        auto *slider = settings.findChild<QSlider *>("hsPpeCapLevel");
        QVERIFY(slider != nullptr);
        slider->setValue(75);
        QTRY_VERIFY(transport->WaitForSendAttempts(2, std::chrono::seconds{1}));
        transport->SetSendError(false);
        manager._aapMgr.ProcessPacket(
            {0x04, 0x00, 0x04, 0x00, 0x09, 0x00, 0x38, 40, 0x00, 0x00, 0x00});
        QTRY_COMPARE(slider->value(), 40);
        QCOMPARE(Core::Settings::GetCurrent().ppe_cap_level, uint8_t{40});
        QCOMPARE(
            manager._aapMgr.DesiredCommand(Core::AAP::AAPCommandKind::SetPpeCapLevel),
            std::optional<uint32_t>{40});
        manager._aapMgr._connected = false;
        manager._aapMgr._transport.store(nullptr);
        manager._aapMgr._commandBroker->EndSession();
        {
            std::lock_guard lock{manager._aapWorkerMutex};
            manager._aapConnectInProgress = false;
            manager._aapActiveAttempt = {};
        }
        // The echo above persisted the observed value through SaveWithoutApply; hand the
        // settings store back to defaults so the next test does not inherit ppe_cap_level=40.
        Core::Settings::Save(Core::Settings::GetDefault());
    }

    void EarDetectionSensitivitySelectorPersistsChoices()
    {
        const auto original = Core::Settings::GetCurrent();
        auto repository = std::make_unique<Core::Settings::MemoryRepository>();
        auto *memory = repository.get();
        Core::Settings::SetRepository(std::move(repository));
        auto fields = original;
        fields.automatic_ear_detection = true;
        fields.ear_detect_sensitivity = Core::EarDetectSensitivity::Normal;
        Core::Settings::Save(fields);

        Core::QuickConnect::Controller quickConnect{
            std::make_shared<Core::QuickConnect::NullBackend>()};
        Gui::SettingsWindow settings{[] { return 0; }, quickConnect};
        auto *selector = settings.findChild<QComboBox *>("cbEarDetectSensitivity");
        QVERIFY(selector != nullptr);
        QCOMPARE(selector->count(), 3);
        QCOMPARE(selector->currentIndex(), static_cast<int>(Core::EarDetectSensitivity::Normal));
        QVERIFY(selector->isEnabled());
        QVERIFY(!selector->accessibleName().isEmpty());
        auto *description = settings.findChild<QLabel *>("lbDescEarDetectSensitivity");
        QVERIFY(description != nullptr);
        QVERIFY(!description->text().isEmpty());

        selector->setCurrentIndex(static_cast<int>(Core::EarDetectSensitivity::High));
        QCOMPARE(
            Core::Settings::GetCurrent().ear_detect_sensitivity, Core::EarDetectSensitivity::High);
        Core::Settings::Save(Core::Settings::GetCurrent());
        QCOMPARE(memory->Read("ear_detect_sensitivity").toString(), QStringLiteral("High"));
        QCOMPARE(Core::Settings::Load(), Core::Settings::LoadResult::Successful);
        QCOMPARE(
            Core::Settings::GetCurrent().ear_detect_sensitivity, Core::EarDetectSensitivity::High);

        selector->setCurrentIndex(static_cast<int>(Core::EarDetectSensitivity::Low));
        Core::Settings::Save(Core::Settings::GetCurrent());
        QCOMPARE(memory->Read("ear_detect_sensitivity").toString(), QStringLiteral("Low"));
        QCOMPARE(Core::Settings::Load(), Core::Settings::LoadResult::Successful);
        QCOMPARE(
            Core::Settings::GetCurrent().ear_detect_sensitivity, Core::EarDetectSensitivity::Low);

        auto *automatic = settings.findChild<QCheckBox *>("cbAutoEarDetection");
        QVERIFY(automatic != nullptr);
        automatic->setChecked(false);
        QVERIFY(!selector->isEnabled());
        automatic->setChecked(true);
        QVERIFY(selector->isEnabled());
        Core::Settings::Save(original);
    }

    void AudioAutoConnectIsOptionalAndIndependent()
    {
        Core::QuickConnect::Controller quickConnect{
            std::make_shared<Core::QuickConnect::NullBackend>()};
        Gui::SettingsWindow settings{[] { return 0; }, quickConnect};
        auto *automatic = settings.findChild<QCheckBox *>("cbAudioAutoConnectEnabled");
        QVERIFY2(automatic != nullptr, "Settings must expose optional audio playback auto-connect");
        QVERIFY(!automatic->isChecked());
        auto *driverCard = settings.findChild<Gui::DriverStatusCard *>();
        QVERIFY2(driverCard != nullptr, "The fork driver status card must remain in Settings");
        QVERIFY(driverCard->isHidden());
        for (const auto *name :
             {"cbConversationalAwareness", "cbPersonalizedVolume", "cbLoudSoundReduction",
              "cbNoiseControlMode", "hsPpeCapLevel", "hsAdaptiveNoiseLevel", "cbHeadTracking"})
        {
            QVERIFY2(settings.findChild<QWidget *>(name) != nullptr, name);
        }
        auto *tray = settings.findChild<QCheckBox *>("cbTrayQuickConnectEnabled");
        QVERIFY(tray != nullptr);
        automatic->setChecked(true);
        QVERIFY(!tray->isChecked());
        QVERIFY(Core::Settings::GetCurrent().audio_auto_connect_enabled);
        automatic->setChecked(false);
    }

    void UpdateCheckAndLowBatterySettingsAreExposed()
    {
        Core::Settings::Save(Core::Settings::GetDefault());
        Core::QuickConnect::Controller quickConnect{
            std::make_shared<Core::QuickConnect::NullBackend>()};
        Gui::SettingsWindow settings{[] { return 0; }, quickConnect};

        auto *update = settings.findChild<QCheckBox *>("cbCheckForUpdates");
        QVERIFY2(update != nullptr, "Settings must expose the automatic update switch");
        QVERIFY(update->isChecked());
        update->setChecked(false);
        QVERIFY(!Core::Settings::GetCurrent().auto_update_check);
        update->setChecked(true);
        QVERIFY(Core::Settings::GetCurrent().auto_update_check);

        auto *notification = settings.findChild<QCheckBox *>("cbLowBatteryNotification");
        QVERIFY2(notification != nullptr, "Settings must expose the low-battery notification");
        QVERIFY(notification->isChecked());
        auto *slider = settings.findChild<QSlider *>("hsLowBatteryThreshold");
        QVERIFY(slider != nullptr);
        QCOMPARE(slider->minimum(), 5);
        QCOMPARE(slider->maximum(), 50);
        QCOMPARE(slider->value(), 20);
        auto *valueLabel = settings.findChild<QLabel *>("lblLowBatteryThresholdValue");
        QVERIFY(valueLabel != nullptr);
        QCOMPARE(valueLabel->text(), QStringLiteral("20%"));

        slider->setValue(35);
        QCOMPARE(Core::Settings::GetCurrent().low_battery_threshold, uint8_t{35});
        QCOMPARE(valueLabel->text(), QStringLiteral("35%"));

        notification->setChecked(false);
        QVERIFY(!slider->isEnabled());
        QVERIFY(!Core::Settings::GetCurrent().low_battery_notification);
        notification->setChecked(true);
        QVERIFY(slider->isEnabled());
        Core::Settings::Save(Core::Settings::GetDefault());
    }

    // A fetch already in flight when the switch is turned off must not notify afterwards.
    void UpdateNotificationDroppedWhenChecksDisabled()
    {
        Core::Settings::Save(Core::Settings::GetDefault());
        Gui::MainWindow window;
        int silentNotifications = 0;
        QObject::connect(
            &window, &Gui::MainWindow::SilentUpdateAvailable, &window,
            [&](const Core::Update::ReleaseInfo &) { ++silentNotifications; });

        Core::Update::ReleaseInfo releaseInfo;
        releaseInfo.version = QVersionNumber{9, 9, 9};

        Core::Settings::ModifiableAccess()->auto_update_check = false;
        window.VersionUpdateAvailableSafely(releaseInfo, true);
        QCOMPARE(silentNotifications, 0);

        Core::Settings::ModifiableAccess()->auto_update_check = true;
        window.VersionUpdateAvailableSafely(releaseInfo, true);
        QCOMPARE(silentNotifications, 1);

        Core::Settings::Save(Core::Settings::GetDefault());
    }

    // P5: the PPE cap control must span the full 0-100 wire range (the retired adaptive
    // transparency slider was capped at 50), surface its current value, and restore to 25.
    void PpeCapSliderSpansFullRangeAndRestoresDefault()
    {
        Core::QuickConnect::Controller quickConnect{
            std::make_shared<Core::QuickConnect::NullBackend>()};
        Gui::SettingsWindow settings{[] { return 0; }, quickConnect};

        auto *slider = settings.findChild<QSlider *>("hsPpeCapLevel");
        QVERIFY2(slider != nullptr, "Settings must expose the PPE cap slider");
        QCOMPARE(slider->minimum(), 0);
        QVERIFY2(slider->maximum() == 100, "The PPE cap slider must allow the full 0-100 range");
        QCOMPARE(slider->value(), 25);

        auto *valueLabel = settings.findChild<QLabel *>("lblPpeCapLevelValue");
        QVERIFY(valueLabel != nullptr);
        QCOMPARE(valueLabel->text(), QString{"25"});

        slider->setValue(75);
        QCOMPARE(valueLabel->text(), QString{"75"});
        QCOMPARE(Core::Settings::GetCurrent().ppe_cap_level, uint8_t{75});

        auto *buttonBox = settings.findChild<QDialogButtonBox *>("buttonBox");
        QVERIFY(buttonBox != nullptr);
        buttonBox->button(QDialogButtonBox::RestoreDefaults)->click();
        QCOMPARE(slider->value(), 25);
        QCOMPARE(valueLabel->text(), QString{"25"});
        QCOMPARE(Core::Settings::GetCurrent().ppe_cap_level, uint8_t{25});
    }

    // D3: the inline strength slider is editable only in Adaptive mode, persists edits,
    // and never rewrites the remembered value when the mode changes.
    void SettingsWindowGatesAndPersistsAdaptiveStrength()
    {
        Core::Settings::Save(Core::Settings::GetDefault());
        Core::QuickConnect::Controller quickConnect{
            std::make_shared<Core::QuickConnect::NullBackend>()};
        Gui::SettingsWindow window{[] { return 0; }, quickConnect};

        auto *combo = window.findChild<QComboBox *>("cbNoiseControlMode");
        auto *slider = window.findChild<QSlider *>("hsAdaptiveNoiseLevel");
        auto *valueLabel = window.findChild<QLabel *>("lblAdaptiveNoiseLevelValue");
        QVERIFY(combo != nullptr);
        QVERIFY(slider != nullptr);
        QVERIFY(valueLabel != nullptr);
        QCOMPARE(slider->minimum(), 0);
        QCOMPARE(slider->maximum(), 100);

        // Default mode Off: the strength control is inert before showEvent.
        QCOMPARE(combo->currentIndex(), 0);
        QVERIFY(!slider->isEnabled());

        // Selecting Adaptive arms the inline control; no reported-device card gates it.
        combo->setCurrentIndex(3);
        QVERIFY(slider->isEnabled());
        slider->setValue(80);
        QCOMPARE(valueLabel->text(), QStringLiteral("80"));
        QCOMPARE(Core::Settings::GetCurrent().adaptive_noise_level, uint8_t{80});

        // Leaving Adaptive disarms the control but keeps the remembered strength.
        combo->setCurrentIndex(1);
        QVERIFY(!slider->isEnabled());
        slider->setValue(10);
        QCOMPARE(Core::Settings::GetCurrent().adaptive_noise_level, uint8_t{80});

        auto *buttonBox = window.findChild<QDialogButtonBox *>();
        QVERIFY(buttonBox != nullptr);
        buttonBox->button(QDialogButtonBox::RestoreDefaults)->click();
        QCOMPARE(
            Core::Settings::GetCurrent().adaptive_noise_level,
            Core::AAP::kAdaptiveNoiseLevelDefault);
        QCOMPARE(slider->value(), int{Core::AAP::kAdaptiveNoiseLevelDefault});
    }

    // The shared combo view style is transparent and only configured popups draw a surface.
    // A missed ConfigureComboBoxPopup call shows a bare dark popup, so every combo in the
    // window is checked, not just the one a report happened to hit.
    void SettingsWindowComboPopupsUsePopupSurface()
    {
        Core::QuickConnect::Controller quickConnect{
            std::make_shared<Core::QuickConnect::NullBackend>()};
        Gui::SettingsWindow settings{[] { return 0; }, quickConnect};

        const auto combos = settings.findChildren<QComboBox *>();
        QVERIFY(!combos.isEmpty());
        for (auto *combo : combos) {
            auto *popup = combo->view()->window();
            QVERIFY2(popup != nullptr, qPrintable(combo->objectName()));
            QVERIFY2(
                popup->objectName() == QStringLiteral("apdComboPopup"),
                qPrintable(combo->objectName()));
            QVERIFY2(
                popup->testAttribute(Qt::WA_TranslucentBackground),
                qPrintable(combo->objectName()));
            QVERIFY2(
                popup->property(Gui::Theme::Manager::kSkipDwmProperty).toBool(),
                qPrintable(combo->objectName()));
        }
    }

    void HeadTrackingCardRendersQueuedRecordsAndSettingsToggle()
    {
        Core::Settings::Save(Core::Settings::GetDefault());
        Core::QuickConnect::Controller quickConnect{
            std::make_shared<Core::QuickConnect::NullBackend>()};
        Core::AirPods::Manager manager;
        Gui::SettingsWindow settings{
            [] { return 0; }, quickConnect,
            [&manager]() -> Core::AirPods::Manager & { return manager; }};
        settings.SetAirPodsManagerProvider(
            [&manager]() -> Core::AirPods::Manager & { return manager; });

        auto *card = settings.findChild<Gui::HeadTrackingCard *>();
        QVERIFY2(card != nullptr, "Settings must integrate the head-tracking card");
        QVERIFY(!card->isHidden());
        card->SetReducedMotionOverride(true);
        auto *toggle = settings.findChild<QCheckBox *>("cbHeadTracking");
        QVERIFY(toggle != nullptr);
        QVERIFY(!toggle->accessibleName().isEmpty());
        QVERIFY(toggle->minimumWidth() >= 32);
        QVERIFY(toggle->minimumHeight() >= 32);
        toggle->setChecked(true);
        QVERIFY(Core::Settings::GetCurrent().head_tracking);

        manager.HeadTrackingDesiredSafely(true);
        manager.HeadTrackingSessionSafely(true, 42);
        QCOMPARE(card->View().phase, Gui::HeadTrackingPhase::Armed);
        const Core::AirPods::HeadTrackingEvent event{16384, -2, 32767, -32768, 42, 42};
        // QThread's default run() spins an event loop, so a started-lambda would never let
        // wait() succeed; create() runs the emitter and returns, keeping the bounded wait.
        QThread *worker =
            QThread::create([&manager, event] { manager.HeadTrackingRecordSafely(event); });
        worker->start();
        QVERIFY(worker->wait(1000));
        delete worker;
        // Auto connection must queue the worker's record: no widget has changed on that thread.
        QVERIFY(!card->View().hasSample);
        QCoreApplication::processEvents();
        QVERIFY(card->View().hasSample);
        QCOMPARE(card->View().generation, uint64_t{42});
        QCOMPARE(card->View().phase, Gui::HeadTrackingPhase::Streaming);
        QCOMPARE(card->findChild<QLabel *>("htv1")->text(), QStringLiteral("0.500"));
        QCOMPARE(card->findChild<QLabel *>("htr1")->text(), QStringLiteral("16384"));
        QCOMPARE(card->findChild<QLabel *>("htv4")->text(), QStringLiteral("-1.000"));
        QCOMPARE(card->findChild<QLabel *>("htr5")->text(), QStringLiteral("42"));
        QVERIFY(card->findChild<Gui::Widget::ActivityIndicator *>()->isHidden());

        manager.HeadTrackingSessionSafely(false, 42);
        QCOMPARE(card->View().phase, Gui::HeadTrackingPhase::LinkDown);
        toggle->setChecked(false);
        QVERIFY(!Core::Settings::GetCurrent().head_tracking);
        Core::Settings::Save(Core::Settings::GetDefault());
    }

    void HeadTrackingCardRetranslatesStaticTextOnLanguageChange()
    {
        Gui::HeadTrackingCard card;
        card.SetReducedMotionOverride(true);
        Gui::HeadTrackingView view;
        view.generation = 42;
        card.ApplyView(view);
        card.show();
        QVERIFY(QTest::qWaitForWindowExposed(&card));

        const auto englishTitle = card.findChild<QLabel *>("htTitleLabel")->text();
        QTranslator translator;
        QVERIFY(translator.load(
            QLocale{"zh_CN"}, "apd", "_",
            QCoreApplication::applicationDirPath() + "/translations"));
        QVERIFY(QCoreApplication::installTranslator(&translator));
        QCoreApplication::processEvents();

        QCOMPARE(
            card.findChild<QLabel *>("htTitleLabel")->text(),
            translator.translate("Gui::HeadTrackingCard", "Head tracking"));
        QCOMPARE(
            card.findChild<QLabel *>("htField1")->text(),
            translator.translate("Gui::HeadTrackingCard", "Orientation 1"));
        QCOMPARE(
            card.findChild<QLabel *>("htColumn1")->text(),
            translator.translate("Gui::HeadTrackingCard", "Full scale"));
        QCOMPARE(
            card.findChild<QLabel *>("htStatusLabel")->text(),
            translator.translate("Gui::HeadTrackingCard", "Head tracking is off"));
        QCOMPARE(
            card.findChild<QLabel *>("htDetailLabel")->text(),
            translator.translate("Gui::HeadTrackingCard", "Session %1").arg(42));
        QVERIFY(!card.findChild<QLabel *>("htNoteLabel")->text().isEmpty());

        QCoreApplication::removeTranslator(&translator);
        QCoreApplication::processEvents();
        QCOMPARE(card.findChild<QLabel *>("htTitleLabel")->text(), englishTitle);
    }

    void HeadTrackingCardRendersAttitudeAndRecenter()
    {
        Gui::HeadTrackingCard card;
        card.SetReducedMotionOverride(true);
        Gui::HeadTrackingView view;
        view.phase = Gui::HeadTrackingPhase::Streaming;
        view.hasSample = true;
        view.generation = 5;
        view.sample.orientation = {0.5, -0.25, 0.75};
        view.sample.horizontalAcceleration = 0.25;
        view.sample.verticalAcceleration = 0.5;
        card.ApplyView(view);
        card.resize(640, 520);
        card.show();
        QVERIFY(QTest::qWaitForWindowExposed(&card));

        auto *attitude = card.findChild<Gui::HeadTrackingAttitudeView *>("htAttitudeView");
        QVERIFY2(attitude != nullptr, "The card must expose the attitude indicator");
        QVERIFY(attitude->isVisible());
        QImage image{attitude->size(), QImage::Format_ARGB32_Premultiplied};
        image.fill(Qt::transparent);
        QPainter painter{&image};
        attitude->render(&painter);
        bool painted = false;
        for (int y = 0; y < image.height() && !painted; ++y) {
            for (int x = 0; x < image.width(); ++x) {
                if (image.pixelColor(x, y).alpha() > 0) {
                    painted = true;
                    break;
                }
            }
        }
        QVERIFY2(painted, "The attitude view must draw something");

        auto *recenter = card.findChild<QPushButton *>("htRecenterButton");
        QVERIFY(recenter != nullptr);
        QVERIFY2(recenter->isEnabled(), "A live sample must enable the recenter button");
        QCOMPARE(
            card.findChild<QLabel *>("htPoseStateLabel")->text(),
            QStringLiteral("Absolute pose, not calibrated"));

        // The view model's recenter arithmetic is covered in AirPodsDomainTests; here the card
        // only has to gate the button on the rendered sample.
        Gui::HeadTrackingView empty;
        empty.phase = Gui::HeadTrackingPhase::Armed;
        card.ApplyView(empty);
        QVERIFY(!recenter->isEnabled());

        // The raw rows stay selectable behind the details fold, closed by default.
        auto *details = card.findChild<QToolButton *>("htDetailsToggle");
        QVERIFY(details != nullptr);
        QVERIFY(!details->isChecked());
        QVERIFY(!card.findChild<QLabel *>("htv1")->isVisible());
        details->click();
        QVERIFY(card.findChild<QLabel *>("htv1")->isVisible());
    }

    void ConnectionSuccessOpensBatteryWindowAndDismissesNotification()
    {
        Core::QuickConnect::Controller quickConnect{
            std::make_shared<Core::QuickConnect::NullBackend>()};
        Gui::TrayIcon tray{[] { return 0; }, quickConnect};
        Gui::MainWindow battery;
        connect(&tray, &Gui::TrayIcon::ShowMainWindowRequested, &battery, &Gui::MainWindow::Show);
        QSignalSpy opened{&tray, &Gui::TrayIcon::ShowMainWindowRequested};
        quickConnect.OutcomeChanged(Core::QuickConnect::Outcome::RequestStarted, "AirPods");
        auto *card = tray.findChild<QWidget *>("connectionNotification");
        QVERIFY(card != nullptr);
        QTRY_VERIFY_WITH_TIMEOUT(card->isVisible(), 1000);
        quickConnect.OutcomeChanged(Core::QuickConnect::Outcome::Connected, "AirPods");
        QCOMPARE(opened.count(), 1);
        QTRY_VERIFY_WITH_TIMEOUT(!card->isVisible(), 1000);
        QTRY_VERIFY_WITH_TIMEOUT(battery.isVisible(), 1000);
    }

    void AlreadyConnectedOpensBatteryWindowWithoutNotification()
    {
        Core::QuickConnect::Controller quickConnect{
            std::make_shared<Core::QuickConnect::NullBackend>()};
        Gui::TrayIcon tray{[] { return 0; }, quickConnect};
        Gui::MainWindow battery;
        connect(&tray, &Gui::TrayIcon::ShowMainWindowRequested, &battery, &Gui::MainWindow::Show);
        QSignalSpy opened{&tray, &Gui::TrayIcon::ShowMainWindowRequested};
        quickConnect.OutcomeChanged(Core::QuickConnect::Outcome::AlreadyConnected, "AirPods");
        QCOMPARE(opened.count(), 1);
        auto *card = tray.findChild<QWidget *>("connectionNotification");
        QVERIFY(card != nullptr);
        QVERIFY(!card->isVisible());
        QVERIFY(battery.isVisible());
    }

    void TrayClicksActImmediatelyWithoutDoubleClickOpening()
    {
        Core::QuickConnect::Controller quickConnect{
            std::make_shared<Core::QuickConnect::NullBackend>()};
        quickConnect.SetEnabled(true);
        Gui::TrayIcon tray{[] { return 0; }, quickConnect};
        QSignalSpy opened{&tray, &Gui::TrayIcon::ShowMainWindowRequested};
        auto *icon = tray.findChild<QSystemTrayIcon *>();
        QVERIFY(icon != nullptr);
        icon->activated(QSystemTrayIcon::Trigger);
        auto *card = tray.findChild<QWidget *>("connectionNotification");
        QVERIFY(card != nullptr);
        QVERIFY(card->isVisible());
        QCOMPARE(opened.count(), 0);
        icon->activated(QSystemTrayIcon::DoubleClick);
        QCOMPARE(opened.count(), 0);
        quickConnect.SetEnabled(false);
        icon->activated(QSystemTrayIcon::Trigger);
        QCOMPARE(opened.count(), 1);
    }

    void SettingsDescribeConnectionAndBatterySingleClickBehavior()
    {
        QVERIFY(Gui::Theme::LoadBundledFonts());
        Gui::Theme::ApplyApplicationTypography(QLocale{"zh_CN"});
        QTranslator translator;
        QVERIFY(translator.load(
            QLocale{"zh_CN"}, "apd", "_",
            QCoreApplication::applicationDirPath() + "/translations"));
        QVERIFY(QCoreApplication::installTranslator(&translator));
        Core::QuickConnect::Controller quickConnect{
            std::make_shared<Core::QuickConnect::NullBackend>()};
        Gui::SettingsWindow settings{[] { return 0; }, quickConnect};
        auto *description = settings.findChild<QLabel *>("lbDescTrayQuickConnect");
        QVERIFY(description != nullptr);
        auto *audioTitle = settings.findChild<QLabel *>("lbAudioAutoConnect");
        QVERIFY(audioTitle != nullptr);
        QCOMPARE(audioTitle->text(), QStringLiteral("音频开始播放时自动连接"));
        auto *audioDescription = settings.findChild<QLabel *>("lbDescAudioAutoConnect");
        QVERIFY(audioDescription != nullptr);
        QVERIFY(audioDescription->text().contains(QStringLiteral("至少等待 30 秒")));
        QCOMPARE(
            description->text(),
            QStringLiteral("单击托盘图标：未连接时连接选定的设备，已连接时显示电量信息。"
                           "连接成功后自动显示电量信息。"));
        settings.show();
        QVERIFY(QTest::qWaitForWindowExposed(&settings));
        auto *card = settings.findChild<QWidget *>("cardTrayQuickConnect");
        QVERIFY(card != nullptr);
        auto *scroll = settings.findChild<QScrollArea *>("pagesScrollArea");
        QVERIFY(scroll != nullptr);
        scroll->ensureWidgetVisible(card);
        QVERIFY(QDir{}.mkpath(QStringLiteral(APD_BINARY_DIR "/UiValidation")));
        QVERIFY(
            card->grab().save(QStringLiteral(APD_BINARY_DIR "/UiValidation/tray-setting-zh.png")));
        QCoreApplication::removeTranslator(&translator);
        Gui::Theme::ApplyApplicationTypography(QLocale{"en_US"});
    }

    void NotificationUsesCurrentLanguage()
    {
        QVERIFY(Gui::Theme::LoadBundledFonts());
        Gui::Theme::ApplyApplicationTypography(QLocale{"zh_CN"});
        QTranslator translator;
        QVERIFY(translator.load(
            QLocale{"zh_CN"}, "apd", "_",
            QCoreApplication::applicationDirPath() + "/translations"));
        QVERIFY(QCoreApplication::installTranslator(&translator));
        auto &theme = Gui::Theme::Manager::Instance();
        const auto originalMode = theme.CurrentMode();
        theme.SetMode(Gui::Theme::Mode::Light);
        Core::QuickConnect::Controller quickConnect{
            std::make_shared<Core::QuickConnect::NullBackend>()};
        Gui::TrayIcon tray{[] { return 0; }, quickConnect};
        quickConnect.OutcomeChanged(Core::QuickConnect::Outcome::RequestStarted, "AirPods Pro");
        auto *card = tray.findChild<QWidget *>("connectionNotification");
        QVERIFY(card != nullptr);
        QCOMPARE(
            card->findChild<QLabel *>("notificationTitle")->text(),
            translator.translate("Gui::TrayIcon", "Quick connect"));
        QCOMPARE(
            card->findChild<QLabel *>("notificationMessage")->text(),
            translator.translate("Gui::TrayIcon", "Connecting to %1...").arg("AirPods Pro"));
        VerifySmoothPopupCorners(card, "connection-notification-zh-light.png");
        theme.SetMode(Gui::Theme::Mode::Dark);
        VerifySmoothPopupCorners(card, "connection-notification-zh-dark.png");
        quickConnect.OutcomeChanged(Core::QuickConnect::Outcome::Connected, "AirPods Pro");
        QVERIFY(!card->isVisible());
        QCoreApplication::removeTranslator(&translator);
        Gui::Theme::ApplyApplicationTypography(QLocale{"en_US"});
        theme.SetMode(originalMode);
    }

    void TrayNotificationsUseOneApplicationCard()
    {
        auto &theme = Gui::Theme::Manager::Instance();
        const auto originalMode = theme.CurrentMode();
        theme.SetMode(Gui::Theme::Mode::Light);
        Core::QuickConnect::Controller quickConnect{
            std::make_shared<Core::QuickConnect::NullBackend>()};
        Gui::TrayIcon tray{[] { return 0; }, quickConnect};
        tray.ShowMessage("Quick connect", "Connecting...");
        auto *card = tray.findChild<QWidget *>("connectionNotification");
        QVERIFY(card != nullptr);
        QVERIFY(card->isVisible());
        QVERIFY(card->testAttribute(Qt::WA_ShowWithoutActivating));
        tray.ShowMessage("Quick connect", "Connected.");
        QCOMPARE(tray.findChild<QWidget *>("connectionNotification"), card);
        auto *message = card->findChild<QLabel *>("notificationMessage");
        QVERIFY(message != nullptr);
        QCOMPARE(message->text(), QStringLiteral("Connected."));
        VerifySmoothPopupCorners(card, "connection-notification-light.png");
        auto *close = card->findChild<QAbstractButton *>("notificationClose");
        QVERIFY(close != nullptr);
        QTest::mouseClick(close, Qt::LeftButton);
        QVERIFY(!card->isVisible());
        theme.SetMode(originalMode);
    }

    void NotificationCardSharesTheTitleRowWithClose()
    {
        Core::QuickConnect::Controller quickConnect{
            std::make_shared<Core::QuickConnect::NullBackend>()};
        Gui::TrayIcon tray{[] { return 0; }, quickConnect};
        tray.ShowMessage("Quick connect", "Could not connect.", QSystemTrayIcon::Warning);
        auto *card = tray.findChild<QWidget *>("connectionNotification");
        QVERIFY(card != nullptr);
        QTRY_VERIFY(card->isVisible());
        auto *title = card->findChild<QLabel *>("notificationTitle");
        auto *message = card->findChild<QLabel *>("notificationMessage");
        auto *close = card->findChild<QAbstractButton *>("notificationClose");
        QVERIFY(title != nullptr && message != nullptr && close != nullptr);

        // The title is drawn on its first line, centred on the card, level with the close button.
        const auto lineRect = [&] {
            const auto bounds = title->fontMetrics().boundingRect(
                title->contentsRect(), title->alignment() | Qt::TextWordWrap, title->text());
            const auto line = title->fontMetrics()
                                  .boundingRect(
                                      QRect{0, 0, QWIDGETSIZE_MAX, QWIDGETSIZE_MAX},
                                      Qt::TextSingleLine, title->text())
                                  .height();
            return QRect{title->mapTo(card, bounds.topLeft()), QSize{bounds.width(), line}};
        }();
        const QRect closeRect{close->mapTo(card, QPoint{}), close->size()};
        QVERIFY2(
            qAbs(lineRect.center().y() - closeRect.center().y()) <= 2,
            qPrintable(QString{"title line centre %1, close centre %2"}
                           .arg(lineRect.center().y())
                           .arg(closeRect.center().y())));
        QVERIFY2(
            qAbs(lineRect.center().x() - card->width() / 2) <= 2,
            qPrintable(QString{"title %1..%2, label %3+%4, card width %5"}
                           .arg(lineRect.left())
                           .arg(lineRect.right())
                           .arg(title->mapTo(card, QPoint{}).x())
                           .arg(title->width())
                           .arg(card->width())));
        QVERIFY(!lineRect.intersects(closeRect));
        QVERIFY(closeRect.right() < card->width() - 12);

        // The message follows the title closely, whatever its script's line height.
        const int messageTop = message->mapTo(card, QPoint{}).y();
        QVERIFY2(
            messageTop - lineRect.bottom() <= 10,
            qPrintable(QString{"title ends at %1, message starts at %2"}
                           .arg(lineRect.bottom())
                           .arg(messageTop)));

        // The card ends one margin below the message.
        const int messageBottom = message->mapTo(card, QPoint{0, message->height()}).y();
        QVERIFY2(
            card->height() - messageBottom <= 24,
            qPrintable(QString{"%1 below the message"}.arg(card->height() - messageBottom)));
        auto *activity = card->findChild<Gui::Widget::ActivityIndicator *>("notificationActivity");
        QVERIFY(activity != nullptr);
        QVERIFY(!activity->isVisible());

        const auto scale = qEnvironmentVariable("QT_SCALE_FACTOR", "system");
        VerifySmoothPopupCorners(card, QString{"connection-notification-scale%1.png"}.arg(scale));

        // While connecting, an iOS-style spinner leads the message on its first line, the pair
        // centred on the card, without making the card taller.
        const int settledHeight = card->height();
        quickConnect.OutcomeChanged(Core::QuickConnect::Outcome::RequestStarted, "AirPods Pro");
        QTRY_VERIFY(activity->isVisible());
        const auto messageText = message->fontMetrics().boundingRect(
            message->contentsRect(), message->alignment() | Qt::TextWordWrap, message->text());
        const QRect textRect{message->mapTo(card, messageText.topLeft()), messageText.size()};
        const QRect activityRect{activity->mapTo(card, QPoint{}), activity->size()};
        const int firstLine = message->fontMetrics()
                                  .boundingRect(
                                      QRect{0, 0, QWIDGETSIZE_MAX, QWIDGETSIZE_MAX},
                                      Qt::TextSingleLine, message->text())
                                  .height();
        QVERIFY2(
            activityRect.right() < textRect.left() && textRect.left() - activityRect.right() <= 8,
            qPrintable(QString{"spinner ends at %1, text starts at %2"}
                           .arg(activityRect.right())
                           .arg(textRect.left())));
        QVERIFY2(
            qAbs(activityRect.center().y() - (textRect.top() + firstLine / 2)) <= 2,
            qPrintable(QString{"spinner centre %1, first line centre %2"}
                           .arg(activityRect.center().y())
                           .arg(textRect.top() + firstLine / 2)));
        QVERIFY2(
            qAbs((activityRect.left() + textRect.right()) / 2 - card->width() / 2) <= 2,
            qPrintable(QString{"spinner and text span %1..%2 on a card %3 wide"}
                           .arg(activityRect.left())
                           .arg(textRect.right())
                           .arg(card->width())));
        QVERIFY2(
            card->height() <= settledHeight + 2,
            qPrintable(QString{"%1 tall while connecting, %2 otherwise"}
                           .arg(card->height())
                           .arg(settledHeight)));
        const int head = activity->HeadSpoke();
        QTRY_VERIFY_WITH_TIMEOUT(activity->HeadSpoke() != head, 1000);
        VerifySmoothPopupCorners(
            card, QString{"connection-notification-pending-scale%1.png"}.arg(scale));

        // A name too long to share the first line wraps below it and is wider than it. The
        // spinner still leads the first line rather than the wider block.
        QString longName;
        while (message->fontMetrics().horizontalAdvance(longName) < 200) {
            longName += 'W';
        }
        quickConnect.OutcomeChanged(Core::QuickConnect::Outcome::RequestStarted, longName);
        QTRY_VERIFY(message->text().contains(longName));
        QTextLayout wrapped{message->text(), message->font()};
        QTextOption wrapOption;
        wrapOption.setWrapMode(QTextOption::WordWrap);
        wrapped.setTextOption(wrapOption);
        wrapped.beginLayout();
        QList<qreal> lineWidths;
        for (auto line = wrapped.createLine(); line.isValid(); line = wrapped.createLine()) {
            line.setLineWidth(message->contentsRect().width());
            lineWidths.append(line.naturalTextWidth());
        }
        wrapped.endLayout();
        QVERIFY2(lineWidths.size() >= 2, qPrintable(message->text()));
        QVERIFY(lineWidths.at(0) + 40 < lineWidths.at(1));
        const int firstLineLeft =
            message->mapTo(card, message->contentsRect().topLeft()).x() +
            qRound((message->contentsRect().width() - lineWidths.at(0)) / 2.0);
        const int wrappedActivityRight = activity->mapTo(card, QPoint{}).x() + activity->width();
        QVERIFY2(
            wrappedActivityRight <= firstLineLeft && firstLineLeft - wrappedActivityRight <= 8,
            qPrintable(QString{"spinner ends at %1, first line starts at %2"}
                           .arg(wrappedActivityRight)
                           .arg(firstLineLeft)));
    }

    void QuickConnectCardTracksProgressAndResult()
    {
        Core::QuickConnect::Controller quickConnect{
            std::make_shared<Core::QuickConnect::NullBackend>()};
        Gui::TrayIcon tray{[] { return 0; }, quickConnect};
        QSignalSpy opened{&tray, &Gui::TrayIcon::ShowMainWindowRequested};
        quickConnect.OutcomeChanged(Core::QuickConnect::Outcome::RequestStarted, "AirPods");
        auto *card = tray.findChild<QWidget *>("connectionNotification");
        QVERIFY(card != nullptr);
        QVERIFY(card->isVisible());
        auto *activity = card->findChild<Gui::Widget::ActivityIndicator *>("notificationActivity");
        QVERIFY(activity != nullptr);
        QVERIFY(activity->isVisible());
        // The old success timer must not dismiss a newly started connection.
        quickConnect.OutcomeChanged(Core::QuickConnect::Outcome::Connected, "AirPods");
        quickConnect.OutcomeChanged(Core::QuickConnect::Outcome::RequestStarted, "AirPods");
        QTest::qWait(3700);
        QVERIFY(card->isVisible());
        quickConnect.OutcomeChanged(Core::QuickConnect::Outcome::Connected, "AirPods");
        QVERIFY(!card->isVisible());
        QCOMPARE(opened.count(), 2);
    }

    void NotificationAvoidsBatteryCardAndSupportsDarkTheme()
    {
        auto &theme = Gui::Theme::Manager::Instance();
        const auto originalMode = theme.CurrentMode();
        Core::QuickConnect::Controller quickConnect{
            std::make_shared<Core::QuickConnect::NullBackend>()};
        Gui::TrayIcon tray{[] { return 0; }, quickConnect};
        Gui::MainWindow battery;
        tray.ShowMessage("Quick connect", "Connected.");
        auto *card = tray.findChild<QWidget *>("connectionNotification");
        QVERIFY(card != nullptr);
        battery.Show();
        QTest::qWait(700);
        QVERIFY(!card->frameGeometry().intersects(battery.frameGeometry()));
        theme.SetMode(Gui::Theme::Mode::Dark);
        tray.ShowMessage("Quick connect", "Could not connect.", QSystemTrayIcon::Warning);
        VerifySmoothPopupCorners(card, "connection-notification-dark.png");
        QTest::qWait(3700);
        QVERIFY(card->isVisible());
        theme.SetMode(originalMode);
    }

    void MainWindowRendersAirPods5()
    {
        Core::AirPods::State state;
        state.model = Core::AirPods::Model::AirPods_5;
        state.displayName = QStringLiteral("AirPods 5");
        state.pods.left.battery = 80;
        state.pods.right.battery = 70;
        state.caseBox.battery = 50;

        auto &theme = Gui::Theme::Manager::Instance();
        const auto originalMode = theme.CurrentMode();
        const auto outputDir = QStringLiteral(APD_BINARY_DIR "/UiValidation");
        QVERIFY(QDir{}.mkpath(outputDir));
        const auto scale = qEnvironmentVariable("QT_SCALE_FACTOR", "system");

        for (const auto mode : {Gui::Theme::Mode::Light, Gui::Theme::Mode::Dark}) {
            theme.SetMode(mode);
            Gui::MainWindow window;
            window.UpdateState(state);
            window.Show();
            QVERIFY(QTest::qWaitForWindowExposed(&window));

            auto *label = window.findChild<QLabel *>("deviceLabel");
            auto *animation = window.findChild<Gui::Widget::AnimationView *>();
            QVERIFY(label != nullptr);
            QVERIFY(animation != nullptr);
            QCOMPARE(label->text(), state.displayName);
            QTRY_VERIFY(animation->isVisible());
            QCOMPARE(animation->width(), animation->height() * 2);

            const auto animationImage = animation->grab().toImage();
            int visiblePixels = 0;
            for (int y = 0; y < animationImage.height(); y += 2) {
                for (int x = 0; x < animationImage.width(); x += 2) {
                    visiblePixels += qAlpha(animationImage.pixel(x, y)) != 0;
                }
            }
            QVERIFY(visiblePixels > 100);

            const auto suffix =
                QString{"airpods-5-%1-scale%2.png"}.arg(theme.IsDark() ? "dark" : "light", scale);
            QVERIFY(window.grab().save(outputDir + '/' + suffix));
            window.close();
        }
        theme.SetMode(originalMode);
    }

    void MainWindowLaysOutHeaderLikeIOS()
    {
        // Proportions measured from the iOS sheet, scaled to the popup's 320 px width: a 24 px
        // close button centred 35 px from the top and right edges, and a centred title whose
        // first line sits 42 px from the top; a name too long for one line wraps onto a second.
        Gui::MainWindow window;
        auto *label = window.findChild<QLabel *>("deviceLabel");
        auto *close = window.findChild<QWidget *>("closeContainer");
        auto *animation = window.findChild<QWidget *>("animationContainer");
        QVERIFY(label != nullptr && close != nullptr && animation != nullptr);
        window.Show();
        QTRY_VERIFY(window.isVisible());

        const auto scale = qEnvironmentVariable("QT_SCALE_FACTOR", "system");
        for (const auto &name :
             {QStringLiteral("AirPods 5"), QStringLiteral("湊あくあ 的 AirPods"),
              QStringLiteral("Kashionz's AirPods Pro")})
        {
            Core::AirPods::State state;
            state.model = Core::AirPods::Model::AirPods_5;
            state.displayName = name;
            window.UpdateState(state);

            // Measured like the popup does: CJK names use a taller fallback font.
            const int lineHeight =
                label->fontMetrics()
                    .boundingRect(
                        QRect{0, 0, QWIDGETSIZE_MAX, QWIDGETSIZE_MAX}, Qt::TextSingleLine, name)
                    .height();
            const qreal firstLineCentre = label->y() + lineHeight / 2.0;
            QVERIFY2(
                std::abs(firstLineCentre - 42) <= 1,
                qPrintable(QString{"%1: first line at %2"}.arg(name).arg(firstLineCentre)));
            const QRectF closeRect = close->geometry();
            QCOMPARE(closeRect.size(), QSizeF(24, 24));
            QCOMPARE(closeRect.center(), QPointF(window.width() - 35, 35));
            // Centred on the window and clear of the close button.
            QVERIFY(std::abs(label->geometry().center().x() + 0.5 - window.width() / 2.0) <= 1);
            QVERIFY(label->geometry().right() < close->geometry().left());
            // Room between the title and the device, as on iOS, even for a two-line title.
            QVERIFY2(
                animation->geometry().top() - label->geometry().bottom() >= 20,
                qPrintable(QString{"%1: title ends at %2, picture starts at %3"}
                               .arg(name)
                               .arg(label->geometry().bottom())
                               .arg(animation->geometry().top())));
            // The whole name is shown, on one or two lines.
            QCOMPARE(label->text(), name);
            QVERIFY2(label->height() < lineHeight * 5 / 2, qPrintable(name));
            QVERIFY2(label->font().pointSize() == 17, qPrintable(name));
            QCOMPARE(label->font().weight(), QFont::Bold);

            VerifySmoothPopupCorners(
                &window, QString{"main-window-title-%1-scale%2.png"}.arg(name.size()).arg(scale));
        }

        // The name from the iOS screenshot wraps exactly as it does there.
        Core::AirPods::State state;
        state.displayName = QStringLiteral("湊あくあ 的 AirPods");
        window.UpdateState(state);
        QVERIFY(label->height() > label->fontMetrics().height() * 3 / 2);

        // The popup is created at startup and usually gets its state before it is first shown;
        // the style sheet polish on that first show must not undo the title's font, and neither
        // may a theme change afterwards.
        auto &theme = Gui::Theme::Manager::Instance();
        const auto originalMode = theme.CurrentMode();
        Gui::MainWindow fresh;
        auto *freshLabel = fresh.findChild<QLabel *>("deviceLabel");
        fresh.UpdateState(state);
        // Windows switches theme while the popup has not been shown yet.
        theme.SetMode(theme.IsDark() ? Gui::Theme::Mode::Light : Gui::Theme::Mode::Dark);
        QCoreApplication::processEvents();
        fresh.Show();
        QTRY_VERIFY(fresh.isVisible());
        QCOMPARE(freshLabel->font().pointSize(), 17);
        QCOMPARE(freshLabel->font().weight(), QFont::Bold);
        QCOMPARE(freshLabel->geometry(), label->geometry());
        theme.SetMode(theme.IsDark() ? Gui::Theme::Mode::Light : Gui::Theme::Mode::Dark);
        QCoreApplication::processEvents();
        QCOMPARE(freshLabel->font().pointSize(), 17);
        QCOMPARE(freshLabel->geometry(), label->geometry());
        theme.SetMode(originalMode);
    }

    void MainWindowElidesLongDeviceNames()
    {
        Gui::MainWindow window;
        auto *label = window.findChild<QLabel *>("deviceLabel");
        QVERIFY(label != nullptr);
        QCOMPARE(label->textFormat(), Qt::PlainText);

        Core::AirPods::State state;
        state.model = Core::AirPods::Model::AirPods_4;
        state.displayName = QStringLiteral("AirPods 4");
        window.UpdateState(state);
        QCOMPARE(label->text(), state.displayName);
        QCOMPARE(label->font().pointSize(), 17);
        QCOMPARE(label->toolTip(), QString{});
        QCOMPARE(label->accessibleName(), state.displayName);

        state.displayName =
            QStringLiteral("結城さくな專用的超級無敵特別限定版 AirPods Pro 第二世代");
        window.UpdateState(state);
        QCOMPARE(label->font().pointSize(), 12);
        QVERIFY(label->text() != state.displayName);
        QVERIFY(label->text().contains(QChar{0x2026}));
        QVERIFY(!label->text().startsWith(QChar{0x2026}));
        QVERIFY(!label->text().endsWith(QChar{0x2026}));
        QVERIFY(
            label->fontMetrics().horizontalAdvance(label->text()) <= label->contentsRect().width());
        QCOMPARE(label->toolTip(), state.displayName);
        QCOMPARE(label->accessibleName(), state.displayName);

        const auto scale = qEnvironmentVariable("QT_SCALE_FACTOR", "system");
        VerifySmoothPopupCorners(
            &window, QString{"main-window-long-device-name-scale%1.png"}.arg(scale));
    }

    void MainWindowStaysWhileLidIsOpen()
    {
        Gui::MainWindow window;
        auto *autoHide = window.findChild<QTimer *>("autoHideTimer");
        auto *lidSafety = window.findChild<QTimer *>("lidSafetyTimer");
        QVERIFY(autoHide != nullptr);
        QVERIFY(lidSafety != nullptr);

        Core::AirPods::State state;
        state.model = Core::AirPods::Model::AirPods_Pro_2;
        state.displayName = QStringLiteral("AirPods Pro");
        state.pods.left.battery = Core::AirPods::Battery{90};
        state.pods.right.battery = Core::AirPods::Battery{90};
        state.caseBox.battery = Core::AirPods::Battery{80};
        state.caseBox.isBothPodsInCase = true;
        state.caseBox.isLidOpened = true;
        window.UpdateState(state);
        window.Show();
        QTRY_VERIFY(window.isVisible());

        // Lid open: no 10 s auto-hide, only the safety cap.
        QVERIFY(!autoHide->isActive());
        QVERIFY(lidSafety->isActive());

        // Pods taken out (one, then both): the case is still open, the popup stays.
        state.pods.right.isInEar = true;
        state.caseBox.isBothPodsInCase = false;
        state.caseBox.isLidOpened = false;
        window.UpdateState(state);
        QVERIFY(!autoHide->isActive());
        QVERIFY(lidSafety->isActive());
        state.pods.left.isInEar = true;
        window.UpdateState(state);
        QVERIFY(!autoHide->isActive());

        // Pods back in and the lid closed: back to the usual auto-hide.
        state.pods.left.isInEar = state.pods.right.isInEar = false;
        state.caseBox.isBothPodsInCase = true;
        state.caseBox.isLidOpened = false;
        window.UpdateState(state);
        QVERIFY(autoHide->isActive());
        QVERIFY(!lidSafety->isActive());

        // Disconnect while the lid was open also releases the popup.
        state.caseBox.isLidOpened = true;
        window.UpdateState(state);
        QVERIFY(!autoHide->isActive());
        window.Disconnect();
        QVERIFY(autoHide->isActive());
        QVERIFY(!lidSafety->isActive());

        // While the user has the popup activated, a lid change starts no timer.
        emit qApp->applicationStateChanged(Qt::ApplicationActive);
        QVERIFY(!autoHide->isActive());
        state.caseBox.isLidOpened = true;
        window.UpdateState(state);
        QVERIFY(!autoHide->isActive());
        QVERIFY(!lidSafety->isActive());
        state.caseBox.isLidOpened = false;
        window.UpdateState(state);
        QVERIFY(!autoHide->isActive());
        QVERIFY(!lidSafety->isActive());
        emit qApp->applicationStateChanged(Qt::ApplicationInactive);
        QVERIFY(autoHide->isActive());
    }

    void MainWindowDissolvesTheBatteryRow()
    {
        Gui::MainWindow window;
        auto *overlay = window.findChild<Gui::Widget::FadeOverlay *>();
        QVERIFY(overlay != nullptr);

        Core::AirPods::State state;
        state.model = Core::AirPods::Model::AirPods_Pro_2_USB_C;
        state.displayName = QStringLiteral("AirPods Pro");
        state.pods.left.battery = Core::AirPods::Battery{90};
        state.pods.right.battery = Core::AirPods::Battery{90};
        state.pods.left.isInCase = state.pods.right.isInCase = true;
        state.caseBox.isBothPodsInCase = true;
        state.caseBox.battery = Core::AirPods::Battery{80};
        window.UpdateState(state);
        window.Show();
        QTRY_VERIFY(window.isVisible());
        QVERIFY(!overlay->IsRunning());

        // One pod out: rings split, the row dissolves from the old look.
        state.pods.right.isInCase = false;
        state.caseBox.isBothPodsInCase = false;
        window.UpdateState(state);
        QVERIFY(overlay->IsRunning());
        QVERIFY(overlay->isVisible());
        QTRY_VERIFY(!overlay->IsRunning());
        QVERIFY(overlay->isHidden());
    }

    void MainWindowShowsAStillWithOnePodOut()
    {
        // Like iOS: the turntable plays while the pods are together. With one pod taken out the
        // popup shows the still render, and the whole scene fades out and back in around the
        // switch.
        Gui::MainWindow window;
        auto *animation = window.findChild<Gui::Widget::AnimationView *>();
        QVERIFY(animation != nullptr);
        QSignalSpy frames{animation, &Gui::Widget::AnimationView::FramePresented};

        Core::AirPods::State state;
        state.model = Core::AirPods::Model::AirPods_5;
        state.displayName = QStringLiteral("AirPods 5");
        state.pods.left.battery = Core::AirPods::Battery{80};
        state.pods.right.battery = Core::AirPods::Battery{70};
        state.caseBox.battery = Core::AirPods::Battery{90};
        state.pods.left.isInCase = state.pods.right.isInCase = true;
        state.caseBox.isBothPodsInCase = true;
        window.UpdateState(state);
        window.Show();
        QTRY_VERIFY(window.isVisible());

        const auto turns = [&] {
            QTRY_VERIFY(animation->isVisible());
            const int before = frames.count();
            QTRY_VERIFY_WITH_TIMEOUT(frames.count() >= before + 10, 5000);
            QVERIFY(animation->IsShowingVideo());
        };
        const auto drawsSomething = [&] {
            const QImage grab = animation->grab().toImage();
            const QRgb first = grab.pixel(0, 0);
            for (int y = 0; y < grab.height(); ++y) {
                for (int x = 0; x < grab.width(); ++x) {
                    if (grab.pixel(x, y) != first) {
                        return true;
                    }
                }
            }
            return false;
        };
        turns();
        QCOMPARE(animation->Opacity(), 1.0);

        // One pod out. The video keeps playing while it fades out, then the still fades in.
        state.pods.right.isInCase = false;
        state.caseBox.isBothPodsInCase = false;
        window.UpdateState(state);
        QVERIFY(animation->IsShowingVideo());
        QTRY_VERIFY(animation->Opacity() < 1.0);
        QTRY_VERIFY(!animation->IsShowingVideo());
        // Another update while the still fades in (a battery step, an in-ear bit) must not send
        // it back out: it keeps coming in.
        QTRY_VERIFY(animation->Opacity() > 0.2);
        QVERIFY(animation->Opacity() < 1.0);
        state.pods.right.battery = Core::AirPods::Battery{60};
        window.UpdateState(state);
        qreal arriving = animation->Opacity();
        for (int i = 0; i < 300 && arriving < 1.0; ++i) {
            QTest::qWait(10);
            const qreal now = animation->Opacity();
            QVERIFY2(
                now >= arriving,
                qPrintable(QString{"the still went from %1 back to %2"}.arg(arriving).arg(now)));
            arriving = now;
        }
        QCOMPARE(animation->Opacity(), 1.0);
        QVERIFY(!animation->IsShowingVideo());
        QVERIFY(animation->isVisible());
        QVERIFY(drawsSomething());
        const int stillFrames = frames.count();
        QTest::qWait(500);
        QCOMPARE(frames.count(), stillFrames);

        // A battery change alone leaves the still where it is.
        state.pods.left.battery = Core::AirPods::Battery{70};
        window.UpdateState(state);
        QTest::qWait(100);
        QCOMPARE(animation->Opacity(), 1.0);
        QVERIFY(!animation->IsShowingVideo());

        // Both out: the turntable comes back the same way.
        state.pods.left.isInCase = false;
        window.UpdateState(state);
        QVERIFY(!animation->IsShowingVideo());
        QTRY_VERIFY(animation->Opacity() < 1.0);
        QTRY_VERIFY(animation->IsShowingVideo());
        QTRY_COMPARE(animation->Opacity(), 1.0);
        turns();

        // A pod going back in while the video is still fading out, then out again: the video
        // that was leaving fades back in instead of being swapped.
        state.pods.left.isInCase = true;
        window.UpdateState(state);
        QTRY_VERIFY(animation->Opacity() < 1.0);
        QVERIFY(animation->IsShowingVideo());
        state.pods.left.isInCase = false;
        window.UpdateState(state);
        qreal lowest = animation->Opacity();
        for (int i = 0; i < 300 && animation->Opacity() < 1.0; ++i) {
            QTest::qWait(10);
            lowest = (std::min)(lowest, animation->Opacity());
        }
        QCOMPARE(animation->Opacity(), 1.0);
        QVERIFY2(lowest > 0.0, "the video faded all the way out before coming back");
        QVERIFY(animation->IsShowingVideo());

        // Opened with one pod already out, the popup starts on the still.
        window.close();
        QTRY_VERIFY(!window.isVisible());
        state.pods.left.isInCase = true;
        window.UpdateState(state);
        window.Show();
        QTRY_VERIFY(window.isVisible());
        QVERIFY(animation->isVisible());
        QCOMPARE(animation->Opacity(), 1.0);
        QTest::qWait(500);
        QVERIFY(!animation->IsShowingVideo());
        QVERIFY(drawsSomething());
    }

    void MainWindowTitleFollowsThemeChanges()
    {
        // Windows can switch between light and dark while the app runs (a scheduled switch, or
        // the appearance setting); the popup title must follow like the rest of the popup. The
        // popup is created at startup and may not be shown until long after such a switch.
        auto &theme = Gui::Theme::Manager::Instance();
        const auto originalMode = theme.CurrentMode();
        for (const bool shownBeforeSwitch : {true, false}) {
            for (const auto [from, to] :
                 {std::pair{Gui::Theme::Mode::Dark, Gui::Theme::Mode::Light},
                  std::pair{Gui::Theme::Mode::Light, Gui::Theme::Mode::Dark}})
            {
                theme.SetMode(from);
                Gui::MainWindow window;
                Core::AirPods::State state;
                state.model = Core::AirPods::Model::AirPods_5;
                state.displayName = QStringLiteral("AirPods 5");
                window.UpdateState(state);
                if (shownBeforeSwitch) {
                    window.Show();
                    QTRY_VERIFY(window.isVisible());
                }
                theme.SetMode(to);
                QCoreApplication::processEvents();
                if (!shownBeforeSwitch) {
                    window.Show();
                    QTRY_VERIFY(window.isVisible());
                }

                auto *label = window.findChild<QLabel *>("deviceLabel");
                const auto expected = theme.Colors().mainText;
                QVERIFY2(
                    label->palette().color(QPalette::WindowText) == expected,
                    qPrintable(QString{"shown first %1: palette %2 vs %3"}
                                   .arg(shownBeforeSwitch)
                                   .arg(label->palette().color(QPalette::WindowText).name())
                                   .arg(expected.name())));

                // The darkest (light theme) or brightest (dark theme) glyph pixel is the text
                // colour.
                const auto image = window.grab(label->geometry()).toImage();
                int extreme = theme.IsDark() ? 0 : 255;
                for (int y = 0; y < image.height(); ++y) {
                    for (int x = 0; x < image.width(); ++x) {
                        const int gray = qGray(image.pixel(x, y));
                        extreme =
                            theme.IsDark() ? (std::max)(extreme, gray) : (std::min)(extreme, gray);
                    }
                }
                QVERIFY2(
                    std::abs(extreme - qGray(expected.rgb())) <= 40,
                    qPrintable(QString{"shown first %1: title %2 vs expected %3"}
                                   .arg(shownBeforeSwitch)
                                   .arg(extreme)
                                   .arg(qGray(expected.rgb()))));
                window.close();
            }
        }
        theme.SetMode(originalMode);
    }

    void MainWindowShowsTheHeadsetAtFullSize()
    {
        auto &theme = Gui::Theme::Manager::Instance();
        const auto originalMode = theme.CurrentMode();
        for (const auto mode : {Gui::Theme::Mode::Light, Gui::Theme::Mode::Dark}) {
            theme.SetMode(mode);
            const QString themeName = mode == Gui::Theme::Mode::Light ? "light" : "dark";

            // The headset fills most of the picture's height, like the earbuds and their case do.
            Core::AirPods::State state;
            state.model = Core::AirPods::Model::AirPods_Max;
            state.displayName = QStringLiteral("AirPods Max");
            state.pods.left.battery = Core::AirPods::Battery{80};
            Gui::MainWindow window;
            auto *animation = window.findChild<Gui::Widget::AnimationView *>();
            QSignalSpy frames{animation, &Gui::Widget::AnimationView::FramePresented};
            window.UpdateState(state);
            window.Show();
            QTRY_VERIFY(window.isVisible());
            QTRY_VERIFY_WITH_TIMEOUT(frames.count() >= 10, 5000);

            // The keyed-out corners show the surface the popup paints behind the picture. It is
            // not the palette's window colour in every theme, and decoding can move it a level.
            const auto image = animation->grab().toImage();
            const QRgb surface = image.pixel(0, 0);
            const auto isHeadset = [surface](QRgb pixel) {
                return qAlpha(pixel) > 16 && (std::max)(
                                                 {std::abs(qRed(pixel) - qRed(surface)),
                                                  std::abs(qGreen(pixel) - qGreen(surface)),
                                                  std::abs(qBlue(pixel) - qBlue(surface))}) > 8;
            };
            int top = image.height(), bottom = -1;
            for (int y = 0; y < image.height(); ++y) {
                for (int x = 0; x < image.width(); ++x) {
                    if (isHeadset(image.pixel(x, y))) {
                        top = (std::min)(top, y);
                        bottom = (std::max)(bottom, y);
                        break;
                    }
                }
            }
            QVERIFY2(bottom >= top, qPrintable(themeName));
            QVERIFY2(
                bottom - top + 1 >= image.height() * 0.75, qPrintable(QString{"%1: %2 of %3"}
                                                                          .arg(themeName)
                                                                          .arg(bottom - top + 1)
                                                                          .arg(image.height())));

            // ...but stops well above its battery ring, as on iOS.
            Gui::Widget::Battery *ring = nullptr;
            for (auto *candidate : window.findChildren<Gui::Widget::Battery *>()) {
                if (candidate->isVisibleTo(&window)) {
                    ring = candidate;
                }
            }
            QVERIFY(ring != nullptr);
            // The grab is in device pixels; the widget geometry is in logical ones.
            const qreal headsetBottom =
                animation->mapTo(&window, QPointF{0.0, (bottom + 1) / image.devicePixelRatio()})
                    .y();
            const int ringTop = ring->mapTo(&window, QPoint{}).y();
            QVERIFY2(
                ringTop - headsetBottom >= 12,
                qPrintable(QString{"%1: headset ends at %2, ring starts at %3"}
                               .arg(themeName)
                               .arg(headsetBottom)
                               .arg(ringTop)));

            const auto scale = qEnvironmentVariable("QT_SCALE_FACTOR", "system");
            VerifySmoothPopupCorners(
                &window, QString{"main-window-airpods-max-%1-scale%2.png"}.arg(themeName, scale));
        }
        theme.SetMode(originalMode);
    }

    void MainWindowCentresRingsUnderTheDevice()
    {
        for (auto model : magic_enum::enum_values<Core::AirPods::Model>()) {
            if (model == Core::AirPods::Model::Unknown || model == Core::AirPods::Model::_Max) {
                continue;
            }
            const auto presentation = Gui::GetAnimationPresentation(model);

            Core::AirPods::State state;
            state.model = model;
            state.displayName = QStringLiteral("AirPods");
            state.pods.left.battery = Core::AirPods::Battery{80};
            state.pods.right.battery = Core::AirPods::Battery{60};
            state.caseBox.battery = Core::AirPods::Battery{90};
            // Both pods out with different levels: the turntable plays, and both pod rings and
            // the case ring are shown where they apply.
            state.pods.left.isInCase = false;
            state.pods.right.isInCase = false;

            Gui::MainWindow window;
            window.UpdateState(state);
            window.Show();
            QTRY_VERIFY(window.isVisible());
            auto *animation = window.findChild<Gui::Widget::AnimationView *>();
            QTRY_VERIFY(animation->isVisible());
            QCoreApplication::processEvents();

            const QRect view{animation->mapTo(&window, QPoint{}), animation->size()};
            const auto expected = [&](qreal fraction) {
                return view.x() + fraction * view.width();
            };
            const auto centreOf = [&](Gui::Widget::Battery *ring) {
                return ring->mapTo(&window, ring->rect().center()).x() + 0.5;
            };

            QList<Gui::Widget::Battery *> pods;
            Gui::Widget::Battery *caseRing = nullptr;
            for (auto *ring : window.findChildren<Gui::Widget::Battery *>()) {
                if (!ring->isVisibleTo(&window)) {
                    continue;
                }
                if (ring->getBadge() == Gui::Widget::Battery::Badge::Case) {
                    caseRing = ring;
                }
                else {
                    pods.append(ring);
                }
            }
            const auto name = Helper::ToString(model);
            QVERIFY2(!pods.isEmpty(), qPrintable(name));
            qreal podsCentre = 0;
            for (auto *ring : pods) {
                podsCentre += centreOf(ring);
            }
            podsCentre /= pods.size();
            QVERIFY2(
                std::abs(podsCentre - expected(presentation.podsCenter)) <= 3,
                qPrintable(QString{"%1 pods %2 vs %3"}
                               .arg(name)
                               .arg(podsCentre)
                               .arg(expected(presentation.podsCenter))));

            if (presentation.caseCenter.has_value()) {
                QVERIFY2(caseRing != nullptr, qPrintable(name));
                QVERIFY2(
                    std::abs(centreOf(caseRing) - expected(*presentation.caseCenter)) <= 3,
                    qPrintable(QString{"%1 case %2 vs %3"}
                                   .arg(name)
                                   .arg(centreOf(caseRing))
                                   .arg(expected(*presentation.caseCenter))));
                // The rows never run into each other.
                for (auto *ring : pods) {
                    QVERIFY2(
                        ring->mapTo(&window, ring->rect().topRight()).x() <
                            caseRing->mapTo(&window, caseRing->rect().topLeft()).x() +
                                caseRing->width() / 2,
                        qPrintable(name));
                }
            }
            else {
                // A headset or a neckband: no case ring, and the rings sit under the centred
                // device; a headset has just one.
                QVERIFY2(caseRing == nullptr, qPrintable(name));
                if (Core::AirPods::HasSingleBattery(model)) {
                    QCOMPARE(pods.size(), qsizetype{1});
                }
                QVERIFY2(std::abs(podsCentre - window.width() / 2.0) <= 3, qPrintable(name));
            }
        }
    }

    void MainWindowPlacesRingsUnderTheStill()
    {
        // With one pod out the popup shows the pods and the case side by side, as iOS does,
        // and each ring sits under the object it belongs to.
        QVERIFY(QDir{}.mkpath(QStringLiteral(APD_BINARY_DIR "/UiValidation")));
        for (auto model : magic_enum::enum_values<Core::AirPods::Model>()) {
            if (model == Core::AirPods::Model::Unknown || model == Core::AirPods::Model::_Max ||
                !Core::AirPods::HasChargingCase(model))
            {
                continue;
            }
            const auto name = Helper::ToString(model);
            const auto presentation = Gui::GetAnimationPresentation(model);
            const auto still = Gui::Widget::LoadDeviceStill(presentation.StillDirectory());
            QVERIFY2(still.has_value(), qPrintable(name));
            QVERIFY(still->leftCenter < still->rightCenter);
            QVERIFY(still->rightCenter < still->caseCenter);

            Core::AirPods::State state;
            state.model = model;
            state.displayName = name;
            state.pods.left.battery = Core::AirPods::Battery{40};
            state.pods.left.isCharging = true;
            state.pods.right.battery = Core::AirPods::Battery{30};
            state.caseBox.battery = Core::AirPods::Battery{90};
            state.pods.left.isInCase = true;
            state.pods.right.isInCase = false;

            Gui::MainWindow window;
            window.UpdateState(state);
            window.Show();
            QTRY_VERIFY(window.isVisible());
            auto *animation = window.findChild<Gui::Widget::AnimationView *>();
            QTRY_VERIFY(animation->isVisible());
            QCoreApplication::processEvents();
            QVERIFY2(!animation->IsShowingVideo(), qPrintable(name));

            // The view takes the still's proportions and stays inside the popup.
            const QRect view{animation->mapTo(&window, QPoint{}), animation->size()};
            QVERIFY2(view.left() >= 0 && view.right() < window.width(), qPrintable(name));
            QVERIFY2(
                std::abs(
                    view.width() -
                    view.height() * still->image.width() / qreal(still->image.height())) <= 1,
                qPrintable(name));
            QVERIFY2(
                std::abs(view.center().x() + 0.5 - window.width() / 2.0) <= 1, qPrintable(name));

            const auto centreOf = [&](Gui::Widget::Battery *ring) {
                return ring->mapTo(&window, ring->rect().center()).x() + 0.5;
            };
            for (auto *ring : window.findChildren<Gui::Widget::Battery *>()) {
                QVERIFY2(ring->isVisibleTo(&window), qPrintable(name));
                qreal fraction = still->caseCenter;
                if (ring->getBadge() == Gui::Widget::Battery::Badge::Left) {
                    fraction = still->leftCenter;
                }
                else if (ring->getBadge() == Gui::Widget::Battery::Badge::Right) {
                    fraction = still->rightCenter;
                }
                const qreal expected = view.x() + fraction * view.width();
                QVERIFY2(
                    std::abs(centreOf(ring) - expected) <= 2,
                    qPrintable(QString{"%1 ring %2 at %3, its object at %4"}
                                   .arg(name)
                                   .arg(static_cast<int>(ring->getBadge()))
                                   .arg(centreOf(ring))
                                   .arg(expected)));
            }
            QVERIFY(window.grab().save(QString{APD_BINARY_DIR "/UiValidation/still-%1.png"}.arg(
                QString{magic_enum::enum_name(model).data()})));
        }
    }

    void MainWindowRendersBatteryRings()
    {
        Gui::MainWindow window;
        auto rings = window.findChildren<Gui::Widget::Battery *>();
        QCOMPARE(rings.size(), 3);
        for (auto *ring : rings) {
            QCOMPARE(ring->getShape(), Gui::Widget::Battery::Shape::Ring);
        }

        Core::AirPods::State state;
        state.model = Core::AirPods::Model::AirPods_Pro_2_USB_C;
        state.displayName = QStringLiteral("AirPods Pro");
        state.pods.left.battery = Core::AirPods::Battery{98};
        state.pods.right.battery = Core::AirPods::Battery{15};
        state.pods.right.isCharging = true;
        state.caseBox.battery = Core::AirPods::Battery{100};
        state.caseBox.isCharging = true;
        state.caseBox.isBothPodsInCase = true;
        state.pods.left.isInCase = state.pods.right.isInCase = true;
        state.caseBox.isLidOpened = true;
        window.UpdateState(state);

        // Ring plus label fit the popup's 51 px battery row; the rest of the layout is untouched.
        for (auto *ring : rings) {
            QVERIFY(ring->height() <= 51);
        }
        // Both pods in the case: one merged pods ring and the case ring, neither labelled.
        int visible = 0;
        for (auto *ring : rings) {
            if (ring->isVisibleTo(&window)) {
                ++visible;
                QCOMPARE(ring->getBadge(), Gui::Widget::Battery::Badge::None);
            }
        }
        QCOMPARE(visible, 2);

        const auto scale = qEnvironmentVariable("QT_SCALE_FACTOR", "system");
        VerifySmoothPopupCorners(
            &window, QString{"main-window-battery-rings-scale%1.png"}.arg(scale));
    }

    void UpdateTextHasAntialiasedEdges_data()
    {
        QTest::addColumn<QString>("localeName");
        QTest::newRow("English") << "en_US";
        QTest::newRow("Traditional Chinese") << "zh_TW";
    }

    void UpdateTextHasAntialiasedEdges()
    {
        QFETCH(QString, localeName);
        Gui::Theme::ApplyApplicationTypography(QLocale{localeName});
        auto &theme = Gui::Theme::Manager::Instance();
        const auto originalMode = theme.CurrentMode();
        Gui::UpdateWindow window{UpdateFixture()};
        window.show();
        QVERIFY(QTest::qWaitForWindowExposed(&window));
        for (const auto mode : {Gui::Theme::Mode::Light, Gui::Theme::Mode::Dark}) {
            theme.SetMode(mode);
            for (const auto *name : {"promptTitle", "rowSubtitle", "updateButton", "releaseNotes"})
            {
                const auto *widget = window.findChild<QWidget *>(name);
                QVERIFY(widget);
                const auto ratio = window.devicePixelRatioF();
                QPixmap textImage{QSize{400, 60} * ratio};
                textImage.setDevicePixelRatio(ratio);
                const bool dark = mode == Gui::Theme::Mode::Dark;
                textImage.fill(dark ? Qt::black : Qt::white);
                {
                    QPainter painter{&textImage};
                    painter.setFont(widget->font());
                    painter.setPen(dark ? Qt::white : Qt::black);
                    painter.drawText(QPoint{8, 30}, QStringLiteral("AirPodsDesktop 更新版本 2.12"));
                }
                const auto pixels = textImage.toImage();
                int intermediatePixels = 0;
                for (int y = 0; y < pixels.height(); ++y) {
                    for (int x = 0; x < pixels.width(); ++x) {
                        const auto pixel = pixels.pixel(x, y);
                        if (qRed(pixel) > 0 && qRed(pixel) < 255) {
                            ++intermediatePixels;
                        }
                    }
                }
                // Check smooth raster edges while allowing the system's ClearType rendering.
                QVERIFY2(intermediatePixels > 0, name);
            }
        }
        Gui::Theme::ApplyApplicationTypography(QLocale{"en_US"});
        theme.SetMode(originalMode);
    }

    void UpdatePromptActions()
    {
        UpdateUrlRecorder recorder;
        for (const auto *name : {"skipButton", "laterButton", "escape", "close"}) {
            Gui::UpdateWindow window{UpdateFixture()};
            window.show();
            QVERIFY(QTest::qWaitForWindowExposed(&window));
            auto *notes = window.findChild<QPlainTextEdit *>("releaseNotes");
            QVERIFY(notes->isReadOnly());
            QCOMPARE(notes->toPlainText(), UpdateFixture().changeLog);
            QTest::mouseClick(window.findChild<QPushButton *>("viewButton"), Qt::LeftButton);
            QVERIFY(window.isVisible());
            QCOMPARE(recorder.urls.last(), QUrl{UpdateFixture().url});
            if (QString{name} == "escape") {
                QTest::keyClick(&window, Qt::Key_Escape);
            }
            else if (QString{name} == "close") {
                window.close();
            }
            else {
                QTest::mouseClick(window.findChild<QPushButton *>(name), Qt::LeftButton);
            }
            const auto expected =
                QString{name} == "updateButton" ? Gui::UpdateWindow::Action::Update
                : QString{name} == "skipButton" ? Gui::UpdateWindow::Action::Skip
                                                : Gui::UpdateWindow::Action::Later;
            QCOMPARE(window.SelectedAction(), expected);
            QVERIFY(!window.isVisible());
        }
    }

    void UnsupportedUpdateOpensReleaseWithoutDownloading()
    {
        UpdateUrlRecorder recorder;
        auto info = UpdateFixture();
        info.sha256.clear();
        SimulatedDownload download;
        Gui::UpdateWindow window{info, nullptr, download.Function()};
        window.show();
        window.findChild<QPushButton *>("updateButton")->click();
        QCOMPARE(download.calls.load(), 0);
        QCOMPARE(window.Result(), Gui::UpdateWindow::Outcome::ManualDownload);
        QCOMPARE(window.SelectedAction(), Gui::UpdateWindow::Action::Update);
        QCOMPARE(recorder.urls, QList<QUrl>{QUrl{info.url}});
        QVERIFY(!window.isVisible());
    }

    void DownloadProgressAndCompletion()
    {
        SimulatedDownload download;
        Gui::UpdateWindow window{UpdateFixture(), nullptr, download.Function()};
        QCOMPARE(download.calls.load(), 0);
        QSignalSpy finished{&window, &QDialog::finished};
        window.show();
        QVERIFY(QTest::qWaitForWindowExposed(&window));
        const auto nativeWindow = window.winId();
        auto *notes = window.findChild<QPlainTextEdit *>("releaseNotes");
        const auto notesPosition = notes->mapTo(&window, QPoint{});
        const auto windowPosition = window.pos();
        QTest::mouseClick(window.findChild<QPushButton *>("updateButton"), Qt::LeftButton);
        window.StartDownload();
        QCOMPARE(window.winId(), nativeWindow);
        QCOMPARE(window.SelectedAction(), Gui::UpdateWindow::Action::Update);
        QCOMPARE(notes->mapTo(&window, QPoint{}), notesPosition);
        QCOMPARE(window.pos(), windowPosition);
        QVERIFY(QTest::qWaitForWindowExposed(&window));
        auto *bar = window.findChild<QProgressBar *>("progressBar");
        QTRY_COMPARE(download.calls.load(), 1);
        QCOMPARE(bar->maximum(), 0);
        QTest::keyClick(&window, Qt::Key_Escape);
        QVERIFY(!window.close());
        QVERIFY(window.isVisible());
        download.stage = 1;
        QTRY_COMPARE(bar->value(), 750);
        QVERIFY(window.findChild<QLabel *>("progressDetails")->text().contains("75%"));
        window.UpdateProgressSafely(quint64{1} << 32, quint64{1} << 33);
        QCOMPARE(bar->value(), 500);
        download.stage = 0;
        QTRY_COMPARE(bar->maximum(), 0);
        const auto downloadingHeight = window.height();
        download.stage = 2;
        QTRY_COMPARE(bar->value(), 1000);
        QVERIFY(!window.findChild<QPushButton *>("pushButtonDownloadManually")->isEnabled());
        QVERIFY(window.findChild<QLabel *>("hint")->isHidden());
        QVERIFY(window.height() < downloadingHeight);
        QTest::keyClick(&window, Qt::Key_Escape);
        QVERIFY(!window.close());
        QCOMPARE(bar->accessibleName(), QString{"Preparing to install..."});
        QCOMPARE(finished.count(), 0);
        QCOMPARE(window.Result(), Gui::UpdateWindow::Outcome::KeepRunning);
        download.stage = 4;
        QTRY_COMPARE(finished.count(), 1);
        QCOMPARE(window.Result(), Gui::UpdateWindow::Outcome::InstallerStarted);
        QVERIFY(!window.isVisible());
    }

    void DownloadFailureAndManualActions()
    {
        UpdateUrlRecorder recorder;
        for (const auto *action : {"closeButton", "escape", "close"}) {
            Gui::UpdateWindow window{
                UpdateFixture(), nullptr, [](const auto &, const auto &) { return false; }};
            QSignalSpy finished{&window, &QDialog::finished};
            window.StartDownload();
            window.show();
            auto *close = window.findChild<QPushButton *>("closeButton");
            QTRY_VERIFY(close->isVisible());
            QVERIFY(window.windowFlags().testFlag(Qt::WindowCloseButtonHint));
            window.activateWindow();
            QVERIFY(QTest::qWaitForWindowActive(&window));
            QCOMPARE(QApplication::focusWidget(), close);
            const auto focusedSize = close->size();
            window.findChild<QPushButton *>("viewButton")->setFocus();
            QCOMPARE(close->size(), focusedSize);
            close->setFocus();
            QCOMPARE(finished.count(), 0);
            QVERIFY(!window.findChild<QProgressBar *>("progressBar")->isVisible());
            const auto failureText = window.findChild<QLabel *>("failureDescription")->text();
            window.UpdateProgressSafely(100, 100);
            QCOMPARE(window.findChild<QLabel *>("failureDescription")->text(), failureText);
            const auto urlCount = recorder.urls.size();
            QTest::mouseClick(
                window.findChild<QPushButton *>("failedManualButton"), Qt::LeftButton);
            QCOMPARE(recorder.urls.size(), urlCount + 1);
            QVERIFY(window.isVisible());
            QCOMPARE(finished.count(), 0);
            QCOMPARE(window.Result(), Gui::UpdateWindow::Outcome::KeepRunning);
            if (QString{action} == "escape") {
                QTest::keyClick(&window, Qt::Key_Escape);
            }
            else if (QString{action} == "close") {
                window.close();
            }
            else {
                QTest::mouseClick(close, Qt::LeftButton);
            }
            QCOMPARE(finished.count(), 1);
            QCOMPARE(window.Result(), Gui::UpdateWindow::Outcome::KeepRunning);
            QCOMPARE(window.SelectedAction(), Gui::UpdateWindow::Action::Update);
        }
        SimulatedDownload download;
        Gui::UpdateWindow active{UpdateFixture(), nullptr, download.Function()};
        active.StartDownload();
        active.show();
        QVERIFY(QTest::qWaitForWindowExposed(&active));
        QTest::mouseClick(
            active.findChild<QPushButton *>("pushButtonDownloadManually"), Qt::LeftButton);
        QCOMPARE(active.Result(), Gui::UpdateWindow::Outcome::ManualDownload);
        QVERIFY(!active.isVisible());
    }

    void FailedDownloadStaysInModalLoop()
    {
        Gui::UpdateWindow window{
            UpdateFixture(), nullptr, [](const auto &, const auto &) { return false; }};
        bool failureWasVisible = false;
        bool userClosed = false;
        QTimer closeWhenFailed;
        closeWhenFailed.setInterval(10);
        connect(&closeWhenFailed, &QTimer::timeout, &window, [&] {
            auto *button = window.findChild<QPushButton *>("closeButton");
            if (button->isVisible()) {
                failureWasVisible = window.isVisible();
                userClosed = true;
                button->click();
            }
        });
        QTimer::singleShot(3000, &window, &QDialog::accept);
        closeWhenFailed.start();
        window.StartDownload();
        window.exec();
        QVERIFY(failureWasVisible);
        QVERIFY(userClosed);
        QCOMPARE(window.Result(), Gui::UpdateWindow::Outcome::KeepRunning);
    }

    void UpdateWindowsFollowLanguageAndThemeChanges()
    {
        auto &theme = Gui::Theme::Manager::Instance();
        const auto originalMode = theme.CurrentMode();
        Gui::UpdateWindow prompt{UpdateFixture()};
        Gui::UpdateWindow failure{
            UpdateFixture(), nullptr, [](const auto &, const auto &) { return false; }};
        failure.StartDownload();
        failure.show();
        QTRY_VERIFY(failure.findChild<QPushButton *>("closeButton")->isVisible());
        const auto englishTitle = failure.findChild<QLabel *>("title")->text();
        QTranslator translator;
        QVERIFY(translator.load(
            QLocale{"zh_TW"}, "apd", "_",
            QCoreApplication::applicationDirPath() + "/translations"));
        QVERIFY(QCoreApplication::installTranslator(&translator));
        QCoreApplication::processEvents();
        QCOMPARE(
            failure.findChild<QLabel *>("title")->text(),
            translator.translate("Gui::UpdateWindow", "Unable to update"));
        QCOMPARE(
            prompt.findChild<QPushButton *>("updateButton")->text(),
            translator.translate("UpdateWindow", "Update now"));
        QCOMPARE(
            prompt.findChild<QPlainTextEdit *>("releaseNotes")->toPlainText(),
            UpdateFixture().changeLog);
        theme.SetMode(Gui::Theme::Mode::Dark);
        QCOMPARE(failure.palette().color(QPalette::Window), theme.Colors().windowBackground);
        theme.SetMode(Gui::Theme::Mode::Light);
        QCOMPARE(failure.palette().color(QPalette::Window), theme.Colors().windowBackground);
        QCoreApplication::removeTranslator(&translator);
        QCoreApplication::processEvents();
        QCOMPARE(failure.findChild<QLabel *>("title")->text(), englishTitle);
        QVERIFY(failure.isVisible());
        failure.close();
        theme.SetMode(originalMode);
    }

    void UpdateWindowsRendering_data()
    {
        QTest::addColumn<bool>("dark");
        QTest::addColumn<QString>("localeName");
        for (const auto *locale : {"en_US", "zh_TW"}) {
            QTest::newRow(qPrintable(QString{locale} + "-light")) << false << locale;
            QTest::newRow(qPrintable(QString{locale} + "-dark")) << true << locale;
        }
    }

    void UpdateWindowsRendering()
    {
        QFETCH(bool, dark);
        QFETCH(QString, localeName);
        auto &theme = Gui::Theme::Manager::Instance();
        const auto originalMode = theme.CurrentMode();
        QTranslator translator;
        if (localeName == "zh_TW") {
            QVERIFY(translator.load(
                QLocale{localeName}, "apd", "_",
                QCoreApplication::applicationDirPath() + "/translations"));
            QVERIFY(QCoreApplication::installTranslator(&translator));
        }
        Gui::Theme::ApplyApplicationTypography(QLocale{localeName});
        theme.SetMode(dark ? Gui::Theme::Mode::Dark : Gui::Theme::Mode::Light);
        const auto outputDir = QStringLiteral(APD_BINARY_DIR "/UiValidation");
        QDir{}.mkpath(outputDir);
        const auto suffix = QString{"-%1-%2-scale%3.png"}.arg(
            localeName, dark ? "dark" : "light", qEnvironmentVariable("QT_SCALE_FACTOR", "1"));
        const auto verifyLayout = [](QWidget &window) {
            if (window.width() != 560) {
                return false;
            }
            for (auto *button : window.findChildren<QPushButton *>()) {
                if (button->isVisible() &&
                    (!window.rect().contains(
                         QRect{button->mapTo(&window, QPoint{}), button->size()}) ||
                     button->height() != 28 ||
                     button->width() < button->fontMetrics().horizontalAdvance(button->text()) +
                                           (button->isFlat() ? 14 : 32)))
                {
                    qWarning() << button->objectName() << button->size() << button->text()
                               << button->fontMetrics().horizontalAdvance(button->text());
                    return false;
                }
            }
            auto *status = window.findChild<QLabel *>("status");
            auto *details = window.findChild<QLabel *>("progressDetails");
            if (status->isVisible() &&
                (status->fontMetrics().horizontalAdvance(status->text()) > status->width() ||
                 details->fontMetrics().horizontalAdvance(details->text()) > details->width() ||
                 status->geometry().intersects(details->geometry())))
            {
                qWarning() << status->geometry() << details->geometry();
                return false;
            }
            return true;
        };
        auto stableInfo = UpdateFixture();
        stableInfo.isPreRelease = false;
        Gui::UpdateWindow stable{stableInfo};
        stable.show();
        QVERIFY(QTest::qWaitForWindowExposed(&stable));
        QVERIFY(stable.grab().save(outputDir + "/update-stable" + suffix));
        QVERIFY(verifyLayout(stable));
        stable.close();
        Gui::UpdateWindow prompt{UpdateFixture()};
        prompt.show();
        QVERIFY(QTest::qWaitForWindowExposed(&prompt));
        QVERIFY(verifyLayout(prompt));
        QVERIFY(prompt.grab().save(outputDir + "/update-prompt" + suffix));
        auto *notes = prompt.findChild<QPlainTextEdit *>("releaseNotes");
        prompt.activateWindow();
        QVERIFY(QTest::qWaitForWindowActive(&prompt));
        notes->setFocus();
        QTest::keyClick(notes, Qt::Key_Tab);
        QCOMPARE(QApplication::focusWidget(), prompt.findChild<QPushButton *>("viewButton"));
        prompt.close();
        auto longInfo = UpdateFixture();
        longInfo.version = QVersionNumber{20260904, 12345678, 2147483647};
        longInfo.changeLog = QString{"A long line without spaces: "} + QString(600, QChar{'X'}) +
                             QString{"\nRelease note\n"}.repeated(100);
        Gui::UpdateWindow longPrompt{longInfo};
        longPrompt.show();
        QVERIFY(QTest::qWaitForWindowExposed(&longPrompt));
        QVERIFY(verifyLayout(longPrompt));
        QTRY_VERIFY(
            longPrompt.findChild<QPlainTextEdit *>("releaseNotes")->verticalScrollBar()->maximum() >
            0);
        QVERIFY(longPrompt.grab().save(outputDir + "/update-long" + suffix));
        longPrompt.close();
        auto emptyInfo = UpdateFixture();
        emptyInfo.changeLog.clear();
        emptyInfo.isPreRelease = false;
        Gui::UpdateWindow emptyPrompt{emptyInfo};
        emptyPrompt.show();
        QVERIFY(QTest::qWaitForWindowExposed(&emptyPrompt));
        QVERIFY(
            emptyPrompt.findChild<QPlainTextEdit *>("releaseNotes")->isHidden() ||
            !emptyPrompt.findChild<QPlainTextEdit *>("releaseNotes")->isVisible());
        QVERIFY(emptyPrompt.findChild<QWidget *>("noChangeLogRow")->isVisible());
        QVERIFY(verifyLayout(emptyPrompt));
        QVERIFY(emptyPrompt.grab().save(outputDir + "/update-empty" + suffix));
        emptyPrompt.close();
        SimulatedDownload download;
        download.stage = 0;
        Gui::UpdateWindow progress{UpdateFixture(), nullptr, download.Function()};
        progress.show();
        QVERIFY(QTest::qWaitForWindowExposed(&progress));
        const auto notesPosition =
            progress.findChild<QPlainTextEdit *>("releaseNotes")->mapTo(&progress, QPoint{});
        const auto nativeWindow = progress.winId();
        progress.findChild<QPushButton *>("updateButton")->click();
        QCOMPARE(progress.winId(), nativeWindow);
        QCOMPARE(
            progress.findChild<QPlainTextEdit *>("releaseNotes")->mapTo(&progress, QPoint{}),
            notesPosition);
        QTRY_COMPARE(progress.findChild<QProgressBar *>("progressBar")->maximum(), 0);
        QVERIFY(verifyLayout(progress));
        QVERIFY(progress.grab().save(outputDir + "/update-waiting" + suffix));
        download.stage = 1;
        QTRY_COMPARE(progress.findChild<QProgressBar *>("progressBar")->value(), 750);
        QVERIFY(verifyLayout(progress));
        QVERIFY(progress.grab().save(outputDir + "/update-download" + suffix));
        download.stage = 2;
        QTRY_COMPARE(progress.findChild<QProgressBar *>("progressBar")->value(), 1000);
        QVERIFY(verifyLayout(progress));
        QVERIFY(progress.grab().save(outputDir + "/update-preparing" + suffix));
        download.stage = 5;
        QTRY_VERIFY(progress.findChild<QPushButton *>("closeButton")->isVisible());
        QVERIFY(verifyLayout(progress));
        QVERIFY(progress.grab().save(outputDir + "/update-failure" + suffix));
        progress.close();
        theme.SetMode(originalMode);
        QCoreApplication::removeTranslator(&translator);
        Gui::Theme::ApplyApplicationTypography(QLocale{"en_US"});
    }

    void BundledTypographyLoadsInterFamilies()
    {
        QVERIFY(Gui::Theme::LoadBundledFonts());

        const auto families = QFontDatabase{}.families();
        QVERIFY(families.contains("Inter"));
        QVERIFY(families.contains("Inter Display"));
        QVERIFY(families.contains("Noto Sans TC"));

        QFont traditionalChineseFont{"Noto Sans TC"};
        const auto traditionalChineseSample = QString::fromUtf8(
            "\xE7\xB9\x81\xE9\xAB\x94\xE4\xB8\xAD\xE6\x96\x87\xE8\xA8\xAD\xE5\xAE\x9A");
        const auto glyphs = QRawFont::fromFont(traditionalChineseFont)
                                .glyphIndexesForString(traditionalChineseSample);
        QVERIFY(!glyphs.isEmpty());
        QVERIFY(
            std::all_of(glyphs.cbegin(), glyphs.cend(), [](quint32 glyph) { return glyph != 0; }));

        const auto applicationFont = Gui::Theme::ApplicationFont(QLocale{"zh_TW"});
        QCOMPARE(applicationFont.families().first(), QStringLiteral("Inter"));
        QCOMPARE(applicationFont.families().at(1), QStringLiteral("Noto Sans TC"));
        QCOMPARE(
            Gui::Theme::DisplayFontFamilies(QLocale{"zh_TW"}).first(),
            QStringLiteral("Inter Display"));

        struct LocaleFontCase {
            const char *locale;
            const char *bodyFallback;
            const char *displayFallback;
        };
        constexpr LocaleFontCase cases[]{
            {"zh_CN", "Microsoft YaHei UI", "Microsoft YaHei UI"},
            {"zh_TW", "Noto Sans TC", "Noto Sans TC"},
            {"ja_JP", "Yu Gothic UI", "Yu Gothic UI"},
            {"ko_KR", "Malgun Gothic", "Malgun Gothic"},
            {"de_DE", "Segoe UI Variable Text", "Inter"},
        };
        for (const auto &fontCase : cases) {
            QCOMPARE(
                Gui::Theme::ApplicationFont(QLocale{fontCase.locale}).families().at(1),
                QString::fromLatin1(fontCase.bodyFallback));
            QCOMPARE(
                Gui::Theme::DisplayFontFamilies(QLocale{fontCase.locale}).at(1),
                QString::fromLatin1(fontCase.displayFallback));
        }
    }

    void SettingsWindowSupportsKeyboardAndCompactLayout()
    {
        auto backend = std::make_shared<Core::QuickConnect::NullBackend>();
        Core::QuickConnect::Controller quickConnect{backend};

        Gui::Theme::ApplyApplicationTypography(QLocale{"zh_TW"});
        Gui::SettingsWindow window{[] { return 0; }, quickConnect};
        window.resize(640, 420);
        window.show();
        QVERIFY(QTest::qWaitForWindowExposed(&window));

        auto *languages = window.findChild<QComboBox *>("cbLanguages");
        QVERIFY(languages != nullptr);
        QCOMPARE(languages->itemText(0), QStringLiteral("English"));

        auto *navigation = window.findChild<QListWidget *>("navList");
        QVERIFY(navigation != nullptr);
        QCOMPARE(navigation->frameShape(), QFrame::NoFrame);
        QCOMPARE(navigation->focusPolicy(), Qt::StrongFocus);
        QVERIFY(!qApp->styleSheet().contains(QStringLiteral("border-left")));
        navigation->setFocus();
        QCOMPARE(QApplication::focusWidget(), navigation);
        QCOMPARE(navigation->currentRow(), 0);
        QTest::keyClick(navigation, Qt::Key_Down);
        QCOMPARE(navigation->currentRow(), 1);

        auto *appearanceMode = window.findChild<QComboBox *>("cbAppearanceMode");
        QVERIFY(appearanceMode != nullptr);
        QCOMPARE(appearanceMode->count(), 3);
        QCOMPARE(appearanceMode->sizeAdjustPolicy(), QComboBox::AdjustToContents);
        QVERIFY(!appearanceMode->accessibleName().isEmpty());

        const auto appearanceTextFits = [appearanceMode] {
            QStyleOptionComboBox option;
            option.initFrom(appearanceMode);
            option.currentText = appearanceMode->currentText();
            const auto textRect = appearanceMode->style()->subControlRect(
                QStyle::CC_ComboBox, &option, QStyle::SC_ComboBoxEditField, appearanceMode);
            const QFontMetrics metrics{appearanceMode->font()};
            for (int i = 0; i < appearanceMode->count(); ++i) {
                if (metrics.horizontalAdvance(appearanceMode->itemText(i)) > textRect.width()) {
                    return false;
                }
            }
            return true;
        };
        QVERIFY(appearanceTextFits());

        for (const auto *name : {
                 "cbLowAudioLatency",
                 "cbAutoEarDetection",
                 "cbLidPopup",
                 "cbTrayQuickConnectEnabled",
             })
        {
            auto *checkBox = window.findChild<QCheckBox *>(name);
            QVERIFY(checkBox != nullptr);
            QVERIFY(!checkBox->accessibleName().isEmpty());
            QVERIFY(checkBox->minimumWidth() >= 32);
            QVERIFY(checkBox->minimumHeight() >= 32);
        }

        auto *scrollArea = window.findChild<QScrollArea *>("pagesScrollArea");
        QVERIFY(scrollArea != nullptr);
        QVERIFY(scrollArea->widgetResizable());
        QVERIFY(!scrollArea->horizontalScrollBar()->isVisible());

        for (auto *radioButton : window.findChildren<QRadioButton *>()) {
            if (!radioButton->isVisible())
                continue;

            const auto rightEdge =
                radioButton->mapTo(scrollArea->viewport(), radioButton->rect().topRight()).x();
            QVERIFY2(
                rightEdge < scrollArea->viewport()->width(),
                radioButton->objectName().toUtf8().constData());
        }

        auto *buttonBox = window.findChild<QDialogButtonBox *>("buttonBox");
        QVERIFY(buttonBox != nullptr);
        const auto buttonBottom = buttonBox->mapTo(&window, buttonBox->rect().bottomLeft()).y();
        QVERIFY(buttonBottom < window.height());

        QTranslator traditionalChinese;
        const auto translationsDir = QCoreApplication::applicationDirPath() + "/translations";
        QVERIFY(traditionalChinese.load(QLocale{"zh_TW"}, "apd", "_", translationsDir));
        QVERIFY(QCoreApplication::installTranslator(&traditionalChinese));
        QCoreApplication::processEvents();
        QCOMPARE(navigation->item(0)->text(), QString::fromUtf8("\xE4\xB8\x80\xE8\x88\xAC"));
        QCOMPARE(navigation->item(1)->text(), QString::fromUtf8("\xE5\xA4\x96\xE8\xA7\x80"));
        QTRY_COMPARE(
            buttonBox->button(QDialogButtonBox::RestoreDefaults)->text(),
            QString::fromUtf8("\xE9\x82\x84\xE5\x8E\x9F\xE9\xA0\x90\xE8\xA8\xAD\xE5\x80\xBC"));
        QTRY_COMPARE(
            buttonBox->button(QDialogButtonBox::Close)->text(),
            QString::fromUtf8("\xE9\x97\x9C\xE9\x96\x89"));
        QVERIFY(appearanceTextFits());
        auto *sensitivity = window.findChild<QComboBox *>("cbEarDetectSensitivity");
        QVERIFY(sensitivity != nullptr);
        QCOMPARE(sensitivity->itemText(0), QString::fromUtf8("\xE4\xBD\x8E"));
        QCOMPARE(sensitivity->itemText(1), QString::fromUtf8("\xE6\xA8\x99\xE6\xBA\x96"));
        QCOMPARE(sensitivity->itemText(2), QString::fromUtf8("\xE9\xAB\x98"));

        const auto outputDir = QStringLiteral(APD_BINARY_DIR "/UiValidation");
        QDir{}.mkpath(outputDir);
        QVERIFY(window.grab().save(outputDir + "/settings-current-theme.png"));

        auto &theme = Gui::Theme::Manager::Instance();
        const auto originalMode = theme.CurrentMode();

        theme.SetMode(Gui::Theme::Mode::Dark);
        QVERIFY(theme.IsDark());
        QCOMPARE(theme.Colors().windowBackground, QColor{"#1C1C1E"});
        QCOMPARE(theme.Colors().surface, QColor{"#2C2C2E"});
        QCoreApplication::processEvents();
        QVERIFY(window.grab().save(outputDir + "/settings-dark.png"));
        appearanceMode->showPopup();
        QTRY_VERIFY(QApplication::activePopupWidget() != nullptr);
        auto *comboPopup = QApplication::activePopupWidget();
        QCOMPARE(comboPopup->objectName(), QStringLiteral("apdComboPopup"));
        QVERIFY(appearanceMode->view()->viewport()->mapTo(comboPopup, QPoint{}).x() >= 4);
        QVERIFY(!appearanceMode->view()->verticalScrollBar()->isVisible());
        appearanceMode->view()->setCurrentIndex(appearanceMode->model()->index(0, 0));
        QVERIFY(appearanceMode->view()->selectionModel()->isSelected(
            appearanceMode->model()->index(0, 0)));
        QTest::qWait(100);
        VerifySmoothPopupCorners(comboPopup, "combo-popup-dark.png");
        appearanceMode->hidePopup();

        theme.SetMode(Gui::Theme::Mode::Light);
        QVERIFY(!theme.IsDark());
        QCOMPARE(theme.Colors().windowBackground, QColor{"#F5F5F7"});
        QCOMPARE(theme.Colors().surface, QColor{"#FFFFFF"});
        QCoreApplication::processEvents();
        QVERIFY(window.grab().save(outputDir + "/settings-light.png"));
        appearanceMode->showPopup();
        QTRY_VERIFY(QApplication::activePopupWidget() != nullptr);
        comboPopup = QApplication::activePopupWidget();
        QCOMPARE(comboPopup->objectName(), QStringLiteral("apdComboPopup"));
        QVERIFY(appearanceMode->view()->viewport()->mapTo(comboPopup, QPoint{}).x() >= 4);
        QVERIFY(!appearanceMode->view()->verticalScrollBar()->isVisible());
        appearanceMode->view()->setCurrentIndex(appearanceMode->model()->index(2, 0));
        QVERIFY(appearanceMode->view()->selectionModel()->isSelected(
            appearanceMode->model()->index(2, 0)));
        QTest::qWait(100);
        VerifySmoothPopupCorners(comboPopup, "combo-popup-light.png");
        appearanceMode->hidePopup();

        theme.SetMode(originalMode);
        QCoreApplication::removeTranslator(&traditionalChinese);
        Gui::Theme::ApplyApplicationTypography(QLocale{"en_US"});
    }

    void SettingsScrollRangeFollowsCurrentPage()
    {
        auto backend = std::make_shared<Core::QuickConnect::NullBackend>();
        Core::QuickConnect::Controller quickConnect{backend};
        Gui::SettingsWindow window{[] { return 0; }, quickConnect};
        window.resize(640, 420);
        window.show();
        QVERIFY(QTest::qWaitForWindowExposed(&window));

        auto *navigation = window.findChild<QListWidget *>("navList");
        QVERIFY(navigation != nullptr);
        auto *pages = window.findChild<QStackedWidget *>("pages");
        QVERIFY(pages != nullptr);
        auto *scrollArea = window.findChild<QScrollArea *>("pagesScrollArea");
        QVERIFY(scrollArea != nullptr);
        auto *verticalBar = scrollArea->verticalScrollBar();
        QVERIFY(verticalBar != nullptr);

        // The stack must report the visible page, not the tallest one, or the
        // scroll range stays sized for the longest page on every page.
        for (int index = 0; index < pages->count(); ++index) {
            pages->setCurrentIndex(index);
            QCOMPARE(pages->sizeHint().height(), pages->currentWidget()->sizeHint().height());
            QCOMPARE(
                pages->minimumSizeHint().height(),
                pages->currentWidget()->minimumSizeHint().height());
        }

        int tallestIndex = 0;
        for (int index = 1; index < pages->count(); ++index) {
            if (pages->widget(index)->minimumSizeHint().height() >
                pages->widget(tallestIndex)->minimumSizeHint().height())
            {
                tallestIndex = index;
            }
        }
        QVERIFY(tallestIndex != 0);

        navigation->setCurrentRow(tallestIndex);
        QCoreApplication::processEvents();
        const int tallestMaximum = verticalBar->maximum();
        QVERIFY(tallestMaximum > 0);
        verticalBar->setValue(tallestMaximum);

        navigation->setCurrentRow(0);
        QCoreApplication::processEvents();
        QVERIFY(verticalBar->maximum() < tallestMaximum);
        QCOMPARE(verticalBar->value(), 0);
    }

    void TrayMenuHasSmoothCorners()
    {
        auto backend = std::make_shared<Core::QuickConnect::NullBackend>();
        Core::QuickConnect::Controller quickConnect{backend};
        Gui::TrayIcon tray{[] { return 0; }, quickConnect};
        auto *menu = tray.findChild<QMenu *>();
        QVERIFY(menu != nullptr);
        const auto actions = menu->actions();
        const auto checkableAction =
            std::find_if(actions.cbegin(), actions.cend(), [](const QAction *action) {
                return action->isCheckable();
            });
        QVERIFY(checkableAction != actions.cend());
        (*checkableAction)->setChecked(true);
        auto &theme = Gui::Theme::Manager::Instance();
        const auto originalMode = theme.CurrentMode();
        QDir{}.mkpath(QStringLiteral(APD_BINARY_DIR "/UiValidation"));
        for (const auto mode : {Gui::Theme::Mode::Light, Gui::Theme::Mode::Dark}) {
            theme.SetMode(mode);
            tray.ShowContextMenu(QPoint{100, 100});
            QVERIFY(QTest::qWaitForWindowExposed(menu));
            for (const bool last : {false, true}) {
                if (last) {
                    menu->setActiveAction(menu->actions().last());
                }
                else {
                    QTest::keyClick(menu, Qt::Key_Down);
                }
                QVERIFY(menu->activeAction() != nullptr);
                VerifySmoothPopupCorners(
                    menu, QString{"tray-menu-%1-%2.png"}
                              .arg(theme.IsDark() ? "dark" : "light")
                              .arg(last ? "last" : "first"));
            }
            QTest::keyClick(menu, Qt::Key_Escape);
            QTRY_VERIFY(!menu->isVisible());
        }
        theme.SetMode(originalMode);
    }

    void SettingsDescriptionsFollowConsecutiveLanguageChanges()
    {
        auto backend = std::make_shared<Core::QuickConnect::NullBackend>();
        Core::QuickConnect::Controller quickConnect{backend};
        Gui::SettingsWindow window{[] { return 0; }, quickConnect};

        auto *description = window.findChild<QLabel *>("lbDescLowAudioLatency");
        QVERIFY(description != nullptr);

        constexpr auto sourceText =
            "Keeps the audio device awake while your AirPods are connected so short sounds start "
            "immediately. This may produce audible hiss and use more battery.";
        const auto translationsDir = QCoreApplication::applicationDirPath() + "/translations";

        QTranslator first;
        QVERIFY(first.load(QLocale{"zh_TW"}, "apd", "_", translationsDir));
        const auto firstDescription = first.translate("QObject", sourceText);
        QVERIFY(!firstDescription.isEmpty());
        Gui::Theme::ApplyApplicationTypography(QLocale{"zh_TW"});
        QVERIFY(QCoreApplication::installTranslator(&first));
        QCoreApplication::processEvents();
        QCOMPARE(description->text(), firstDescription);
        QCOMPARE(qApp->font().families().at(1), QStringLiteral("Noto Sans TC"));

        QTranslator second;
        QVERIFY(second.load(QLocale{"de_DE"}, "apd", "_", translationsDir));
        const auto secondDescription = second.translate("QObject", sourceText);
        QVERIFY(!secondDescription.isEmpty());
        QCoreApplication::removeTranslator(&first);
        Gui::Theme::ApplyApplicationTypography(QLocale{"de_DE"});
        QVERIFY(QCoreApplication::installTranslator(&second));
        QCoreApplication::processEvents();
        QCOMPARE(description->text(), secondDescription);
        QCOMPARE(qApp->font().families().at(1), QStringLiteral("Segoe UI Variable Text"));

        QCoreApplication::removeTranslator(&second);
        Gui::Theme::ApplyApplicationTypography(QLocale{"en_US"});
    }

    // Blueprint 2.1 device information card: hidden while the provider has no
    // record, visible with the mapped rows once one arrives, hidden again when
    // the session cache dies (disconnect/rebind). All pulls happen through the
    // provider on the GUI thread; the card exposes no way for workers to touch
    // its widgets.
    void DeviceInfoCardHiddenWithoutProviderData()
    {
        Gui::DeviceInfoCard card;
        card.show();
        QVERIFY(QTest::qWaitForWindowExposed(&card));
        card.Refresh();
        QVERIFY(!card.isVisible());

        Core::AAP::AAPDeviceInfo info;
        info.name = "AirPods Pro";
        info.serial = "QXNRHHYXP6";
        const std::optional<Core::AAP::AAPDeviceInfo> present{info};
        const std::optional<Core::AAP::AAPDeviceInfo> absent{};
        std::optional<Core::AAP::AAPDeviceInfo> current;
        card.SetInfoProvider([&current] { return current; });
        QVERIFY(!card.isVisible());

        current = present;
        card.Refresh();
        QVERIFY(card.isVisible());

        // A disconnect clears the manager cache; the card must hide itself.
        current = absent;
        card.Refresh();
        QVERIFY(!card.isVisible());
    }

    void DeviceInfoCardRendersProviderRows()
    {
        Gui::DeviceInfoCard card;
        card.show();
        QVERIFY(QTest::qWaitForWindowExposed(&card));

        Core::AAP::AAPDeviceInfo info;
        info.name = "AirPods Pro";
        info.model = "A3048";
        info.manufacturer = "Apple Inc.";
        info.serial = "QXNRHHYXP6";
        info.firmware1 = "61.1868040002000000.2713";
        info.firmware2 = "61.1868040002000000.2713";
        info.hardwareRevision = "1.0.0";
        info.leftSerial = "HY9LT2EF26JY";
        info.rightSerial = "H3PLWHDJ26K0";
        card.SetInfoProvider([info] { return std::optional{info}; });

        const auto hasText = [](const QList<QLabel *> &labels, const QString &wanted) {
            return std::any_of(labels.begin(), labels.end(), [wanted](const QLabel *label) {
                return label->text() == wanted;
            });
        };

        auto labels = card.findChildren<QLabel *>();
        // Title + one label pair per populated field; the duplicate firmware
        // revision collapses into a single row (8 rows => 17 labels).
        QCOMPARE(labels.size(), qsizetype{17});
        QVERIFY(hasText(labels, QStringLiteral("QXNRHHYXP6")));
        QVERIFY(hasText(labels, QStringLiteral("HY9LT2EF26JY")));
        QVERIFY(hasText(labels, QStringLiteral("H3PLWHDJ26K0")));
        QVERIFY(!hasText(labels, QStringLiteral("Firmware version 2")));

        // Distinct second firmware value adds its row on the next refresh.
        // ClearRows() defers deletion, so run the pending deletions before
        // recounting the children.
        Core::AAP::AAPDeviceInfo split = info;
        split.firmware2 = "62.0.1";
        card.SetInfoProvider([split] { return std::optional{split}; });
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
        labels = card.findChildren<QLabel *>();
        QCOMPARE(labels.size(), qsizetype{19});
        QVERIFY(hasText(labels, QStringLiteral("Firmware version 2")));
        QVERIFY(hasText(labels, QStringLiteral("62.0.1")));

        // Values stay mouse-selectable only (no focus capture, no automatic
        // clipboard access - blueprint rule 5 privacy contract).
        for (const auto *label : labels) {
            const auto flags = label->textInteractionFlags();
            QVERIFY(flags.testFlag(Qt::TextSelectableByMouse) || flags == Qt::NoTextInteraction);
            if (flags.testFlag(Qt::TextSelectableByMouse)) {
                QCOMPARE(label->textFormat(), Qt::PlainText);
            }
        }
    }

    void DeviceInfoRowsForParsedPro3RecordIncludeSerials()
    {
        // End to end minus the wire: a 284-byte Pro 3-shaped record (real capture
        // preamble, 56 opaque trailing bytes) must surface as card rows.
        std::vector<uint8_t> record{0x04, 0x00, 0x04, 0x00, 0x1D,
                                    0x00, 0x02, 0x13, 0x01, 0x04, 0x00};
        const std::vector<QByteArray> fields{
            "AirPods Pro 3", "A3064",   "Apple Inc.", "QXN2PRO3FIX", "8B47", "8B47",
            "1.0.0",         "updater", "L2PRO3FIX",  "R2PRO3FIX",   "1"};
        for (const auto &field : fields) {
            record.insert(record.end(), field.constData(), field.constData() + field.size());
            record.push_back(0x00);
        }
        record.resize(284, 0x00);

        const auto info = Core::AAP::ParseDeviceInfo(record);
        QVERIFY(info.has_value());
        const auto rows = Gui::DeviceInfoCard::RowsFor(std::optional{*info});
        const auto hasValue = [&rows](const QString &value) {
            return std::any_of(
                rows.begin(), rows.end(),
                [&value](const Gui::DeviceInfoCard::Row &row) { return row.value == value; });
        };
        QVERIFY(hasValue(QStringLiteral("AirPods Pro 3")));
        QVERIFY(hasValue(QStringLiteral("QXN2PRO3FIX")));
        QVERIFY(hasValue(QStringLiteral("L2PRO3FIX")));
        QVERIFY(hasValue(QStringLiteral("R2PRO3FIX")));
    }

    void DeviceInfoCardRowsSkipEmptyFields()
    {
        using Rows = std::vector<Gui::DeviceInfoCard::Row>;
        QVERIFY(Gui::DeviceInfoCard::RowsFor(std::optional<Core::AAP::AAPDeviceInfo>{}).empty());

        Core::AAP::AAPDeviceInfo empty;
        QVERIFY(Gui::DeviceInfoCard::RowsFor(std::optional{empty}).empty());

        Core::AAP::AAPDeviceInfo partial;
        partial.model = "A3048";
        partial.serial = "QXNRHHYXP6";
        const Rows rows = Gui::DeviceInfoCard::RowsFor(std::optional{partial});
        QCOMPARE(rows.size(), size_t{2});
        QCOMPARE(rows[0].label, QStringLiteral("Model"));
        QCOMPARE(rows[0].value, QStringLiteral("A3048"));
        QCOMPARE(rows[1].label, QStringLiteral("Serial number"));
        QCOMPARE(rows[1].value, QStringLiteral("QXNRHHYXP6"));
    }

    void SettingsWindowInsertsDeviceInfoCardAfterDeviceCards()
    {
        auto backend = std::make_shared<Core::QuickConnect::NullBackend>();
        Core::QuickConnect::Controller quickConnect{backend};
        Gui::SettingsWindow window{[] { return 0; }, quickConnect};

        auto *deviceCard = window.findChild<QFrame *>("cardDevice");
        auto *driverCard = window.findChild<Gui::DriverStatusCard *>();
        auto *infoCard = window.findChild<Gui::DeviceInfoCard *>();
        QVERIFY(deviceCard != nullptr);
        QVERIFY(driverCard != nullptr);
        QVERIFY(infoCard != nullptr);
        auto *layout = infoCard->parentWidget()->layout();
        QVERIFY(layout != nullptr);

        // cardDevice -> device information -> driver status. The information
        // card is hidden until a manager provider supplies cached data.
        const auto deviceIndex = layout->indexOf(deviceCard);
        QVERIFY(deviceIndex >= 0);
        QCOMPARE(layout->indexOf(infoCard), deviceIndex + 1);
        QCOMPARE(layout->indexOf(driverCard), deviceIndex + 2);
        // The window itself is never shown here, so assert the card's explicit
        // hidden flag rather than inherited visibility.
        QVERIFY(infoCard->isHidden());
        QCOMPARE(infoCard->objectName(), QStringLiteral("cardDeviceInfo"));
    }

    // Explicit disconnect must clear metadata before the payload-free refresh is
    // observable, so every provider pull after teardown returns an empty cache.
    void SettingsWindowDeviceCardHidesAfterExplicitDisconnect()
    {
        auto backend = std::make_shared<Core::QuickConnect::NullBackend>();
        Core::QuickConnect::Controller quickConnect{backend};
        Gui::SettingsWindow window{[] { return 0; }, quickConnect};
        Core::AirPods::Manager manager;
        window.SetAirPodsManagerProvider(
            [&manager]() -> Core::AirPods::Manager & { return manager; });

        auto *infoCard = window.findChild<Gui::DeviceInfoCard *>();
        QVERIFY(infoCard != nullptr);

        Core::AAP::AAPDeviceInfo info;
        info.name = "AirPods Pro";
        info.serial = "QXNRHHYXP6";
        {
            std::lock_guard lock{manager._deviceInfoMutex};
            manager._aapDeviceInfo = info;
        }
        QVERIFY(manager.GetAAPDeviceInfo().has_value());
        infoCard->Refresh();
        QVERIFY(!infoCard->isHidden());

        bool infoSignalSawEmpty = false;
        connect(&manager, &Core::AirPods::Manager::DeviceInfoChangedSafely, infoCard, [&] {
            infoSignalSawEmpty = !manager.GetAAPDeviceInfo().has_value();
        });

        manager.DisconnectAAP();

        QVERIFY(infoSignalSawEmpty);
        QVERIFY(!manager.GetAAPDeviceInfo().has_value());
        QVERIFY(infoCard->isHidden());
    }
};

int main(int argc, char **argv)
{
    QGuiApplication::setHighDpiScaleFactorRoundingPolicy(
        Qt::HighDpiScaleFactorRoundingPolicy::PassThrough);
    QApplication app{argc, argv};
    if (!Gui::RegisterAnimationResources()) {
        qCritical("Animations.rcc was not found beside the test executable.");
        return 1;
    }
    // Production logging installs a Qt message handler during static initialization. Restore the
    // default handler so QTest assertion details remain visible in CTest and CI output.
    qInstallMessageHandler(nullptr);
    // UI interactions exercise the real settings handlers without writing the user's registry.
    Core::Settings::SetRepository(std::make_unique<Core::Settings::MemoryRepository>());
    if (app.arguments().contains("--tray-quit-probe")) {
        app.setQuitOnLastWindowClosed(false);
        Core::QuickConnect::Controller quickConnect{
            std::make_shared<Core::QuickConnect::NullBackend>()};
        Gui::TrayIcon tray{[] { return 0; }, quickConnect};
        Gui::MainWindow battery;
        battery.show();
        QAction *quit = nullptr;
        for (auto *action : tray.findChildren<QAction *>()) {
            if (action->text() == "Quit") {
                quit = action;
                break;
            }
        }
        if (!quit) {
            return 3;
        }
        QTimer::singleShot(50, quit, &QAction::trigger);
        QTimer::singleShot(1000, &app, [] { QCoreApplication::exit(2); });
        return app.exec();
    }
    Gui::Theme::ApplyApplicationTypography(QLocale{"en_US"});
    UiRenderingTests tests;
    return QTest::qExec(&tests, argc, argv);
}

#include "UiRenderingTests.moc"
