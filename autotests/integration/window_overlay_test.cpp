/*
    SPDX-FileCopyrightText: 2026 KDE contributors

    SPDX-License-Identifier: GPL-2.0-or-later
*/

#include "kwin_wayland_test.h"

#include "core/backendoutput.h"
#include "core/output.h"
#include "core/renderloop.h"
#include "input.h"
#include "pointer_input.h"
#include "scene/surfaceitem_wayland.h"
#include "scene/windowitem.h"
#include "wayland/keyboard.h"
#include "wayland/pointer.h"
#include "wayland/pointerconstraints_v1.h"
#include "wayland/seat.h"
#include "wayland/surface.h"
#include "wayland/windowoverlay_v1.h"
#include "wayland_server.h"
#include "window.h"
#include "workspace.h"

#include <KWayland/Client/compositor.h>
#include <KWayland/Client/connection_thread.h>
#include <KWayland/Client/region.h>
#include <KWayland/Client/surface.h>

#include <QElapsedTimer>

#include <linux/input.h>

#if KWIN_BUILD_X11
#include "x11window.h"

#include <netwm.h>
#include <xcb/xcb_icccm.h>
#endif

namespace KWin
{

using Overlay = QtWayland::xx_window_overlay_v1;

static const QString s_socketName = QStringLiteral("wayland_test_kwin_window_overlay-0");

struct OverlayClient
{
    std::unique_ptr<Test::Connection> connection;
    std::unique_ptr<Test::WlPointer> pointer;
    std::unique_ptr<Test::WlKeyboard> keyboard;
    std::unique_ptr<Test::WlTouch> touch;
};

struct OverlaySurface
{
    std::unique_ptr<KWayland::Client::Surface> surface;
    std::unique_ptr<Test::WindowOverlayV1> overlay;
};

class WindowOverlayTest : public QObject
{
    Q_OBJECT

private Q_SLOTS:
    void initTestCase();
    void init();
    void cleanup();

    void testItemsAndLayer();
    void testRejectedTargets();
    void testOwnClientRejected();
    void testClosedWithWindow();
    void testSurfaceDestroyed();
    void testOneReceiverPerClient();
    void testPassChain();
    void testPassWithNone();
    void testSplitChannels();
    void testBlockStopsWalk();
    void testRegion();
    void testRegionOutsideWindow();
    void testKeyboardPass();
    void testKeyboardBlock();
    void testKeyboardScreenLocked();
    void testTouch();
    void testPointerLock();
    void testCursor();
    void testCaptureAndEffectMode();
    void testCommitTiming();
    void testKeyboardRegionError();
    void testSecondOverlayError();
    void testAdaptiveSyncFollowsWindow();
    void testDetachedDuringGrab();
    void testCursorOfLowerReceiver();
#if KWIN_BUILD_X11
    void testXwaylandTarget();
#endif

private:
    std::unique_ptr<OverlayClient> createOverlayClient();
    OverlaySurface createOverlay(OverlayClient *client, Window *target, const QRect &geometry, const QColor &color = Qt::red);
    WindowOverlayV1 *serverOverlay(int index) const;

