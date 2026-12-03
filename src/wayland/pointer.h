/*
    SPDX-FileCopyrightText: 2014 Martin Gräßlin <mgraesslin@kde.org>
    SPDX-FileCopyrightText: 2020 Adrien Faveraux <ad1rie3@hotmail.fr>
    SPDX-FileCopyrightText: 2021 Vlad Zahorodnii <vlad.zahorodnii@kde.org>

    SPDX-License-Identifier: LGPL-2.1-only OR LGPL-3.0-only OR LicenseRef-KDE-Accepted-LGPL
*/
#pragma once

#include "core/inputdevice.h"

#include <QList>
#include <QObject>
#include <QPointF>
#include <memory>

struct wl_client;
struct wl_resource;

namespace KWin
{

class PointerSurfaceCursorPrivate;
class PointerSurfaceCursor;
class PointerInterfacePrivate;
class ClientConnection;
class SeatInterface;
class SurfaceInterface;

using PointerCursor = std::variant<PointerSurfaceCursor *, QByteArray>;

/**
 * The PointerInterface class represents one or more input devices such as mice, which control
 * the pointer location. It corresponds to the Wayland interface @c wl_pointer.
 */
class KWIN_EXPORT PointerInterface : public QObject
{
    Q_OBJECT

public:
    ~PointerInterface() override;

    /**
     * Returns the focused pointer surface. Note that the returned value may be different
     * from SurfaceInterface::focusedSurfacePointerSurface() because this function returns
     * the effective focused surface. With window overlays this is the primary (lowest) receiver.
     */
    SurfaceInterface *focusedSurface() const;
    quint32 focusedSerial() const;
    /**
     * Returns all surfaces that receive pointer events, ordered from the top to the bottom.
     */
    QList<SurfaceInterface *> receivers() const;
    /**
     * Returns the surface whose client may set the cursor, and the serial of its enter event.
     */
    SurfaceInterface *cursorSurface() const;
    quint32 cursorSerial() const;

    /**
     * Returns the seat to which this pointer belongs to.
     */
    SeatInterface *seat() const;

    /**
     * @returns The PointerInterface for the @p native resource.
     */
    static PointerInterface *get(wl_resource *native);

    /**
     * A receiving surface and the pointer position in its local coordinates.
     */
    using Receiver = std::pair<SurfaceInterface *, QPointF>;

    void sendEnter(SurfaceInterface *surface, const QPointF &position, quint32 serial);
    /**
     * Sets the receivers, ordered from the top to the bottom, sending leave and enter events
     * only for the surfaces that actually change. The first new receiver gets @p serial.
     */
    void setReceivers(const QList<Receiver> &receivers, quint32 serial);
    void sendLeave(quint32 serial);
    void sendButton(quint32 button, PointerButtonState state, quint32 serial);
    void sendButton(quint32 button, PointerButtonState state, ClientConnection *client);
    void sendAxis(Qt::Orientation orientation, qreal delta, qint32 deltaV120, PointerAxisSource source, bool inverted);
    void sendMotion(const QList<Receiver> &positions);
    void sendWarp(const QList<Receiver> &positions);
    void sendFrame();

    /**
     * Applies a cursor shape request from a client. Returns false if the client may not set the cursor.
     */
    bool setCursorShape(wl_client *client, quint32 serial, const QByteArray &shape);

Q_SIGNALS:
    /**
     * This signal is emitted whenever the cursor surface changes. As long as there is no
     * any focused surface, the cursor cannot be changed.
     */
    void cursorChanged(const KWin::PointerCursor &cursor);
    /**
     * This signal is emitted whenever the focused pointer surface changes.
     */
    void focusedSurfaceChanged();

private:
    explicit PointerInterface(SeatInterface *seat);
    std::unique_ptr<PointerInterfacePrivate> d;

    friend class SeatInterfacePrivate;
    friend class PointerInterfacePrivate;
};

/**
 * @brief Class encapsulating a Cursor image.
 */
class KWIN_EXPORT PointerSurfaceCursor
{
public:
    PointerSurfaceCursor();
    ~PointerSurfaceCursor();

    /**
     * The hotspot of the cursor image in surface-relative coordinates.
     */
    QPointF hotspot() const;
    /**
     * The SurfaceInterface for the image content of the Cursor.
     */
    SurfaceInterface *surface() const;

private:
    std::unique_ptr<PointerSurfaceCursorPrivate> d;
    friend class PointerInterfacePrivate;
};

} // namespace KWin
