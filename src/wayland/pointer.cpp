/*
    SPDX-FileCopyrightText: 2014 Martin Gräßlin <mgraesslin@kde.org>
    SPDX-FileCopyrightText: 2020 Adrien Faveraux <ad1rie3@hotmail.fr>
    SPDX-FileCopyrightText: 2021 Vlad Zahorodnii <vlad.zahorodnii@kde.org>

    SPDX-License-Identifier: LGPL-2.1-only OR LGPL-3.0-only OR LicenseRef-KDE-Accepted-LGPL
*/

#include "pointer.h"
#include "clientconnection.h"
#include "display.h"
#include "pointer_p.h"
#include "pointergestures_v1_p.h"
#include "relativepointer_v1_p.h"
#include "seat.h"
#include "surface.h"
#include "utils/common.h"
#include "utils/resource.h"

namespace KWin
{

class PointerSurfaceCursorPrivate
{
public:
    QPointF hotspot;
    QPointer<SurfaceInterface> surface;
};

PointerInterfacePrivate *PointerInterfacePrivate::get(PointerInterface *pointer)
{
    return pointer->d.get();
}

PointerInterfacePrivate::PointerInterfacePrivate(PointerInterface *q, SeatInterface *seat)
    : q(q)
    , seat(seat)
    , relativePointersV1(new RelativePointerV1Interface(q))
    , swipeGesturesV1(new PointerSwipeGestureV1Interface(q))
    , pinchGesturesV1(new PointerPinchGestureV1Interface(q))
    , holdGesturesV1(new PointerHoldGestureV1Interface(q))
{
}

PointerInterfacePrivate::~PointerInterfacePrivate()
{
}

QList<PointerInterfacePrivate::Resource *> PointerInterfacePrivate::pointersForClient(ClientConnection *client) const
{
    return resourceMap().values(client->client());
}

SurfaceInterface *PointerInterfacePrivate::primarySurface() const
{
    return receivers.isEmpty() ? nullptr : receivers.last().surface.data();
}

const PointerInterfacePrivate::Receiver *PointerInterfacePrivate::cursorOwner() const
{
    return receivers.isEmpty() ? nullptr : &receivers.first();
}

const PointerInterfacePrivate::Receiver *PointerInterfacePrivate::cursorRequester(wl_client *client, quint32 serial) const
{
    for (const Receiver &receiver : receivers) {
        if (receiver.surface && receiver.surface->client()->client() == client && receiver.serial == serial) {
            return &receiver;
        }
    }
    qCDebug(KWIN_CORE, "Denied cursor request from a client that isn't a pointer receiver");
    return nullptr;
}

bool PointerInterfacePrivate::ownsCursor(ClientConnection *client) const
{
    const Receiver *owner = cursorOwner();
    return owner && owner->surface && owner->surface->client() == client;
}

PointerInterfacePrivate::CachedCursor &PointerInterfacePrivate::cachedCursor(ClientConnection *client)
{
    auto it = cursors.find(client);
    if (it == cursors.end()) {
        it = cursors.emplace(client, CachedCursor()).first;
        it->second.clientDestroyConnection = QObject::connect(client, &ClientConnection::aboutToBeDestroyed, q, [this, client]() {
            cursors.erase(client);
        });
    }
    return it->second;
}

void PointerInterfacePrivate::emitCursor(ClientConnection *client)
{
    auto it = cursors.find(client);
    if (it == cursors.end()) {
        return;
    }
    if (it->second.isShape) {
        Q_EMIT q->cursorChanged(it->second.shape);
    } else if (it->second.surfaceCursor && (it->second.hidden || it->second.surfaceCursor->surface())) {
        // A cursor surface destroyed since is stale; the client sets a new one on its own.
        Q_EMIT q->cursorChanged(it->second.surfaceCursor.get());
    }
}

void PointerInterfacePrivate::updateCursorOwner(ClientConnection *previousOwner)
{
    const Receiver *owner = cursorOwner();
    if (owner && owner->surface && owner->surface->client() != previousOwner) {
        emitCursor(owner->surface->client());
    }
}

void PointerInterfacePrivate::pointer_set_cursor(Resource *resource, uint32_t serial, ::wl_resource *surface_resource, int32_t hotspot_x, int32_t hotspot_y)
{
    SurfaceInterface *surface = nullptr;

    const Receiver *requester = cursorRequester(resource->client(), serial);
    if (!requester) {
        return;
    }
    SurfaceInterface *requesterSurface = requester->surface;

    if (surface_resource) {
        surface = SurfaceInterface::get(surface_resource);
        if (!surface) {
            wl_resource_post_error(resource->handle, WL_DISPLAY_ERROR_INVALID_OBJECT, "invalid surface");
            return;
        }

        static SurfaceRole cursorRole(QByteArrayLiteral("cursor"));
        if (const SurfaceRole *role = surface->role()) {
            if (role != &cursorRole) {
                wl_resource_post_error(resource->handle, error_role, "the wl_surface already has a role assigned %s", role->name().constData());
                return;
            }
        } else {
            surface->setRole(&cursorRole);
        }
    }

    CachedCursor &cached = cachedCursor(requesterSurface->client());
    if (!cached.surfaceCursor) {
        cached.surfaceCursor = std::make_unique<PointerSurfaceCursor>();
    }
    cached.isShape = false;
    cached.hidden = !surface;
    cached.surfaceCursor->d->hotspot = QPointF(hotspot_x, hotspot_y) / (requesterSurface->serverScale() * requesterSurface->clientToCompositorScale());
    cached.surfaceCursor->d->surface = surface;

    if (ownsCursor(requesterSurface->client())) {
        Q_EMIT q->cursorChanged(cached.surfaceCursor.get());
    }
}

void PointerInterfacePrivate::pointer_release(Resource *resource)
{
    wl_resource_destroy(resource->handle);
}

void PointerInterfacePrivate::pointer_bind_resource(Resource *resource)
{
    for (const Receiver &receiver : std::as_const(receivers)) {
        if (!receiver.surface || receiver.surface->client()->client() != resource->client()) {
            continue;
        }
        const QPointF position = receiver.surface->toSurfaceLocal(lastPositions.value(receiver.surface));
        send_enter(resource->handle, receiver.serial, receiver.surface->resource(), wl_fixed_from_double(position.x()), wl_fixed_from_double(position.y()));
        if (resource->version() >= WL_POINTER_FRAME_SINCE_VERSION) {
            send_frame(resource->handle);
        }
    }
}

void PointerInterfacePrivate::sendLeave(SurfaceInterface *surface, quint32 serial)
{
    const QList<Resource *> pointerResources = pointersForClient(surface->client());
    for (Resource *resource : pointerResources) {
        send_leave(resource->handle, serial, surface->resource());
    }
}

void PointerInterfacePrivate::sendEnter(SurfaceInterface *surface, const QPointF &position, quint32 serial)
{
    const QPointF localPosition = surface->toSurfaceLocal(position);
    const QList<Resource *> pointerResources = pointersForClient(surface->client());
    for (Resource *resource : pointerResources) {
        send_enter(resource->handle, serial, surface->resource(), wl_fixed_from_double(localPosition.x()), wl_fixed_from_double(localPosition.y()));
    }
}

void PointerInterfacePrivate::sendFrame(ClientConnection *client)
{
    const QList<Resource *> pointerResources = pointersForClient(client);
    for (Resource *resource : pointerResources) {
        if (resource->version() >= WL_POINTER_FRAME_SINCE_VERSION) {
            send_frame(resource->handle);
        }
    }
}

void PointerInterfacePrivate::sendFrame()
{
    for (const Receiver &receiver : std::as_const(receivers)) {
        if (receiver.surface) {
            sendFrame(receiver.surface->client());
        }
    }
}

void PointerInterfacePrivate::removeReceiver(SurfaceInterface *surface, quint32 serial, bool frame)
{
    for (auto it = receivers.begin(); it != receivers.end(); ++it) {
        if (it->surface == surface) {
            QObject::disconnect(it->destroyConnection);
            sendLeave(surface, serial);
            if (frame) {
                sendFrame(surface->client());
            }
            receivers.erase(it);
            lastPositions.remove(surface);
            return;
        }
    }
}

bool PointerInterfacePrivate::AxisAccumulator::Axis::shouldReset(int newDirection, std::chrono::milliseconds newTimestamp) const
{
    if (newTimestamp.count() - timestamp.count() >= 1000) {
        return true;
    }

    // Reset the accumulator if the delta has opposite sign.
    return direction && ((direction < 0) != (newDirection < 0));
}

PointerInterface::PointerInterface(SeatInterface *seat)
    : d(new PointerInterfacePrivate(this, seat))
{
}

PointerInterface::~PointerInterface()
{
}

SurfaceInterface *PointerInterface::focusedSurface() const
{
    return d->primarySurface();
}

quint32 PointerInterface::focusedSerial() const
{
    return d->receivers.isEmpty() ? 0 : d->receivers.last().serial;
}

QList<SurfaceInterface *> PointerInterface::receivers() const
{
    QList<SurfaceInterface *> surfaces;
    for (const auto &receiver : std::as_const(d->receivers)) {
        if (receiver.surface) {
            surfaces.append(receiver.surface);
        }
    }
    return surfaces;
}

SurfaceInterface *PointerInterface::cursorSurface() const
{
    const PointerInterfacePrivate::Receiver *owner = d->cursorOwner();
    return owner ? owner->surface.data() : nullptr;
}

quint32 PointerInterface::cursorSerial() const
{
    const PointerInterfacePrivate::Receiver *owner = d->cursorOwner();
    return owner ? owner->serial : 0;
}

bool PointerInterface::setCursorShape(wl_client *client, quint32 serial, const QByteArray &shape)
{
    const PointerInterfacePrivate::Receiver *requester = d->cursorRequester(client, serial);
    if (!requester) {
        return false;
    }
    ClientConnection *requesterClient = requester->surface->client();
    PointerInterfacePrivate::CachedCursor &cached = d->cachedCursor(requesterClient);
    cached.isShape = true;
    cached.shape = shape;
    if (d->ownsCursor(requesterClient)) {
        Q_EMIT cursorChanged(shape);
    }
    return true;
}

void PointerInterface::sendEnter(SurfaceInterface *surface, const QPointF &position, quint32 serial)
{
    setReceivers({Receiver(surface, position)}, serial);
}

void PointerInterface::setReceivers(const QList<Receiver> &receivers, quint32 serial)
{
    SurfaceInterface *previousOwnerSurface = cursorSurface();
    ClientConnection *previousOwner = previousOwnerSurface ? previousOwnerSurface->client() : nullptr;

    bool changed = false;
    QList<ClientConnection *> framedClients;
    // Leave first, so a client that moves between its own surfaces gets leave before enter.
    for (int i = d->receivers.size() - 1; i >= 0; --i) {
        SurfaceInterface *surface = d->receivers[i].surface;
        const bool kept = surface && std::ranges::any_of(receivers, [surface](const Receiver &receiver) {
            return receiver.first == surface;
        });
        if (!kept) {
            if (surface) {
                if (!framedClients.contains(surface->client())) {
                    framedClients.append(surface->client());
                }
                d->removeReceiver(surface, serial, false);
            } else {
                d->receivers.removeAt(i);
            }
            changed = true;
        }
    }

    QList<PointerInterfacePrivate::Receiver> ordered;
    bool serialUsed = false;
    // Enter the primary receiver first, so it gets the given serial.
    for (auto it = receivers.crbegin(); it != receivers.crend(); ++it) {
        SurfaceInterface *surface = it->first;
        d->lastPositions[surface] = it->second;
        auto existing = std::ranges::find_if(d->receivers, [surface](const PointerInterfacePrivate::Receiver &receiver) {
            return receiver.surface == surface;
        });
        if (existing != d->receivers.end()) {
            ordered.prepend(*existing);
            continue;
        }

        PointerInterfacePrivate::Receiver receiver;
        receiver.surface = surface;
        receiver.serial = serialUsed ? d->seat->display()->nextSerial() : serial;
        serialUsed = true;
        receiver.destroyConnection = connect(surface, &SurfaceInterface::aboutToBeDestroyed, this, [this, surface]() {
            const PointerInterfacePrivate::Receiver *owner = d->cursorOwner();
            ClientConnection *previousOwner = owner && owner->surface ? owner->surface->client() : nullptr;
            d->removeReceiver(surface, d->seat->display()->nextSerial());
            Q_EMIT focusedSurfaceChanged();
            d->updateCursorOwner(previousOwner);
        });
        d->sendEnter(surface, it->second, receiver.serial);
        if (!framedClients.contains(surface->client())) {
            framedClients.append(surface->client());
        }
        ordered.prepend(receiver);
        changed = true;
    }
    d->receivers = ordered;
    for (ClientConnection *client : std::as_const(framedClients)) {
        d->sendFrame(client);
    }

    if (changed) {
        // focusedSurfaceChanged first: CursorImage only listens for cursorChanged while a surface has focus.
        Q_EMIT focusedSurfaceChanged();
        d->updateCursorOwner(previousOwner);
    }
}

void PointerInterface::sendLeave(quint32 serial)
{
    if (d->receivers.isEmpty()) {
        return;
    }

    const auto receivers = d->receivers;
    for (const auto &receiver : receivers) {
        if (receiver.surface) {
            d->removeReceiver(receiver.surface, serial);
        }
    }
    d->receivers.clear();

    Q_EMIT focusedSurfaceChanged();
}

static quint32 pointerButtonStateToWaylandState(PointerButtonState state)
{
    switch (state) {
    case PointerButtonState::Pressed:
        return WL_POINTER_BUTTON_STATE_PRESSED;
    case PointerButtonState::Released:
        return WL_POINTER_BUTTON_STATE_RELEASED;
    }

    Q_UNREACHABLE();
}

void PointerInterface::sendButton(quint32 button, PointerButtonState state, quint32 serial)
{
    const quint32 waylandState = pointerButtonStateToWaylandState(state);
    for (const auto &receiver : std::as_const(d->receivers)) {
        if (!receiver.surface) {
            continue;
        }
        const auto pointerResources = d->pointersForClient(receiver.surface->client());
        for (PointerInterfacePrivate::Resource *resource : pointerResources) {
            d->send_button(resource->handle, serial, d->seat->timestamp().count(), button, waylandState);
        }
    }
}

void PointerInterface::sendButton(quint32 button, PointerButtonState state, ClientConnection *client)
{
    const auto pointerResources = d->pointersForClient(client);
    const quint32 waylandState = pointerButtonStateToWaylandState(state);
    const quint32 serial = d->seat->display()->nextSerial();
    for (PointerInterfacePrivate::Resource *resource : pointerResources) {
        d->send_button(resource->handle, serial, d->seat->timestamp().count(), button, waylandState);
    }
}

static void updateAccumulators(Qt::Orientation orientation, qreal delta, qint32 deltaV120, PointerInterfacePrivate *d, qint32 &valueAxisLowRes, qint32 &valueDiscrete)
{
    const int newDirection = deltaV120 > 0 ? 1 : -1;
    auto &accum = d->axisAccumulator.axis(orientation);

    if (accum.shouldReset(newDirection, d->seat->timestamp())) {
        accum.reset();
    }

    accum.timestamp = d->seat->timestamp();
    accum.direction = newDirection;

    accum.axis += delta;
    accum.axis120 += deltaV120;

    // ±120 is a "wheel click"
    if (std::abs(accum.axis120) >= 60) {
        const int steps = accum.axis120 / 120;
        valueDiscrete += steps;
        if (steps == 0) {
            valueDiscrete += accum.direction;
        }

        accum.axis120 -= valueDiscrete * 120;
    }

    if (valueDiscrete) {
        // Accumulate the axis values to send to low-res clients
        valueAxisLowRes = accum.axis;
        accum.axis = 0;
    }
}

void PointerInterface::sendAxis(Qt::Orientation orientation, qreal delta, qint32 deltaV120, PointerAxisSource source, bool inverted)
{
    if (d->receivers.isEmpty()) {
        return;
    }

    qint32 valueAxisLowRes = 0;
    qint32 valueDiscrete = 0;

    if (deltaV120) {
        updateAccumulators(orientation, delta, deltaV120, d.get(),
                           valueAxisLowRes, valueDiscrete);
    } else {
        valueAxisLowRes = delta;
    }

    QList<PointerInterfacePrivate::Resource *> pointerResources;
    for (const auto &receiver : std::as_const(d->receivers)) {
        if (receiver.surface) {
            pointerResources.append(d->pointersForClient(receiver.surface->client()));
        }
    }
    for (PointerInterfacePrivate::Resource *resource : std::as_const(pointerResources)) {
        const quint32 version = resource->version();

        // Don't send anything if the client doesn't support high-res scrolling and
        // we haven't accumulated a wheel click's worth of events.
        if (version < WL_POINTER_AXIS_VALUE120_SINCE_VERSION && deltaV120 && !valueDiscrete) {
            continue;
        }

        if (source != PointerAxisSource::Unknown && version >= WL_POINTER_AXIS_SOURCE_SINCE_VERSION) {
            PointerInterfacePrivate::axis_source wlSource;
            switch (source) {
            case PointerAxisSource::Wheel:
                wlSource = PointerInterfacePrivate::axis_source_wheel;
                break;
            case PointerAxisSource::Finger:
                wlSource = PointerInterfacePrivate::axis_source_finger;
                break;
            case PointerAxisSource::Continuous:
                wlSource = PointerInterfacePrivate::axis_source_continuous;
                break;
            case PointerAxisSource::WheelTilt:
                wlSource = PointerInterfacePrivate::axis_source_wheel_tilt;
                break;
            default:
                Q_UNREACHABLE();
                break;
            }
            d->send_axis_source(resource->handle, wlSource);
        }

        const auto wlOrientation =
            (orientation == Qt::Vertical) ? PointerInterfacePrivate::axis_vertical_scroll : PointerInterfacePrivate::axis_horizontal_scroll;

        if (delta) {
            if (version >= WL_POINTER_AXIS_RELATIVE_DIRECTION_SINCE_VERSION) {
                auto wlRelativeDirection = inverted ? PointerInterfacePrivate::axis_relative_direction_inverted : PointerInterfacePrivate::axis_relative_direction_identical;

                d->send_axis_relative_direction(resource->handle, wlOrientation, wlRelativeDirection);
            }
            if (deltaV120) {
                if (version >= WL_POINTER_AXIS_VALUE120_SINCE_VERSION) {
                    // Send high resolution scroll events if client supports them
                    d->send_axis_value120(resource->handle, wlOrientation, deltaV120);
                    d->send_axis(resource->handle, d->seat->timestamp().count(), wlOrientation,
                                 wl_fixed_from_double(delta));
                } else {
                    if (version >= WL_POINTER_AXIS_DISCRETE_SINCE_VERSION && valueDiscrete) {
                        // Send discrete scroll events if client supports them.
                        d->send_axis_discrete(resource->handle, wlOrientation,
                                              valueDiscrete);
                    }
                    // Send accumulated axis values
                    d->send_axis(resource->handle, d->seat->timestamp().count(), wlOrientation,
                                 wl_fixed_from_double(valueAxisLowRes));
                }
            } else {
                // Finger or continuous scroll
                d->send_axis(resource->handle, d->seat->timestamp().count(), wlOrientation,
                             wl_fixed_from_double(delta));
            }
        } else if (version >= WL_POINTER_AXIS_STOP_SINCE_VERSION) {
            d->send_axis_stop(resource->handle, d->seat->timestamp().count(), wlOrientation);
        }
    }
}

void PointerInterface::sendMotion(const QList<Receiver> &positions)
{
    for (const auto &[surface, position] : positions) {
        d->lastPositions[surface] = position;
        const QPointF localPos = surface->toSurfaceLocal(position);
        const auto pointerResources = d->pointersForClient(surface->client());
        for (PointerInterfacePrivate::Resource *resource : pointerResources) {
            d->send_motion(resource->handle, d->seat->timestamp().count(), wl_fixed_from_double(localPos.x()), wl_fixed_from_double(localPos.y()));
        }
    }
}

void PointerInterface::sendWarp(const QList<Receiver> &positions)
{
    for (const auto &[surface, position] : positions) {
        d->lastPositions[surface] = position;
        const QPointF localPos = surface->toSurfaceLocal(position);
        const auto pointerResources = d->pointersForClient(surface->client());
        for (PointerInterfacePrivate::Resource *resource : pointerResources) {
            if (resource->version() >= WL_POINTER_WARP_SINCE_VERSION) {
                d->send_warp(resource->handle, wl_fixed_from_double(localPos.x()), wl_fixed_from_double(localPos.y()));
            } else {
                // Warps don't generate relative motion, and synthesizing relative motion from a warp can confuse games,
                // so send a relative motion event with a zero delta to signal the warp instead.
                const std::chrono::milliseconds timestampMs = d->seat->timestamp();
                d->send_motion(resource->handle, timestampMs.count(), wl_fixed_from_double(localPos.x()), wl_fixed_from_double(localPos.y()));
            }
        }
        if (std::ranges::any_of(pointerResources, [](PointerInterfacePrivate::Resource *resource) {
            return resource->version() < WL_POINTER_WARP_SINCE_VERSION;
        })) {
            if (auto relativePointer = RelativePointerV1Interface::get(this)) {
                const std::chrono::microseconds timestampUs = std::chrono::duration_cast<std::chrono::microseconds>(d->seat->timestamp());
                relativePointer->sendRelativeMotion(surface, QPointF(0, 0), QPointF(0, 0), timestampUs);
            }
        }
        // TODO: Make PointerInputRedirection send a frame event instead.
        d->sendFrame(surface->client());
    }
}

void PointerInterface::sendFrame()
{
    d->sendFrame();
}

SeatInterface *PointerInterface::seat() const
{
    return d->seat;
}

PointerInterface *PointerInterface::get(wl_resource *native)
{
    if (PointerInterfacePrivate *pointerPrivate = resource_cast<PointerInterfacePrivate *>(native)) {
        return pointerPrivate->q;
    }
    return nullptr;
}

PointerSurfaceCursor::PointerSurfaceCursor()
    : d(new PointerSurfaceCursorPrivate())
{
}

PointerSurfaceCursor::~PointerSurfaceCursor()
{
}

QPointF PointerSurfaceCursor::hotspot() const
{
    return d->hotspot;
}

SurfaceInterface *PointerSurfaceCursor::surface() const
{
    return d->surface;
}

} // namespace KWin

#include "moc_pointer.cpp"