    std::unique_ptr<OverlayClient> m_a;
    std::unique_ptr<KWayland::Client::Surface> m_surface;
    std::unique_ptr<Test::XdgToplevel> m_toplevel;
    Window *m_window = nullptr;
    std::unique_ptr<OverlayClient> m_b;
    std::unique_ptr<OverlayClient> m_c;
};

void WindowOverlayTest::initTestCase()
{
    qRegisterMetaType<Window *>();
    qputenv("KWIN_WAYLAND_SUPPORT_XX_WINDOW_OVERLAY_V1", "1");

    QVERIFY(waylandServer()->init(s_socketName));
    kwinApp()->start();
    Test::setOutputConfig({Rect(0, 0, 1280, 1024)});
}

std::unique_ptr<OverlayClient> WindowOverlayTest::createOverlayClient()
{
    auto client = std::make_unique<OverlayClient>();
    client->connection = Test::Connection::setup(Test::AdditionalWaylandInterface::Seat | Test::AdditionalWaylandInterface::WindowOverlayV1 | Test::AdditionalWaylandInterface::PointerConstraints);
    if (!client->connection || !Test::waitForWaylandPointer(client->connection->kwinSeat.get())) {
        return nullptr;
    }
    client->pointer = client->connection->kwinSeat->getPointer();
    client->keyboard = client->connection->kwinSeat->getKeyboard();
    client->touch = client->connection->kwinSeat->getTouch();
    return client;
}

OverlaySurface WindowOverlayTest::createOverlay(OverlayClient *client, Window *target, const QRect &geometry, const QColor &color)
{
    OverlaySurface overlay;
    overlay.surface = Test::createSurface(client->connection->compositor);
    overlay.overlay = std::make_unique<Test::WindowOverlayV1>(client->connection->windowOverlayManager->get_overlay(*overlay.surface, target->internalId().toString()));
    overlay.overlay->set_position(geometry.x(), geometry.y());
    Test::render(client->connection->shm, overlay.surface.get(), geometry.size(), color);
    client->connection->sync();
    return overlay;
}

WindowOverlayV1 *WindowOverlayTest::serverOverlay(int index) const
{
    const auto overlays = m_window->surface()->overlays();
    return index < overlays.size() ? overlays[index] : nullptr;
}

void WindowOverlayTest::init()
{
    m_a = createOverlayClient();
    QVERIFY(m_a);
    m_surface = Test::createSurface(m_a->connection->compositor);
    m_toplevel = Test::createXdgToplevelSurface(m_a->connection->xdgShell, m_surface.get());
    m_window = Test::renderAndWaitForShown(m_a->connection->shm, m_surface.get(), QSize(200, 200), Qt::blue);
    QVERIFY(m_window);
    m_window->move(QPointF(100, 100));
    workspace()->activateWindow(m_window);

    m_b = createOverlayClient();
    QVERIFY(m_b);
    m_c = createOverlayClient();
    QVERIFY(m_c);

    input()->pointer()->warp(QPointF(1000, 900));
}

void WindowOverlayTest::cleanup()
{
    m_b.reset();
    m_c.reset();
    m_toplevel.reset();
    m_surface.reset();
    m_a.reset();
    m_window = nullptr;
}

void WindowOverlayTest::testItemsAndLayer()
{
    OverlaySurface b = createOverlay(m_b.get(), m_window, QRect(10, 20, 50, 50));
    QTRY_COMPARE(m_window->surface()->overlays().size(), 1);
    QTRY_COMPARE(b.overlay->configureSize, QSize(200, 200));

    WindowOverlayV1 *serverB = serverOverlay(0);
    QCOMPARE(serverB->position(), QPoint(10, 20));
    // The item is a child of the window item, at the client-relative position.
    SurfaceItem *itemB = nullptr;
    const auto children = m_window->windowItem()->childItems();
    for (Item *child : children) {
        if (auto surfaceItem = qobject_cast<SurfaceItemWayland *>(child); surfaceItem && surfaceItem->surface() == serverB->surface()) {
            itemB = surfaceItem;
        }
    }
    QVERIFY(itemB);
    QCOMPARE(itemB->position(), m_window->clientGeometry().topLeft() - m_window->frameGeometry().topLeft() + QPointF(10, 20));
    QVERIFY(itemB->z() >= 1);
    QVERIFY(itemB->isScanoutPreferred());

    // c is created later, so it is above b on the same layer.
    OverlaySurface c = createOverlay(m_c.get(), m_window, QRect(0, 0, 50, 50));
    QTRY_COMPARE(m_window->surface()->overlays().size(), 2);
    WindowOverlayV1 *serverC = serverOverlay(1);
    QVERIFY(serverC != serverB);

    // Raising b's layer re-orders the stack.
    b.overlay->set_layer(5);
    b.surface->commit(KWayland::Client::Surface::CommitFlag::None);
    QTRY_COMPARE(serverOverlay(1), serverB);
    QCOMPARE(serverOverlay(0), serverC);
}

void WindowOverlayTest::testRejectedTargets()
{
    OverlaySurface unknown;
    unknown.surface = Test::createSurface(m_b->connection->compositor);
    unknown.overlay = std::make_unique<Test::WindowOverlayV1>(m_b->connection->windowOverlayManager->get_overlay(*unknown.surface, QUuid::createUuid().toString()));
    QSignalSpy closedSpy(unknown.overlay.get(), &Test::WindowOverlayV1::closedReceived);
    QVERIFY(closedSpy.wait());

    OverlaySurface garbage;
    garbage.surface = Test::createSurface(m_b->connection->compositor);
    garbage.overlay = std::make_unique<Test::WindowOverlayV1>(m_b->connection->windowOverlayManager->get_overlay(*garbage.surface, QStringLiteral("not a uuid")));
    QSignalSpy garbageClosedSpy(garbage.overlay.get(), &Test::WindowOverlayV1::closedReceived);
    QVERIFY(garbageClosedSpy.wait());

    // The uuid without braces works too.
    OverlaySurface noBraces;
    noBraces.surface = Test::createSurface(m_b->connection->compositor);
    noBraces.overlay = std::make_unique<Test::WindowOverlayV1>(m_b->connection->windowOverlayManager->get_overlay(*noBraces.surface, m_window->internalId().toString(QUuid::WithoutBraces)));
    Test::render(m_b->connection->shm, noBraces.surface.get(), QSize(10, 10), Qt::red);
    QTRY_COMPARE(m_window->surface()->overlays().size(), 1);
    QVERIFY(!noBraces.overlay->closed);
}

void WindowOverlayTest::testOwnClientRejected()
{
    OverlaySurface own;
    own.surface = Test::createSurface(m_a->connection->compositor);
    own.overlay = std::make_unique<Test::WindowOverlayV1>(m_a->connection->windowOverlayManager->get_overlay(*own.surface, m_window->internalId().toString()));
    QSignalSpy closedSpy(own.overlay.get(), &Test::WindowOverlayV1::closedReceived);
    QVERIFY(closedSpy.wait());
    QVERIFY(m_window->surface()->overlays().isEmpty());
}

void WindowOverlayTest::testClosedWithWindow()
{
    OverlaySurface b = createOverlay(m_b.get(), m_window, QRect(0, 0, 50, 50));
    QTRY_COMPARE(m_window->surface()->overlays().size(), 1);

    QSignalSpy closedSpy(b.overlay.get(), &Test::WindowOverlayV1::closedReceived);
    m_toplevel.reset();
    m_surface.reset();
    QVERIFY(closedSpy.wait());
}

void WindowOverlayTest::testSurfaceDestroyed()
{
    OverlaySurface b = createOverlay(m_b.get(), m_window, QRect(0, 0, 50, 50));
    QTRY_COMPARE(m_window->surface()->overlays().size(), 1);

    b.surface.reset();
    m_b->connection->sync();
    QTRY_VERIFY(m_window->surface()->overlays().isEmpty());
}

void WindowOverlayTest::testOneReceiverPerClient()
{
    OverlaySurface lower = createOverlay(m_b.get(), m_window, QRect(0, 0, 100, 100));
    lower.overlay->set_input(Overlay::channel_pointer, Overlay::area_region, Overlay::propagation_pass);
    lower.surface->commit(KWayland::Client::Surface::CommitFlag::None);
    OverlaySurface upper = createOverlay(m_b.get(), m_window, QRect(0, 0, 100, 100));
    upper.overlay->set_input(Overlay::channel_pointer, Overlay::area_region, Overlay::propagation_pass);
    upper.surface->commit(KWayland::Client::Surface::CommitFlag::None);
    QTRY_COMPARE(m_window->surface()->overlays().size(), 2);
    QTRY_COMPARE(serverOverlay(1)->input(WindowOverlayChannel::Pointer).propagation, WindowOverlayPropagation::Pass);

    QSignalSpy bEntered(m_b->pointer.get(), &Test::WlPointer::entered);
    QSignalSpy aEntered(m_a->pointer.get(), &Test::WlPointer::entered);
    quint32 timestamp = 0;
    Test::pointerMotion(QPointF(150, 150), timestamp++);
    QVERIFY(aEntered.wait());
    QTRY_COMPARE(bEntered.count(), 1);
    QCOMPARE(bEntered.first().at(1).value<::wl_surface *>(), static_cast<::wl_surface *>(*upper.surface));
}

void WindowOverlayTest::testPassChain()
{
    OverlaySurface b = createOverlay(m_b.get(), m_window, QRect(0, 0, 50, 50));
    b.overlay->set_input(Overlay::channel_pointer, Overlay::area_all, Overlay::propagation_pass);
    b.surface->commit(KWayland::Client::Surface::CommitFlag::None);
    OverlaySurface c = createOverlay(m_c.get(), m_window, QRect(0, 0, 50, 50));
    c.overlay->set_input(Overlay::channel_pointer, Overlay::area_all, Overlay::propagation_pass);
    c.surface->commit(KWayland::Client::Surface::CommitFlag::None);
    QTRY_COMPARE(m_window->surface()->overlays().size(), 2);

    QTRY_COMPARE(b.overlay->inputState(Overlay::channel_pointer), std::optional<uint32_t>(Overlay::state_shared));
    QTRY_COMPARE(c.overlay->inputState(Overlay::channel_pointer), std::optional<uint32_t>(Overlay::state_shared));

    QSignalSpy aEntered(m_a->pointer.get(), &Test::WlPointer::entered);
    QSignalSpy bEntered(m_b->pointer.get(), &Test::WlPointer::entered);
    QSignalSpy cEntered(m_c->pointer.get(), &Test::WlPointer::entered);
    QSignalSpy aButton(m_a->pointer.get(), &Test::WlPointer::buttonStateChanged);
    QSignalSpy bButton(m_b->pointer.get(), &Test::WlPointer::buttonStateChanged);
    QSignalSpy cButton(m_c->pointer.get(), &Test::WlPointer::buttonStateChanged);

    quint32 timestamp = 0;
    Test::pointerMotion(QPointF(250, 250), timestamp++);
    QTRY_COMPARE(aEntered.count(), 1);
    QTRY_COMPARE(bEntered.count(), 1);
    QTRY_COMPARE(cEntered.count(), 1);
    // Each receiver has its own enter serial.
    const auto aSerial = aEntered.first().at(0).value<uint32_t>();
    const auto bSerial = bEntered.first().at(0).value<uint32_t>();
    const auto cSerial = cEntered.first().at(0).value<uint32_t>();
    QVERIFY(aSerial != bSerial && bSerial != cSerial && aSerial != cSerial);
    // Positions are local to each surface.
    QCOMPARE(aEntered.first().at(2).toPointF(), QPointF(150, 150));
    QCOMPARE(bEntered.first().at(2).toPointF(), QPointF(150, 150));

    Test::pointerButtonPressed(BTN_LEFT, timestamp++);
    QTRY_COMPARE(aButton.count(), 1);
    QTRY_COMPARE(bButton.count(), 1);
    QTRY_COMPARE(cButton.count(), 1);
    QCOMPARE(aButton.first().at(0), bButton.first().at(0));
    QCOMPARE(bButton.first().at(0), cButton.first().at(0));
    Test::pointerButtonReleased(BTN_LEFT, timestamp++);
}

void WindowOverlayTest::testPassWithNone()
{
    OverlaySurface b = createOverlay(m_b.get(), m_window, QRect(0, 0, 50, 50));
    b.overlay->set_input(Overlay::channel_pointer, Overlay::area_all, Overlay::propagation_pass);
    b.surface->commit(KWayland::Client::Surface::CommitFlag::None);
    OverlaySurface c = createOverlay(m_c.get(), m_window, QRect(0, 0, 50, 50));
    c.overlay->set_input(Overlay::channel_pointer, Overlay::area_none, Overlay::propagation_block);
    c.surface->commit(KWayland::Client::Surface::CommitFlag::None);
    QTRY_COMPARE(m_window->surface()->overlays().size(), 2);
    QTRY_COMPARE(c.overlay->inputState(Overlay::channel_pointer), std::optional<uint32_t>(Overlay::state_inactive));

    QSignalSpy aButton(m_a->pointer.get(), &Test::WlPointer::buttonStateChanged);
    QSignalSpy bButton(m_b->pointer.get(), &Test::WlPointer::buttonStateChanged);
    QSignalSpy cEntered(m_c->pointer.get(), &Test::WlPointer::entered);

    quint32 timestamp = 0;
    Test::pointerMotion(QPointF(120, 120), timestamp++);
    Test::pointerButtonPressed(BTN_LEFT, timestamp++);
    Test::pointerButtonReleased(BTN_LEFT, timestamp++);
    QTRY_COMPARE(aButton.count(), 2);
    QTRY_COMPARE(bButton.count(), 2);
    QVERIFY(!cEntered.wait(100));
}

void WindowOverlayTest::testSplitChannels()
{
    // A menu: takes the mouse over the game, typing still goes to the game.
    OverlaySurface b = createOverlay(m_b.get(), m_window, QRect(0, 0, 50, 50));
    b.overlay->set_input(Overlay::channel_pointer, Overlay::area_all, Overlay::propagation_block);
    b.overlay->set_input(Overlay::channel_keyboard, Overlay::area_none, Overlay::propagation_block);
    b.surface->commit(KWayland::Client::Surface::CommitFlag::None);
    // The default state is exclusive too, so wait for the server to apply the commit.
    QTRY_COMPARE(m_window->surface()->overlays().size(), 1);
    QTRY_COMPARE(serverOverlay(0)->input(WindowOverlayChannel::Pointer).area, WindowOverlayArea::All);
    QTRY_COMPARE(b.overlay->inputState(Overlay::channel_pointer), std::optional<uint32_t>(Overlay::state_exclusive));

    QSignalSpy aEntered(m_a->pointer.get(), &Test::WlPointer::entered);
    QSignalSpy bEntered(m_b->pointer.get(), &Test::WlPointer::entered);
    QSignalSpy bLeft(m_b->pointer.get(), &Test::WlPointer::left);
    QSignalSpy aKey(m_a->keyboard.get(), &Test::WlKeyboard::key);
    QSignalSpy bKey(m_b->keyboard.get(), &Test::WlKeyboard::key);

    quint32 timestamp = 0;
    // Far from b's own surface, but over the window.
    Test::pointerMotion(QPointF(250, 250), timestamp++);
    QVERIFY(bEntered.wait());
    QCOMPARE(aEntered.count(), 0);

    Test::keyboardKeyPressed(KEY_A, timestamp++);
    Test::keyboardKeyReleased(KEY_A, timestamp++);
    QTRY_COMPARE(aKey.count(), 2);
    QCOMPARE(bKey.count(), 0);

    // Pointer "all" never extends beyond the window.
    Test::pointerMotion(QPointF(1000, 900), timestamp++);
    QVERIFY(bLeft.wait());
}

void WindowOverlayTest::testBlockStopsWalk()
{
    OverlaySurface b = createOverlay(m_b.get(), m_window, QRect(0, 0, 50, 50));
    b.overlay->set_input(Overlay::channel_pointer, Overlay::area_all, Overlay::propagation_pass);
    b.surface->commit(KWayland::Client::Surface::CommitFlag::None);
    OverlaySurface c = createOverlay(m_c.get(), m_window, QRect(0, 0, 50, 50));
    c.overlay->set_input(Overlay::channel_pointer, Overlay::area_all, Overlay::propagation_block);
    c.surface->commit(KWayland::Client::Surface::CommitFlag::None);
    QTRY_COMPARE(b.overlay->inputState(Overlay::channel_pointer), std::optional<uint32_t>(Overlay::state_inactive));
    QTRY_COMPARE(c.overlay->inputState(Overlay::channel_pointer), std::optional<uint32_t>(Overlay::state_exclusive));

    QSignalSpy aEntered(m_a->pointer.get(), &Test::WlPointer::entered);
    QSignalSpy bEntered(m_b->pointer.get(), &Test::WlPointer::entered);
    QSignalSpy cEntered(m_c->pointer.get(), &Test::WlPointer::entered);
    quint32 timestamp = 0;
    Test::pointerMotion(QPointF(150, 150), timestamp++);
    QVERIFY(cEntered.wait());
    QVERIFY(!bEntered.wait(100));
    QCOMPARE(aEntered.count(), 0);
}

void WindowOverlayTest::testRegion()
{
    OverlaySurface b = createOverlay(m_b.get(), m_window, QRect(0, 0, 50, 50));
    QTRY_COMPARE(b.overlay->inputState(Overlay::channel_pointer), std::optional<uint32_t>(Overlay::state_exclusive));

    QSignalSpy aEntered(m_a->pointer.get(), &Test::WlPointer::entered);
    QSignalSpy bEntered(m_b->pointer.get(), &Test::WlPointer::entered);
    QSignalSpy bLeft(m_b->pointer.get(), &Test::WlPointer::left);
    QSignalSpy aButton(m_a->pointer.get(), &Test::WlPointer::buttonStateChanged);
    QSignalSpy bButton(m_b->pointer.get(), &Test::WlPointer::buttonStateChanged);

    quint32 timestamp = 0;
    // Inside b: only b.
    Test::pointerMotion(QPointF(120, 120), timestamp++);
    QVERIFY(bEntered.wait());
    QCOMPARE(bEntered.first().at(2).toPointF(), QPointF(20, 20));
    Test::pointerButtonPressed(BTN_LEFT, timestamp++);
    Test::pointerButtonReleased(BTN_LEFT, timestamp++);
    QTRY_COMPARE(bButton.count(), 2);
    QCOMPARE(aButton.count(), 0);
    QCOMPARE(aEntered.count(), 0);

    // Outside b: a.
    Test::pointerMotion(QPointF(250, 250), timestamp++);
    QVERIFY(aEntered.wait());
    QTRY_COMPARE(bLeft.count(), 1);

    // An input region change re-routes without pointer motion.
    Test::pointerMotion(QPointF(120, 120), timestamp++);
    QTRY_COMPARE(bEntered.count(), 2);
    auto emptyRegion = m_b->connection->compositor->createRegion(QRegion());
    b.surface->setInputRegion(emptyRegion.get());
    b.surface->commit(KWayland::Client::Surface::CommitFlag::None);
    QTRY_COMPARE(bLeft.count(), 2);
    QTRY_COMPARE(aEntered.count(), 2);
}

void WindowOverlayTest::testRegionOutsideWindow()
{
    // The part of the overlay outside the window's bounds receives input.
    OverlaySurface b = createOverlay(m_b.get(), m_window, QRect(-40, -40, 60, 60));
    QTRY_COMPARE(m_window->surface()->overlays().size(), 1);
    QTRY_VERIFY(serverOverlay(0)->surface()->isMapped());

    QVERIFY(m_window->hitTest(QPointF(70, 70)));
    QSignalSpy bEntered(m_b->pointer.get(), &Test::WlPointer::entered);
    quint32 timestamp = 0;
    Test::pointerMotion(QPointF(70, 70), timestamp++);
    QVERIFY(bEntered.wait());
    QCOMPARE(bEntered.first().at(2).toPointF(), QPointF(10, 10));
}

void WindowOverlayTest::testKeyboardPass()
{
    OverlaySurface b = createOverlay(m_b.get(), m_window, QRect(0, 0, 50, 50));
    b.overlay->set_input(Overlay::channel_keyboard, Overlay::area_all, Overlay::propagation_pass);
    b.overlay->set_input(Overlay::channel_pointer, Overlay::area_all, Overlay::propagation_pass);
    b.surface->commit(KWayland::Client::Surface::CommitFlag::None);
    QTRY_COMPARE(b.overlay->inputState(Overlay::channel_keyboard), std::optional<uint32_t>(Overlay::state_shared));

    QSignalSpy aKey(m_a->keyboard.get(), &Test::WlKeyboard::key);
    QSignalSpy bKey(m_b->keyboard.get(), &Test::WlKeyboard::key);
    QSignalSpy bModifiers(m_b->keyboard.get(), &Test::WlKeyboard::modifiers);
    quint32 timestamp = 0;
    Test::pointerMotion(QPointF(150, 150), timestamp++);
    Test::keyboardKeyPressed(KEY_LEFTCTRL, timestamp++);
    Test::keyboardKeyPressed(KEY_A, timestamp++);
    Test::keyboardKeyReleased(KEY_A, timestamp++);
    Test::keyboardKeyReleased(KEY_LEFTCTRL, timestamp++);
    QTRY_COMPARE(aKey.count(), 4);
    QTRY_COMPARE(bKey.count(), 4);
    QTRY_VERIFY(std::ranges::any_of(bModifiers, [](const QList<QVariant> &args) {
        return args.at(1).value<uint32_t>() != 0;
    }));
}

void WindowOverlayTest::testKeyboardBlock()
{
    QSignalSpy aLeft(m_a->keyboard.get(), &Test::WlKeyboard::leave);
    OverlaySurface b = createOverlay(m_b.get(), m_window, QRect(0, 0, 50, 50));
    b.overlay->set_input(Overlay::channel_keyboard, Overlay::area_all, Overlay::propagation_block);
    b.surface->commit(KWayland::Client::Surface::CommitFlag::None);
    QTRY_COMPARE(b.overlay->inputState(Overlay::channel_keyboard), std::optional<uint32_t>(Overlay::state_exclusive));

    // The game sees "lost key input", not "deactivated".
    QTRY_COMPARE(aLeft.count(), 1);
    QVERIFY(m_window->isActive());
    QCOMPARE(waylandServer()->seat()->focusedKeyboardSurface(), m_window->surface());

    QSignalSpy aKey(m_a->keyboard.get(), &Test::WlKeyboard::key);
    QSignalSpy bKey(m_b->keyboard.get(), &Test::WlKeyboard::key);
    quint32 timestamp = 0;
    Test::keyboardKeyPressed(KEY_A, timestamp++);
    Test::keyboardKeyReleased(KEY_A, timestamp++);
    QTRY_COMPARE(bKey.count(), 2);
    QCOMPARE(aKey.count(), 0);
}

void WindowOverlayTest::testKeyboardScreenLocked()
{
    OverlaySurface b = createOverlay(m_b.get(), m_window, QRect(0, 0, 50, 50));
    b.overlay->set_input(Overlay::channel_keyboard, Overlay::area_all, Overlay::propagation_pass);
    b.surface->commit(KWayland::Client::Surface::CommitFlag::None);
    QTRY_COMPARE(b.overlay->inputState(Overlay::channel_keyboard), std::optional<uint32_t>(Overlay::state_shared));

    QVERIFY(Test::lockScreen());
    QTRY_COMPARE(b.overlay->inputState(Overlay::channel_keyboard), std::optional<uint32_t>(Overlay::state_inactive));
    QSignalSpy bKey(m_b->keyboard.get(), &Test::WlKeyboard::key);
    quint32 timestamp = 0;
    Test::keyboardKeyPressed(KEY_A, timestamp++);
    Test::keyboardKeyReleased(KEY_A, timestamp++);
    QVERIFY(!bKey.wait(100));
    QVERIFY(Test::unlockScreen());
    QTRY_COMPARE(b.overlay->inputState(Overlay::channel_keyboard), std::optional<uint32_t>(Overlay::state_shared));
}

void WindowOverlayTest::testTouch()
{
    OverlaySurface b = createOverlay(m_b.get(), m_window, QRect(0, 0, 50, 50));
    b.overlay->set_input(Overlay::channel_touch, Overlay::area_region, Overlay::propagation_pass);
    b.surface->commit(KWayland::Client::Surface::CommitFlag::None);
    QTRY_COMPARE(b.overlay->inputState(Overlay::channel_touch), std::optional<uint32_t>(Overlay::state_shared));

    QSignalSpy aDown(m_a->touch.get(), &Test::WlTouch::touchDown);
    QSignalSpy bDown(m_b->touch.get(), &Test::WlTouch::touchDown);
    QSignalSpy aMotion(m_a->touch.get(), &Test::WlTouch::touchMotion);
    QSignalSpy bMotion(m_b->touch.get(), &Test::WlTouch::touchMotion);
    QSignalSpy aUp(m_a->touch.get(), &Test::WlTouch::touchUp);
    QSignalSpy bUp(m_b->touch.get(), &Test::WlTouch::touchUp);

    quint32 timestamp = 0;
    // Down on a, then slide into b's region: stays with a only.
    Test::touchDown(0, QPointF(250, 250), timestamp++);
    QVERIFY(aDown.wait());
    Test::touchMotion(0, QPointF(120, 120), timestamp++);
    QVERIFY(aMotion.wait());
    QCOMPARE(bMotion.count(), 0);
    Test::touchUp(0, timestamp++);
    QVERIFY(aUp.wait());
    QCOMPARE(bDown.count(), 0);

    // Down in b's region reaches a and b, and up reaches both.
    Test::touchDown(1, QPointF(120, 120), timestamp++);
    QTRY_COMPARE(aDown.count(), 2);
    QTRY_COMPARE(bDown.count(), 1);
    QCOMPARE(bDown.first().at(4).toPointF(), QPointF(20, 20));
    Test::touchUp(1, timestamp++);
    QTRY_COMPARE(aUp.count(), 2);
    QTRY_COMPARE(bUp.count(), 1);
}

void WindowOverlayTest::testPointerLock()
{
    quint32 timestamp = 0;
    Test::pointerMotion(QPointF(120, 120), timestamp++);
    QSignalSpy aEntered(m_a->pointer.get(), &Test::WlPointer::entered);
    QTRY_VERIFY(m_a->pointer->enteredSurface());

    auto lock = m_a->connection->pointerConstraints->lockPointer(m_surface.get(), m_a->pointer.get(), nullptr, Test::WlPointerConstraints::lifetime_persistent);
    QSignalSpy lockedSpy(lock.get(), &Test::WlLockedPointer::locked);
    QSignalSpy unlockedSpy(lock.get(), &Test::WlLockedPointer::unlocked);
    m_surface->commit(KWayland::Client::Surface::CommitFlag::None);
    QVERIFY(lockedSpy.wait());

    // A region overlay under the locked cursor gets nothing.
    OverlaySurface b = createOverlay(m_b.get(), m_window, QRect(0, 0, 50, 50));
    QSignalSpy bEntered(m_b->pointer.get(), &Test::WlPointer::entered);
    QTRY_COMPARE(b.overlay->inputState(Overlay::channel_pointer), std::optional<uint32_t>(Overlay::state_inactive));
    QVERIFY(!bEntered.wait(100));

    // pointer all + block suspends the lock, and it resumes on release.
    b.overlay->set_input(Overlay::channel_pointer, Overlay::area_all, Overlay::propagation_block);
    b.surface->commit(KWayland::Client::Surface::CommitFlag::None);
    QVERIFY(unlockedSpy.wait());
    QTRY_COMPARE(bEntered.count(), 1);
    QVERIFY(!input()->pointer()->isConstrained());

    b.overlay->set_input(Overlay::channel_pointer, Overlay::area_none, Overlay::propagation_block);
    b.surface->commit(KWayland::Client::Surface::CommitFlag::None);
    QTRY_COMPARE(lockedSpy.count(), 2);
    QVERIFY(input()->pointer()->isConstrained());
}

void WindowOverlayTest::testCursor()
{
    OverlaySurface b = createOverlay(m_b.get(), m_window, QRect(0, 0, 50, 50));
    b.overlay->set_input(Overlay::channel_pointer, Overlay::area_all, Overlay::propagation_pass);
    b.surface->commit(KWayland::Client::Surface::CommitFlag::None);
    QTRY_COMPARE(b.overlay->inputState(Overlay::channel_pointer), std::optional<uint32_t>(Overlay::state_shared));

    quint32 timestamp = 0;
    QSignalSpy aEntered(m_a->pointer.get(), &Test::WlPointer::entered);
    QSignalSpy bEntered(m_b->pointer.get(), &Test::WlPointer::entered);
    Test::pointerMotion(QPointF(150, 150), timestamp++);
    QTRY_COMPARE(aEntered.count(), 1);
    QTRY_COMPARE(bEntered.count(), 1);

    PointerInterface *pointer = waylandServer()->seat()->pointer();
    QCOMPARE(pointer->cursorSurface(), serverOverlay(0)->surface());
    QSignalSpy cursorChanged(pointer, &PointerInterface::cursorChanged);

    // Only the topmost receiver may set the cursor.
    auto aCursor = Test::createSurface(m_a->connection->compositor);
    Test::render(m_a->connection->shm, aCursor.get(), QSize(8, 8), Qt::green);
    m_a->pointer->setCursor(aCursor.get());
    m_a->connection->sync();
    QVERIFY(!cursorChanged.wait(100));

    auto bCursor = Test::createSurface(m_b->connection->compositor);
    Test::render(m_b->connection->shm, bCursor.get(), QSize(8, 8), Qt::yellow);
    m_b->pointer->setCursor(bCursor.get());
    QVERIFY(cursorChanged.wait());

    // A drag started in b stays with b until the button is released.
    Test::pointerButtonPressed(BTN_LEFT, timestamp++);
    Test::pointerMotion(QPointF(1000, 900), timestamp++);
    QCOMPARE(pointer->cursorSurface(), serverOverlay(0)->surface());
    Test::pointerButtonReleased(BTN_LEFT, timestamp++);
    QTRY_VERIFY(pointer->cursorSurface() != serverOverlay(0)->surface());
}

void WindowOverlayTest::testCaptureAndEffectMode()
{
    OverlaySurface b = createOverlay(m_b.get(), m_window, QRect(0, 0, 50, 50));
    QTRY_COMPARE(m_window->surface()->overlays().size(), 1);
    SurfaceItem *item = nullptr;
    const auto children = m_window->windowItem()->childItems();
    for (Item *child : children) {
        if (auto surfaceItem = qobject_cast<SurfaceItemWayland *>(child); surfaceItem && surfaceItem->surface() == serverOverlay(0)->surface()) {
            item = surfaceItem;
        }
    }
    QVERIFY(item);
    QVERIFY(!item->isExcludedFromCapture());
    QVERIFY(!item->ignoresParentEffects());

    // A window screencast refreshes when only the overlay changes.
    QSignalSpy damagedSpy(m_window, &Window::damaged);
    Test::render(m_b->connection->shm, b.surface.get(), QSize(50, 50), Qt::green);
    QVERIFY(damagedSpy.wait());

    b.overlay->set_capture(Overlay::capture_hidden);
    b.overlay->set_effect_mode(Overlay::effect_mode_rigid);
    b.surface->commit(KWayland::Client::Surface::CommitFlag::None);
    QTRY_VERIFY(item->isExcludedFromCapture());
    QVERIFY(item->ignoresParentEffects());

    // A rigid overlay hides as soon as the window starts minimizing.
    m_window->setMinimized(true);
    QVERIFY(!item->explicitVisible());
    QTRY_COMPARE(b.overlay->inputState(Overlay::channel_pointer), std::optional<uint32_t>(Overlay::state_inactive));
    m_window->setMinimized(false);
    QVERIFY(item->explicitVisible());
}

void WindowOverlayTest::testCommitTiming()
{
    OverlaySurface b = createOverlay(m_b.get(), m_window, QRect(0, 0, 50, 50));
    QTRY_COMPARE(m_window->surface()->overlays().size(), 1);
    WindowOverlayV1 *serverB = serverOverlay(0);

    b.overlay->set_position(30, 40);
    b.overlay->set_layer(3);
    m_b->connection->sync();
    QCOMPARE(serverB->position(), QPoint(0, 0));
    QCOMPARE(serverB->layer(), 0);

    b.surface->commit(KWayland::Client::Surface::CommitFlag::None);
    QTRY_COMPARE(serverB->position(), QPoint(30, 40));
    QCOMPARE(serverB->layer(), 3);
}

void WindowOverlayTest::testKeyboardRegionError()
{
    OverlaySurface b = createOverlay(m_b.get(), m_window, QRect(0, 0, 50, 50));
    QSignalSpy errorSpy(m_b->connection->connection, &KWayland::Client::ConnectionThread::errorOccurred);
    b.overlay->set_input(Overlay::channel_keyboard, Overlay::area_region, Overlay::propagation_block);
    QVERIFY(errorSpy.wait());
    QCOMPARE(m_b->connection->connection->errorCode(), EPROTO);
}

void WindowOverlayTest::testSecondOverlayError()
{
    OverlaySurface b = createOverlay(m_b.get(), m_window, QRect(0, 0, 50, 50));
    QSignalSpy errorSpy(m_b->connection->connection, &KWayland::Client::ConnectionThread::errorOccurred);
    auto second = std::make_unique<Test::WindowOverlayV1>(m_b->connection->windowOverlayManager->get_overlay(*b.surface, m_window->internalId().toString()));
    QVERIFY(errorSpy.wait());
    QCOMPARE(m_b->connection->connection->errorCode(), EPROTO);
}

void WindowOverlayTest::testDetachedDuringGrab()
{
    // A held button freezes the receivers. If the overlay is detached meanwhile, it gets a leave,
    // not motion it can no longer be mapped into.
    OverlaySurface b = createOverlay(m_b.get(), m_window, QRect(0, 0, 50, 50));
    QTRY_COMPARE(b.overlay->inputState(Overlay::channel_pointer), std::optional<uint32_t>(Overlay::state_exclusive));

    QSignalSpy bEntered(m_b->pointer.get(), &Test::WlPointer::entered);
    QSignalSpy bLeft(m_b->pointer.get(), &Test::WlPointer::left);
    QSignalSpy bMotion(m_b->pointer.get(), &Test::WlPointer::motion);
    quint32 timestamp = 0;
    Test::pointerMotion(QPointF(120, 120), timestamp++);
    QVERIFY(bEntered.wait());
    Test::pointerButtonPressed(BTN_LEFT, timestamp++);

    b.overlay.reset();
    m_b->connection->sync();
    QTRY_VERIFY(m_window->surface()->overlays().isEmpty());

    Test::pointerMotion(QPointF(130, 130), timestamp++);
    QTRY_COMPARE(bLeft.count(), 1);
    QVERIFY(std::ranges::none_of(bMotion, [](const QList<QVariant> &args) {
        return args.at(0).toPointF() == QPointF(0, 0);
    }));
    Test::pointerButtonReleased(BTN_LEFT, timestamp++);
}

void WindowOverlayTest::testCursorOfLowerReceiver()
{
    // The window sets its cursor while an overlay owns it: it's remembered and shown once the
    // window owns the cursor again.
    OverlaySurface b = createOverlay(m_b.get(), m_window, QRect(0, 0, 50, 50));
    b.overlay->set_input(Overlay::channel_pointer, Overlay::area_all, Overlay::propagation_pass);
    b.surface->commit(KWayland::Client::Surface::CommitFlag::None);
    QTRY_COMPARE(b.overlay->inputState(Overlay::channel_pointer), std::optional<uint32_t>(Overlay::state_shared));

    QSignalSpy aEntered(m_a->pointer.get(), &Test::WlPointer::entered);
    quint32 timestamp = 0;
    Test::pointerMotion(QPointF(150, 150), timestamp++);
    QTRY_COMPARE(aEntered.count(), 1);

    PointerInterface *pointer = waylandServer()->seat()->pointer();
    QTRY_COMPARE(pointer->cursorSurface(), serverOverlay(0)->surface());
    QList<PointerCursor> cursors;
    connect(pointer, &PointerInterface::cursorChanged, this, [&cursors](const PointerCursor &cursor) {
        cursors.append(cursor);
    });

    auto aCursor = Test::createSurface(m_a->connection->compositor);
    Test::render(m_a->connection->shm, aCursor.get(), QSize(8, 8), Qt::green);
    m_a->pointer->setCursor(aCursor.get());
    m_a->connection->sync();
    QTest::qWait(50);
    QVERIFY(cursors.isEmpty());

    b.overlay->set_input(Overlay::channel_pointer, Overlay::area_none, Overlay::propagation_pass);
    b.surface->commit(KWayland::Client::Surface::CommitFlag::None);
    QTRY_COMPARE(pointer->cursorSurface(), m_window->surface());
    QTRY_VERIFY(!cursors.isEmpty());
    const auto surfaceCursor = std::get_if<PointerSurfaceCursor *>(&cursors.last());
    QVERIFY(surfaceCursor);
    QVERIFY((*surfaceCursor)->surface());
    QCOMPARE((*surfaceCursor)->surface()->client(), m_window->surface()->client());
}

void WindowOverlayTest::testAdaptiveSyncFollowsWindow()
{
    // Under adaptive sync the window alone sets the refresh rate: an overlay commit doesn't start
    // a frame of its own, it goes out with the window's next frame.
    RenderLoop *loop = workspace()->outputs().front()->backendOutput()->renderLoop();
    loop->setPresentationMode(PresentationMode::AdaptiveSync);
    const auto resetMode = qScopeGuard([loop]() {
        loop->setPresentationMode(PresentationMode::VSync);
    });

    OverlaySurface b = createOverlay(m_b.get(), m_window, QRect(0, 0, 50, 50));
    QTRY_COMPARE(m_window->surface()->overlays().size(), 1);
    QTRY_VERIFY(serverOverlay(0)->surface()->isMapped());
    // The window's open animation repaints it every frame; wait until only commits drive frames.
    QTRY_VERIFY(!m_window->windowItem()->hasEffects());

    const auto renderWindow = [this]() {
        Test::render(m_a->connection->shm, m_surface.get(), QSize(200, 200), Qt::blue);
        m_a->connection->sync();
    };
    const auto renderOverlay = [this, &b]() {
        Test::render(m_b->connection->shm, b.surface.get(), QSize(50, 50), Qt::red);
        m_b->connection->sync();
    };

    // The window renders at about 100 fps, so it drives the refresh rate.
    for (int i = 0; i < 6 && loop->repaintDriver() != m_window->windowItem(); ++i) {
        renderWindow();
        QTest::qWait(10);
    }
    QCOMPARE(loop->repaintDriver(), m_window->windowItem());

    // Counts, not QSignalSpy::wait(): a frame can be requested while a client round trip spins the
    // event loop, before a wait would start listening.
    QSignalSpy frames(loop, &RenderLoop::frameRequested);
    QTest::qWait(15);
    frames.clear();

    // The fallback shows an overlay after 33 ms, so "no frame yet" is only checked while less
    // time than that has passed; on a slow machine the check is skipped rather than failing.
    QElapsedTimer sinceOverlay;
    const auto verifyNoFrameYet = [&frames, &sinceOverlay]() {
        if (sinceOverlay.elapsed() < 30) {
            QCOMPARE(frames.count(), 0);
        }
    };

    // An overlay commit alone doesn't start a frame...
    sinceOverlay.start();
    renderOverlay();
    QTest::qWait(15);
    verifyNoFrameYet();
    // ...the window's next frame takes it along.
    renderWindow();
    QTRY_VERIFY_WITH_TIMEOUT(!frames.isEmpty(), 40);

    // If the window's frame doesn't come, the overlay is still shown within a bounded time.
    QTest::qWait(15);
    frames.clear();
    sinceOverlay.start();
    renderOverlay();
    QTest::qWait(15);
    verifyNoFrameYet();
    QTRY_VERIFY_WITH_TIMEOUT(!frames.isEmpty(), 80);

    // Without adaptive sync, an overlay commit is presented on the next refresh as before.
    loop->setPresentationMode(PresentationMode::VSync);
    QTest::qWait(20);
    frames.clear();
    renderOverlay();
    QTRY_VERIFY_WITH_TIMEOUT(!frames.isEmpty(), 40);
}

#if KWIN_BUILD_X11
void WindowOverlayTest::testXwaylandTarget()
{
    Test::XcbConnectionPtr c = Test::createX11Connection();
    QVERIFY(!xcb_connection_has_error(c.get()));

    const xcb_window_t root = kwinApp()->x11RootWindow();
    const xcb_window_t windowId = xcb_generate_id(c.get());
    const Rect geometry(300, 300, 200, 150);
    xcb_create_window(c.get(), XCB_COPY_FROM_PARENT, windowId, root, geometry.x(), geometry.y(), geometry.width(), geometry.height(),
                      0, XCB_WINDOW_CLASS_INPUT_OUTPUT, XCB_COPY_FROM_PARENT, 0, nullptr);
    xcb_size_hints_t hints{};
    xcb_icccm_size_hints_set_position(&hints, 1, geometry.x(), geometry.y());
    xcb_icccm_size_hints_set_size(&hints, 1, geometry.width(), geometry.height());
    xcb_icccm_set_wm_normal_hints(c.get(), windowId, &hints);
    NETWinInfo info(c.get(), windowId, root, NET::WMAllProperties, NET::WM2AllProperties);
    info.setWindowType(NET::Normal);
    xcb_map_window(c.get(), windowId);
    xcb_flush(c.get());

    QSignalSpy windowCreatedSpy(workspace(), &Workspace::windowAdded);
    QVERIFY(windowCreatedSpy.wait());
    X11Window *window = windowCreatedSpy.last().first().value<X11Window *>();
    QVERIFY(window);
    QVERIFY(Test::waitForWaylandSurface(window));
    workspace()->activateWindow(window);

    // b sits partly over the server-side decoration.
    const int titleHeight = window->frameMargins().top();
    OverlaySurface b = createOverlay(m_b.get(), window, QRect(0, -titleHeight / 2, 60, 60));
    b.overlay->set_input(Overlay::channel_keyboard, Overlay::area_all, Overlay::propagation_block);
    b.surface->commit(KWayland::Client::Surface::CommitFlag::None);
    QTRY_COMPARE(window->surface()->overlays().size(), 1);
    WindowOverlayV1 *serverB = window->surface()->overlays().first();
    QTRY_COMPARE(serverB->input(WindowOverlayChannel::Keyboard).area, WindowOverlayArea::All);
    QTRY_COMPARE(b.overlay->configureSize, window->clientGeometry().size().toSize());

    // Placement is relative to the client area.
    QCOMPARE(serverB->offset(), window->mapToLocal(window->clientGeometry().topLeft()) + QPointF(0, -titleHeight / 2));

    // Pointer over the part above the decoration goes to b.
    const QPointF overDecoration = window->clientGeometry().topLeft() + QPointF(10, -titleHeight / 4.0);
    QVERIFY(window->hitTest(overDecoration));
    QSignalSpy bEntered(m_b->pointer.get(), &Test::WlPointer::entered);
    quint32 timestamp = 0;
    Test::pointerMotion(overDecoration, timestamp++);
    QVERIFY(bEntered.wait());

    // Keyboard block: keys go to b, and the XWayland window keeps being the requested focus.
    QTRY_VERIFY(window->isActive());
    QCOMPARE(waylandServer()->seat()->focusedKeyboardSurface(), window->surface());
    QTRY_COMPARE(waylandServer()->seat()->keyboard()->receivers(), QList<SurfaceInterface *>{serverB->surface()});

    xcb_destroy_window(c.get(), windowId);
    xcb_flush(c.get());
    QSignalSpy closedSpy(b.overlay.get(), &Test::WindowOverlayV1::closedReceived);
    QVERIFY(closedSpy.wait());
}
#endif

} // namespace KWin

WAYLANDTEST_MAIN(KWin::WindowOverlayTest)
#include "window_overlay_test.moc"
