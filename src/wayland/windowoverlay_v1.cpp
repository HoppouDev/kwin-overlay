/*
    SPDX-FileCopyrightText: 2026 KDE contributors

    SPDX-License-Identifier: LGPL-2.1-only OR LGPL-3.0-only OR LicenseRef-KDE-Accepted-LGPL
*/
#include "windowoverlay_v1.h"
#include "display.h"
#include "subcompositor.h"
#include "surface.h"
#include "surface_p.h"

#include "wayland/qwayland-server-xx-window-overlay-v1.h"

#include <algorithm>

namespace KWin
{

static constexpr uint32_t s_version = 1;

static size_t channelIndex(WindowOverlayChannel channel)
{
    return size_t(channel);
}

static bool isEligible(const WindowOverlayLayer &layer, WindowOverlayChannel channel)
{
    if (!layer.visible) {
        return false;
    }
    if (channel == WindowOverlayChannel::Keyboard && !layer.targetActive) {
        return false;
    }
    return layer.input[channelIndex(channel)].area != WindowOverlayArea::None;
}

static bool regionIgnored(const WindowOverlayLayer &layer, WindowOverlayChannel channel)
{
    // A HUD under a locked cursor must not steal the game's relative motion.
    return channel == WindowOverlayChannel::Pointer && layer.targetLocked;
}

static bool matches(const WindowOverlayLayer &layer, WindowOverlayChannel channel, const QPointF &position, bool targetHit)
{
    if (!isEligible(layer, channel)) {
        return false;
    }
    const bool inRegion = layer.containsInput && layer.containsInput(layer.inputContext, position);
    switch (layer.input[channelIndex(channel)].area) {
    case WindowOverlayArea::None:
        return false;
    case WindowOverlayArea::Region:
        return !regionIgnored(layer, channel) && inRegion;
    case WindowOverlayArea::All:
        return channel == WindowOverlayChannel::Keyboard || targetHit || inRegion;
    }
    return false;
}

QVarLengthArray<int, 8> WindowOverlayRules::route(std::span<const WindowOverlayLayer> stack, WindowOverlayChannel channel, const QPointF &position, bool targetHit)
{
    QVarLengthArray<int, 8> receivers;
    for (int i = int(stack.size()) - 1; i >= 0; --i) {
        const WindowOverlayLayer &layer = stack[i];
        if (!matches(layer, channel, position, targetHit)) {
            continue;
        }
        // wl_pointer and wl_keyboard focus one surface per client, so a client only gets its
        // topmost overlay; the lower ones still block.
        const bool clientReceives = std::ranges::any_of(receivers, [&stack, &layer](int receiver) {
            return stack[receiver].client == layer.client;
        });
        if (!clientReceives) {
            receivers.append(i);
        }
        if (layer.input[channelIndex(channel)].propagation == WindowOverlayPropagation::Block) {
            return receivers;
        }
    }
    if (channel == WindowOverlayChannel::Keyboard || targetHit || receivers.isEmpty()) {
        receivers.append(-1);
    }
    return receivers;
}

WindowOverlayInputState WindowOverlayRules::stateFor(std::span<const WindowOverlayLayer> stack, int index, WindowOverlayChannel channel)
{
    const WindowOverlayLayer &layer = stack[index];
    if (!isEligible(layer, channel)) {
        return WindowOverlayInputState::Inactive;
    }
    const WindowOverlayInputSettings settings = layer.input[channelIndex(channel)];
    if (settings.area == WindowOverlayArea::Region && regionIgnored(layer, channel)) {
        return WindowOverlayInputState::Inactive;
    }

    bool shared = settings.propagation == WindowOverlayPropagation::Pass;
    for (int i = index + 1; i < int(stack.size()); ++i) {
        const WindowOverlayLayer &higher = stack[i];
        if (!isEligible(higher, channel)) {
            continue;
        }
        const WindowOverlayInputSettings higherSettings = higher.input[channelIndex(channel)];
        if (higherSettings.area == WindowOverlayArea::Region && regionIgnored(higher, channel)) {
            continue;
        }
        if (higherSettings.area == WindowOverlayArea::All) {
            if (higherSettings.propagation == WindowOverlayPropagation::Block) {
                return WindowOverlayInputState::Inactive;
            }
            if (higher.client == layer.client && settings.area == WindowOverlayArea::All) {
                // Fully shadowed by the same client's higher overlay.
                return WindowOverlayInputState::Inactive;
            }
        }
        if (higherSettings.propagation == WindowOverlayPropagation::Pass) {
            // shortcut: overlap is tested on bounding rects, use the input regions if this reports shared too often.
            const bool overlaps = channel == WindowOverlayChannel::Keyboard
                || settings.area == WindowOverlayArea::All
                || higherSettings.area == WindowOverlayArea::All
                || higher.inputBounds.intersects(layer.inputBounds);
            if (overlaps) {
                shared = true;
            }
        }
    }
    return shared ? WindowOverlayInputState::Shared : WindowOverlayInputState::Exclusive;
}

class WindowOverlayV1Private : public QtWaylandServer::xx_window_overlay_v1
{
public:
    WindowOverlayV1Private(WindowOverlayV1 *q, SurfaceInterface *surface, wl_client *client, uint32_t id, uint32_t version);

