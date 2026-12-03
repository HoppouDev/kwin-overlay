/*
    SPDX-FileCopyrightText: 2026 KDE contributors

    SPDX-License-Identifier: LGPL-2.1-only OR LGPL-3.0-only OR LicenseRef-KDE-Accepted-LGPL
*/
#include <QTest>

#include "wayland/windowoverlay_v1.h"

using namespace KWin;

using Area = WindowOverlayArea;
using Propagation = WindowOverlayPropagation;
using State = WindowOverlayInputState;
using Channel = WindowOverlayChannel;

namespace
{

struct LayerSpec
{
    int client = 0;
    Area area = Area::Region;
    Propagation propagation = Propagation::Block;
    RectF region = RectF(0, 0, 10, 10);
    bool visible = true;
    bool active = true;
    bool locked = false;
};

}

Q_DECLARE_METATYPE(LayerSpec)
Q_DECLARE_METATYPE(QList<LayerSpec>)

static const int s_clients[8] = {};

static QList<WindowOverlayLayer> makeStack(const QList<LayerSpec> &specs, Channel channel)
{
    QList<WindowOverlayLayer> stack;
    for (const LayerSpec &spec : specs) {
        WindowOverlayLayer layer;
        layer.client = &s_clients[spec.client];
        layer.input[size_t(channel)] = WindowOverlayInputSettings{spec.area, spec.propagation};
        layer.visible = spec.visible;
        layer.targetActive = spec.active;
        layer.targetLocked = spec.locked;
        layer.inputBounds = spec.region;
        // The specs outlive the stack: they belong to the test function's data.
        layer.containsInput = [](const void *context, const QPointF &position) {
            return static_cast<const RectF *>(context)->contains(position);
        };
        layer.inputContext = &spec.region;
        stack.append(layer);
    }
    return stack;
}

class TestWindowOverlayRoute : public QObject
{
    Q_OBJECT

private Q_SLOTS:
    void testRoute_data();
    void testRoute();
    void testState_data();
    void testState();
};

void TestWindowOverlayRoute::testRoute_data()
{
    QTest::addColumn<QList<LayerSpec>>("stack");
    QTest::addColumn<Channel>("channel");
    QTest::addColumn<QPointF>("position");
    QTest::addColumn<bool>("targetHit");
    QTest::addColumn<QList<int>>("expected");

    const QPointF inside(5, 5);
    const QPointF outside(50, 50);

    QTest::newRow("no overlays") << QList<LayerSpec>{} << Channel::Pointer << inside << true << QList<int>{-1};

    QTest::newRow("region block inside") << QList<LayerSpec>{{.client = 1}} << Channel::Pointer << inside << true << QList<int>{0};
    QTest::newRow("region block outside") << QList<LayerSpec>{{.client = 1}} << Channel::Pointer << outside << true << QList<int>{-1};
    QTest::newRow("region pass inside") << QList<LayerSpec>{{.client = 1, .propagation = Propagation::Pass}} << Channel::Pointer << inside << true << QList<int>{0, -1};

    QTest::newRow("pass chain") << QList<LayerSpec>{
        {.client = 1, .area = Area::All, .propagation = Propagation::Pass},
        {.client = 2, .area = Area::All, .propagation = Propagation::Pass},
    } << Channel::Pointer << outside
                                << true << QList<int>{1, 0, -1};

    QTest::newRow("pass with none") << QList<LayerSpec>{
        {.client = 1, .area = Area::All, .propagation = Propagation::Pass},
        {.client = 2, .area = Area::None},
    } << Channel::Pointer << inside << true
                                    << QList<int>{0, -1};

    QTest::newRow("block stops the walk") << QList<LayerSpec>{
        {.client = 1, .area = Area::All, .propagation = Propagation::Pass},
        {.client = 2, .area = Area::All, .propagation = Propagation::Block},
    } << Channel::Pointer << inside << true
                                          << QList<int>{1};

    QTest::newRow("reversed layer order") << QList<LayerSpec>{
        {.client = 2, .area = Area::All, .propagation = Propagation::Block},
        {.client = 1, .area = Area::All, .propagation = Propagation::Pass},
    } << Channel::Pointer << inside << true
                                          << QList<int>{1, 0};

    QTest::newRow("all outside the window and its region") << QList<LayerSpec>{{.client = 1, .area = Area::All}} << Channel::Pointer << outside << false << QList<int>{-1};
    QTest::newRow("all over own region outside the window") << QList<LayerSpec>{{.client = 1, .area = Area::All}} << Channel::Pointer << inside << false << QList<int>{0};
    QTest::newRow("pass region outside the window") << QList<LayerSpec>{{.client = 1, .propagation = Propagation::Pass}} << Channel::Pointer << inside << false << QList<int>{0};

    QTest::newRow("one receiver per client") << QList<LayerSpec>{
        {.client = 1, .propagation = Propagation::Pass},
        {.client = 1, .propagation = Propagation::Pass},
    } << Channel::Pointer << inside << true << QList<int>{1, -1};
    QTest::newRow("hidden lower overlay still blocks") << QList<LayerSpec>{
        {.client = 1, .propagation = Propagation::Block},
        {.client = 1, .propagation = Propagation::Pass},
    } << Channel::Pointer << inside << true << QList<int>{1};

    QTest::newRow("invisible") << QList<LayerSpec>{{.client = 1, .area = Area::All, .visible = false}} << Channel::Pointer << inside << true << QList<int>{-1};

    QTest::newRow("locked region") << QList<LayerSpec>{{.client = 1, .locked = true}} << Channel::Pointer << inside << true << QList<int>{-1};
    QTest::newRow("locked all pass") << QList<LayerSpec>{{.client = 1, .area = Area::All, .propagation = Propagation::Pass, .locked = true}} << Channel::Pointer << inside << true << QList<int>{0, -1};
    QTest::newRow("locked region touch") << QList<LayerSpec>{{.client = 1, .locked = true}} << Channel::Touch << inside << true << QList<int>{0};

    QTest::newRow("keyboard all pass") << QList<LayerSpec>{{.client = 1, .area = Area::All, .propagation = Propagation::Pass}} << Channel::Keyboard << QPointF() << true << QList<int>{0, -1};
    QTest::newRow("keyboard all block") << QList<LayerSpec>{{.client = 1, .area = Area::All}} << Channel::Keyboard << QPointF() << true << QList<int>{0};
    QTest::newRow("keyboard inactive target") << QList<LayerSpec>{{.client = 1, .area = Area::All, .active = false}} << Channel::Keyboard << QPointF() << true << QList<int>{-1};
    QTest::newRow("keyboard none") << QList<LayerSpec>{{.client = 1, .area = Area::None}} << Channel::Keyboard << QPointF() << true << QList<int>{-1};
}

