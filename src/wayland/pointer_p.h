/*
    SPDX-FileCopyrightText: 2016 Martin Gräßlin <mgraesslin@kde.org>
    SPDX-FileCopyrightText: 2020 Adrien Faveraux <ad1rie3@hotmail.fr>
    SPDX-FileCopyrightText: 2021 Vlad Zahorodnii <vlad.zahorodnii@kde.org>

    SPDX-License-Identifier: LGPL-2.1-only OR LGPL-3.0-only OR LicenseRef-KDE-Accepted-LGPL
*/
#pragma once

#include "pointer.h"

#include <QHash>
#include <QList>
#include <QPointF>
#include <QPointer>

#include <map>

#include "qwayland-server-wayland.h"

namespace KWin
{

class ClientConnection;
class PointerPinchGestureV1Interface;
class PointerSwipeGestureV1Interface;
class PointerHoldGestureV1Interface;
class RelativePointerV1Interface;

class PointerInterfacePrivate : public QtWaylandServer::wl_pointer
{
    struct AxisAccumulator
    {
        struct Axis
        {
            bool shouldReset(int newDirection, std::chrono::milliseconds newTimestamp) const;

            void reset()
            {
                axis120 = 0;
                axis = 0;
            }

            qint32 axis120 = 0;
            qreal axis = 0;
            int direction = 0;
            std::chrono::milliseconds timestamp = std::chrono::milliseconds::zero();
        };

        Axis &axis(Qt::Orientation orientation)
        {
            const int index = orientation == Qt::Orientation::Horizontal ? 0 : 1;
            return m_axis[index];
        }

    private:
        Axis m_axis[2];
    };

public:
    static PointerInterfacePrivate *get(PointerInterface *pointer);

    PointerInterfacePrivate(PointerInterface *q, SeatInterface *seat);
    ~PointerInterfacePrivate() override;

    QList<Resource *> pointersForClient(ClientConnection *client) const;

    struct Receiver
    {
        QPointer<SurfaceInterface> surface;
        quint32 serial = 0;
        QMetaObject::Connection destroyConnection;
    };

    struct CachedCursor
    {
        std::unique_ptr<PointerSurfaceCursor> surfaceCursor;
        QByteArray shape;
        bool isShape = false;
        // The client asked for no cursor, as opposed to a cursor surface that was destroyed since.
        bool hidden = false;
        QMetaObject::Connection clientDestroyConnection;
    };

    SurfaceInterface *primarySurface() const;
    /**
     * The receiver that may set the cursor: the topmost one.
     */
    const Receiver *cursorOwner() const;
    /**
     * The receiver whose client may set its cursor with @p serial: any current receiver, with its
     * own enter serial. Only the owner's cursor is shown; the others are remembered for later.
     */
    const Receiver *cursorRequester(wl_client *client, quint32 serial) const;
    bool ownsCursor(ClientConnection *client) const;
    CachedCursor &cachedCursor(ClientConnection *client);
    void emitCursor(ClientConnection *client);
    /**
     * Shows the owner's remembered cursor if the owning client is no longer @p previousOwner.
     */
    void updateCursorOwner(ClientConnection *previousOwner);
    // With @p frame false the caller sends the frame, so a leave and an enter for the same
    // client end up in one frame.
    void removeReceiver(SurfaceInterface *surface, quint32 serial, bool frame = true);

    PointerInterface *q;
    SeatInterface *seat;
    // Ordered from the top to the bottom; the last one is the primary receiver.
    QList<Receiver> receivers;
    std::map<ClientConnection *, CachedCursor> cursors;
    std::unique_ptr<RelativePointerV1Interface> relativePointersV1;
    std::unique_ptr<PointerSwipeGestureV1Interface> swipeGesturesV1;
    std::unique_ptr<PointerPinchGestureV1Interface> pinchGesturesV1;
    std::unique_ptr<PointerHoldGestureV1Interface> holdGesturesV1;
    // The last pointer position in each receiver's local coordinates.
    QHash<SurfaceInterface *, QPointF> lastPositions;
    AxisAccumulator axisAccumulator;

    void sendLeave(SurfaceInterface *surface, quint32 serial);
    void sendEnter(SurfaceInterface *surface, const QPointF &position, quint32 serial);
    void sendFrame(ClientConnection *client);
    void sendFrame();

protected:
    void pointer_set_cursor(Resource *resource, uint32_t serial, ::wl_resource *surface_resource, int32_t hotspot_x, int32_t hotspot_y) override;
    void pointer_release(Resource *resource) override;
    void pointer_bind_resource(Resource *resource) override;
};

}