    void apply();

    struct State
    {
        QPoint position;
        int layer = 0;
        std::array<WindowOverlayInputSettings, 3> input{
            WindowOverlayInputSettings{WindowOverlayArea::Region, WindowOverlayPropagation::Block},
            WindowOverlayInputSettings{WindowOverlayArea::None, WindowOverlayPropagation::Block},
            WindowOverlayInputSettings{WindowOverlayArea::Region, WindowOverlayPropagation::Block},
        };
        WindowOverlayV1::CaptureMode captureMode = WindowOverlayV1::CaptureMode::Visible;
        WindowOverlayV1::EffectMode effectMode = WindowOverlayV1::EffectMode::Follow;
    };

    WindowOverlayV1 *q;
    QPointer<SurfaceInterface> surface;
    QUuid windowUuid;
    quint64 creationSerial = 0;
    State pending;
    State current;

    QPointer<SurfaceInterface> target;
    QPointF clientAreaOffset;
    bool visible = false;
    bool targetActive = false;
    bool targetLocked = false;
    bool closed = false;
    std::array<std::optional<WindowOverlayInputState>, 3> sentStates;

protected:
    void xx_window_overlay_v1_destroy_resource(Resource *resource) override;
    void xx_window_overlay_v1_destroy(Resource *resource) override;
    void xx_window_overlay_v1_set_position(Resource *resource, int32_t x, int32_t y) override;
    void xx_window_overlay_v1_set_layer(Resource *resource, int32_t layer) override;
    void xx_window_overlay_v1_set_input(Resource *resource, uint32_t channel, uint32_t area, uint32_t propagation) override;
    void xx_window_overlay_v1_set_capture(Resource *resource, uint32_t mode) override;
    void xx_window_overlay_v1_set_effect_mode(Resource *resource, uint32_t mode) override;
};

WindowOverlayV1Private::WindowOverlayV1Private(WindowOverlayV1 *q, SurfaceInterface *surface, wl_client *client, uint32_t id, uint32_t version)
    : QtWaylandServer::xx_window_overlay_v1(client, id, version)
    , q(q)
    , surface(surface)
{
}

void WindowOverlayV1Private::apply()
{
    const State previous = current;
    current = pending;

    if (previous.position != current.position) {
        Q_EMIT q->positionChanged();
    }
    if (previous.layer != current.layer) {
        Q_EMIT q->layerChanged();
    }
    if (previous.input != current.input) {
        Q_EMIT q->inputChanged();
    }
    if (previous.captureMode != current.captureMode) {
        Q_EMIT q->captureModeChanged();
    }
    if (previous.effectMode != current.effectMode) {
        Q_EMIT q->effectModeChanged();
    }
}

void WindowOverlayV1Private::xx_window_overlay_v1_destroy_resource(Resource *resource)
{
    delete q;
}

void WindowOverlayV1Private::xx_window_overlay_v1_destroy(Resource *resource)
{
    wl_resource_destroy(resource->handle);
}

void WindowOverlayV1Private::xx_window_overlay_v1_set_position(Resource *resource, int32_t x, int32_t y)
{
    pending.position = QPoint(x, y);
}

void WindowOverlayV1Private::xx_window_overlay_v1_set_layer(Resource *resource, int32_t layer)
{
    pending.layer = layer;
}

void WindowOverlayV1Private::xx_window_overlay_v1_set_input(Resource *resource, uint32_t channel, uint32_t area, uint32_t propagation)
{
    if (channel > channel_touch || area > area_all || propagation > propagation_pass) {
        wl_resource_post_error(resource->handle, error_invalid_input, "unknown channel, area or propagation");
        return;
    }
    if (channel == channel_keyboard && area == area_region) {
        wl_resource_post_error(resource->handle, error_invalid_input, "the keyboard channel has no region area");
        return;
    }
    pending.input[channel] = WindowOverlayInputSettings{
        .area = WindowOverlayArea(area),
        .propagation = WindowOverlayPropagation(propagation),
    };
}

void WindowOverlayV1Private::xx_window_overlay_v1_set_capture(Resource *resource, uint32_t mode)
{
    if (mode > capture_hidden) {
        wl_resource_post_error(resource->handle, error_invalid_value, "unknown capture mode");
        return;
    }
    pending.captureMode = WindowOverlayV1::CaptureMode(mode);
}

void WindowOverlayV1Private::xx_window_overlay_v1_set_effect_mode(Resource *resource, uint32_t mode)
{
    if (mode > effect_mode_rigid) {
        wl_resource_post_error(resource->handle, error_invalid_value, "unknown effect mode");
        return;
    }
    pending.effectMode = WindowOverlayV1::EffectMode(mode);
}

WindowOverlayV1::WindowOverlayV1(SurfaceInterface *surface, const QUuid &windowUuid, quint64 creationSerial, wl_client *client, uint32_t id, uint32_t version)
    : d(std::make_unique<WindowOverlayV1Private>(this, surface, client, id, version))
{
    d->windowUuid = windowUuid;
    d->creationSerial = creationSerial;
    SurfaceInterfacePrivate::get(surface)->windowOverlay = this;
    connect(surface, &SurfaceInterface::committed, this, [this]() {
        d->apply();
    });
}

WindowOverlayV1::~WindowOverlayV1()
{
    Q_EMIT aboutToBeDestroyed();
    if (d->surface) {
        SurfaceInterfacePrivate::get(d->surface)->windowOverlay = nullptr;
    }
}

WindowOverlayV1 *WindowOverlayV1::get(SurfaceInterface *surface)
{
    return surface ? SurfaceInterfacePrivate::get(surface)->windowOverlay : nullptr;
}

WindowOverlayV1 *WindowOverlayV1::containing(SurfaceInterface *surface)
{
    while (surface && surface->subSurface()) {
        surface = surface->subSurface()->parentSurface();
    }
    return get(surface);
}

SurfaceInterface *WindowOverlayV1::surface() const
{
    return d->surface;
}

QUuid WindowOverlayV1::windowUuid() const
{
    return d->windowUuid;
}

quint64 WindowOverlayV1::creationSerial() const
{
    return d->creationSerial;
}

QPoint WindowOverlayV1::position() const
{
    return d->current.position;
}

int WindowOverlayV1::layer() const
{
    return d->current.layer;
}

WindowOverlayInputSettings WindowOverlayV1::input(WindowOverlayChannel channel) const
{
    return d->current.input[channelIndex(channel)];
}

WindowOverlayV1::CaptureMode WindowOverlayV1::captureMode() const
{
    return d->current.captureMode;
}

WindowOverlayV1::EffectMode WindowOverlayV1::effectMode() const
{
    return d->current.effectMode;
}

void WindowOverlayV1::setTarget(SurfaceInterface *target, const QPointF &clientAreaOffset)
{
    d->target = target;
    d->clientAreaOffset = clientAreaOffset;
}

SurfaceInterface *WindowOverlayV1::target() const
{
    return d->target;
}

QPointF WindowOverlayV1::offset() const
{
    return d->clientAreaOffset + d->current.position;
}

void WindowOverlayV1::setVisible(bool visible)
{
    d->visible = visible;
}

bool WindowOverlayV1::isVisible() const
{
    return d->visible;
}

void WindowOverlayV1::setTargetActive(bool active)
{
    d->targetActive = active;
}

bool WindowOverlayV1::isTargetActive() const
{
    return d->targetActive;
}

void WindowOverlayV1::setTargetLocked(bool locked)
{
    d->targetLocked = locked;
}

bool WindowOverlayV1::isTargetLocked() const
{
    return d->targetLocked;
}

WindowOverlayLayer WindowOverlayV1::layerState() const
{
    WindowOverlayLayer layer;
    layer.client = d->resource()->client();
    layer.input = d->current.input;
    layer.visible = d->visible && d->surface && d->surface->isMapped() && !d->closed;
    layer.targetActive = d->targetActive;
    layer.targetLocked = d->targetLocked;
    if (d->surface) {
        layer.containsInput = [](const void *context, const QPointF &position) {
            const auto overlay = static_cast<const WindowOverlayV1 *>(context);
            return overlay->surface() && overlay->surface()->inputSurfaceAt(position - overlay->offset());
        };
        layer.inputContext = this;
        layer.inputBounds = d->surface->boundingRect().translated(offset());
    }
    return layer;
}

void WindowOverlayV1::sendConfigure(const QSize &size)
{
    if (!d->closed) {
        d->send_configure(size.width(), size.height());
    }
}

void WindowOverlayV1::sendClosed()
{
    if (!d->closed) {
        d->closed = true;
        d->send_closed();
    }
}

bool WindowOverlayV1::isClosed() const
{
    return d->closed;
}

void WindowOverlayV1::sendInputState(WindowOverlayChannel channel, WindowOverlayInputState state)
{
    if (d->closed || d->sentStates[channelIndex(channel)] == state) {
        return;
    }
    d->sentStates[channelIndex(channel)] = state;
    d->send_input_state(uint32_t(channel), uint32_t(state));
}

using LayerStack = QVarLengthArray<WindowOverlayLayer, 8>;

static LayerStack layersOf(const QList<WindowOverlayV1 *> &stack)
{
    LayerStack layers;
    for (WindowOverlayV1 *overlay : stack) {
        layers.append(overlay->layerState());
    }
    return layers;
}

QList<WindowOverlayV1 *> WindowOverlayV1::route(const QList<WindowOverlayV1 *> &stack, WindowOverlayChannel channel, const QPointF &position, bool targetHit)
{
    QList<WindowOverlayV1 *> receivers;
    const LayerStack layers = layersOf(stack);
    for (int index : WindowOverlayRules::route(layers, channel, position, targetHit)) {
        receivers.append(index < 0 ? nullptr : stack[index]);
    }
    return receivers;
}

WindowOverlayInputState WindowOverlayV1::stateFor(const QList<WindowOverlayV1 *> &stack, WindowOverlayV1 *overlay, WindowOverlayChannel channel)
{
    const int index = stack.indexOf(overlay);
    if (index < 0) {
        return WindowOverlayInputState::Inactive;
    }
    const LayerStack layers = layersOf(stack);
    return WindowOverlayRules::stateFor(layers, index, channel);
}

bool WindowOverlayV1::takesAllPointerInput(const QList<WindowOverlayV1 *> &stack)
{
    const WindowOverlayInputSettings takesAll{WindowOverlayArea::All, WindowOverlayPropagation::Block};
    return std::ranges::any_of(stack, [&takesAll](WindowOverlayV1 *overlay) {
        return overlay->layerState().visible && overlay->input(WindowOverlayChannel::Pointer) == takesAll;
    });
}

class WindowOverlayManagerV1Private : public QtWaylandServer::xx_window_overlay_manager_v1
{
public:
    WindowOverlayManagerV1Private(WindowOverlayManagerV1 *q, Display *display);