void TestWindowOverlayRoute::testRoute()
{
    QFETCH(QList<LayerSpec>, stack);
    QFETCH(Channel, channel);
    QFETCH(QPointF, position);
    QFETCH(bool, targetHit);
    QFETCH(QList<int>, expected);

    const auto receivers = WindowOverlayRules::route(makeStack(stack, channel), channel, position, targetHit);
    QCOMPARE(QList<int>(receivers.begin(), receivers.end()), expected);
}

void TestWindowOverlayRoute::testState_data()
{
    QTest::addColumn<QList<LayerSpec>>("stack");
    QTest::addColumn<Channel>("channel");
    QTest::addColumn<QList<State>>("expected");

    QTest::newRow("single block") << QList<LayerSpec>{{.client = 1, .area = Area::All}} << Channel::Pointer << QList<State>{State::Exclusive};
    QTest::newRow("single pass") << QList<LayerSpec>{{.client = 1, .area = Area::All, .propagation = Propagation::Pass}} << Channel::Pointer << QList<State>{State::Shared};
    QTest::newRow("none") << QList<LayerSpec>{{.client = 1, .area = Area::None}} << Channel::Pointer << QList<State>{State::Inactive};

    QTest::newRow("pass chain") << QList<LayerSpec>{
        {.client = 1, .area = Area::All, .propagation = Propagation::Pass},
        {.client = 2, .area = Area::All, .propagation = Propagation::Pass},
    } << Channel::Pointer << QList<State>{State::Shared, State::Shared};

    QTest::newRow("pass with none") << QList<LayerSpec>{
        {.client = 1, .area = Area::All, .propagation = Propagation::Pass},
        {.client = 2, .area = Area::None},
    } << Channel::Pointer << QList<State>{State::Shared, State::Inactive};

    QTest::newRow("covered by all block") << QList<LayerSpec>{
        {.client = 1, .area = Area::All, .propagation = Propagation::Pass},
        {.client = 2, .area = Area::All, .propagation = Propagation::Block},
    } << Channel::Pointer << QList<State>{State::Inactive, State::Exclusive};

    QTest::newRow("block below a pass overlay") << QList<LayerSpec>{
        {.client = 1, .area = Area::Region, .propagation = Propagation::Block},
        {.client = 2, .area = Area::Region, .propagation = Propagation::Pass},
    } << Channel::Pointer << QList<State>{State::Shared, State::Shared};

    QTest::newRow("block below a disjoint pass overlay") << QList<LayerSpec>{
        {.client = 1, .area = Area::Region, .propagation = Propagation::Block},
        {.client = 2, .area = Area::Region, .propagation = Propagation::Pass, .region = RectF(20, 20, 10, 10)},
    } << Channel::Pointer << QList<State>{State::Exclusive, State::Shared};

    QTest::newRow("shadowed by the same client") << QList<LayerSpec>{
        {.client = 1, .area = Area::All, .propagation = Propagation::Pass},
        {.client = 1, .area = Area::All, .propagation = Propagation::Pass},
    } << Channel::Pointer << QList<State>{State::Inactive, State::Shared};

    QTest::newRow("invisible") << QList<LayerSpec>{{.client = 1, .area = Area::All, .visible = false}} << Channel::Pointer << QList<State>{State::Inactive};
    QTest::newRow("locked region") << QList<LayerSpec>{{.client = 1, .locked = true}} << Channel::Pointer << QList<State>{State::Inactive};
    QTest::newRow("locked all") << QList<LayerSpec>{{.client = 1, .area = Area::All, .locked = true}} << Channel::Pointer << QList<State>{State::Exclusive};

    QTest::newRow("keyboard active") << QList<LayerSpec>{{.client = 1, .area = Area::All}} << Channel::Keyboard << QList<State>{State::Exclusive};
    QTest::newRow("keyboard inactive target") << QList<LayerSpec>{{.client = 1, .area = Area::All, .active = false}} << Channel::Keyboard << QList<State>{State::Inactive};
}

void TestWindowOverlayRoute::testState()
{
    QFETCH(QList<LayerSpec>, stack);
    QFETCH(Channel, channel);
    QFETCH(QList<State>, expected);

    const QList<WindowOverlayLayer> layers = makeStack(stack, channel);
    QList<State> states;
    for (int i = 0; i < layers.size(); ++i) {
        states.append(WindowOverlayRules::stateFor(layers, i, channel));
    }
    QCOMPARE(states, expected);
}

QTEST_GUILESS_MAIN(TestWindowOverlayRoute)
#include "test_window_overlay_route.moc"
