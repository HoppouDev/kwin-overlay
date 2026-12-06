/*
    SPDX-FileCopyrightText: 2026 KDE contributors

    SPDX-License-Identifier: GPL-2.0-or-later
*/

#pragma once

#include <QList>
#include <QObject>
#include <QPointer>

#include <map>
#include <memory>
#include <vector>

namespace KWin
{

class LockedPointerV1Interface;
class SurfaceInterface;
class SurfaceItemWayland;
class Window;
class WindowOverlayManagerV1;
class WindowOverlayV1;

/**
 * Attaches xx_window_overlay_v1 surfaces to their target windows: owns the per-window stack and
 * the scene items, and keeps the overlays' input state in sync with the window.
 */
class WindowOverlayV1Integration : public QObject
{
    Q_OBJECT

public:
    explicit WindowOverlayV1Integration(QObject *parent = nullptr);
    ~WindowOverlayV1Integration() override;

private:
    struct Entry
    {
        WindowOverlayV1 *overlay = nullptr;
        std::unique_ptr<SurfaceItemWayland> item;
        QList<QMetaObject::Connection> connections;
    };

    struct Target
    {
        Window *window = nullptr;
        // Ordered from the bottom to the top.
        std::vector<std::unique_ptr<Entry>> entries;
        QPointer<SurfaceInterface> surface;
        QList<QMetaObject::Connection> connections;
        QList<QMetaObject::Connection> surfaceConnections;
        // Locks also turn on and off without a commit (activation, constraint changes).
        QPointer<LockedPointerV1Interface> trackedLock;
        QMetaObject::Connection lockConnection;
    };

    void handleOverlayCreated(WindowOverlayV1 *overlay);
    bool canTarget(Window *window, WindowOverlayV1 *overlay) const;
    Target *targetFor(Window *window) const;
    Target *ensureTarget(Window *window);
    void removeOverlay(Window *window, WindowOverlayV1 *overlay);
    void removeTarget(Window *window);
    void updateSurface(Target *target);
    void restack(Target *target);
    void updateGeometry(Target *target);
    void updateItems(Target *target);
    void updatePreferredState(Target *target);
    void updateState(Target *target);
    void updateAllStates();
    void trackLock(Target *target);

    WindowOverlayManagerV1 *m_manager;
    std::map<Window *, std::unique_ptr<Target>> m_targets;
};

} // namespace KWin