    WindowOverlayManagerV1 *q;
    quint64 nextSerial = 0;

protected:
    void xx_window_overlay_manager_v1_destroy(Resource *resource) override;
    void xx_window_overlay_manager_v1_get_overlay(Resource *resource, uint32_t id, ::wl_resource *surface, const QString &window_uuid) override;
};

WindowOverlayManagerV1Private::WindowOverlayManagerV1Private(WindowOverlayManagerV1 *q, Display *display)
    : QtWaylandServer::xx_window_overlay_manager_v1(*display, s_version)
    , q(q)
{
}

void WindowOverlayManagerV1Private::xx_window_overlay_manager_v1_destroy(Resource *resource)
{
    wl_resource_destroy(resource->handle);
}

void WindowOverlayManagerV1Private::xx_window_overlay_manager_v1_get_overlay(Resource *resource, uint32_t id, ::wl_resource *surfaceResource, const QString &windowUuid)
{
    static SurfaceRole s_role(QByteArrayLiteral("xx_window_overlay_v1"));

    SurfaceInterface *surface = SurfaceInterface::get(surfaceResource);
    if (const SurfaceRole *role = surface->role()) {
        if (role != &s_role) {
            wl_resource_post_error(resource->handle, error_role, "the wl_surface already has a role assigned %s", role->name().constData());
            return;
        }
    } else {
        surface->setRole(&s_role);
    }
    if (WindowOverlayV1::get(surface)) {
        wl_resource_post_error(resource->handle, error_already_constructed, "the wl_surface already has an overlay object");
        return;
    }

    auto overlay = new WindowOverlayV1(surface, QUuid::fromString(windowUuid), nextSerial++, resource->client(), id, resource->version());
    Q_EMIT q->overlayCreated(overlay);
}

WindowOverlayManagerV1::WindowOverlayManagerV1(Display *display, QObject *parent)
    : QObject(parent)
    , d(std::make_unique<WindowOverlayManagerV1Private>(this, display))
{
}

WindowOverlayManagerV1::~WindowOverlayManagerV1() = default;

} // namespace KWin

#include "moc_windowoverlay_v1.cpp"
