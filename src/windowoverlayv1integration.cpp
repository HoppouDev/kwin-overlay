/*
    SPDX-FileCopyrightText: 2026 KDE contributors

    SPDX-License-Identifier: GPL-2.0-or-later
*/

#include "windowoverlayv1integration.h"
#include "input.h"
#include "pointer_input.h"
#include "scene/surfaceitem_wayland.h"
#include "scene/windowitem.h"
#include "wayland/clientconnection.h"
#include "wayland/display.h"
#include "wayland/pointerconstraints_v1.h"
#include "wayland/seat.h"
#include "wayland/surface.h"
#include "wayland/surface_p.h"
#include "wayland/windowoverlay_v1.h"
#include "wayland_server.h"
#include "window.h"
#include "workspace.h"

#include <algorithm>

namespace KWin
{

static constexpr std::array s_channels = {
    WindowOverlayChannel::Pointer,
    WindowOverlayChannel::Keyboard,
    WindowOverlayChannel::Touch,
};

WindowOverlayV1Integration::WindowOverlayV1Integration(QObject *parent)
    : QObject(parent)
    , m_manager(new WindowOverlayManagerV1(waylandServer()->display(), this))
{
    connect(m_manager, &WindowOverlayManagerV1::overlayCreated, this, &WindowOverlayV1Integration::handleOverlayCreated);
    connect(workspace(), &Workspace::windowActivated, this, &WindowOverlayV1Integration::updateAllStates);
    connect(workspace(), &Workspace::currentDesktopChanged, this, &WindowOverlayV1Integration::updateAllStates);
    connect(workspace(), &Workspace::currentActivityChanged, this, &WindowOverlayV1Integration::updateAllStates);
    connect(waylandServer(), &WaylandServer::lockStateChanged, this, &WindowOverlayV1Integration::updateAllStates);
}

WindowOverlayV1Integration::~WindowOverlayV1Integration()
{
    while (!m_targets.empty()) {
        removeTarget(m_targets.begin()->first);
    }
}

bool WindowOverlayV1Integration::canTarget(Window *window, WindowOverlayV1 *overlay) const
{
    if (!window || window->isDeleted() || !window->isClient()) {
        return false;
    }
    if (window->isLockScreen() || window->isLockScreenOverlay() || window->isInputMethod() || window->isPopupWindow()) {
        return false;
    }
    // A client uses subsurfaces on its own windows. This also keeps every receiver of an event a
    // different client, which wl_pointer and wl_keyboard require.
    const ClientConnection *owner = window->surface() ? window->surface()->client() : waylandServer()->xWaylandConnection();
    return owner != overlay->surface()->client();
}

void WindowOverlayV1Integration::handleOverlayCreated(WindowOverlayV1 *overlay)
{
    Window *window = overlay->windowUuid().isNull() ? nullptr : workspace()->findWindow(overlay->windowUuid());
    if (!canTarget(window, overlay)) {
        overlay->sendClosed();
        return;
    }

    Target *target = ensureTarget(window);
    auto entry = std::make_unique<Entry>();
    entry->overlay = overlay;

    auto item = std::make_unique<SurfaceItemWayland>(overlay->surface(), window->windowItem());
    item->setScanoutPreferred(true);
    // Under adaptive sync the window alone sets the refresh rate; the overlay goes out with its frames.
    item->setFollowsParentFrames(true);
    window->windowItem()->addSurfaceItemDamageConnects(item.get());
    entry->item = std::move(item);

    const auto remove = [this, window, overlay]() {
        removeOverlay(window, overlay);
    };
    const auto restackTarget = [this, window]() {
        if (Target *target = targetFor(window)) {
            restack(target);
            updateState(target);
        }
    };
    const auto updateTargetState = [this, window]() {
        updateState(targetFor(window));
    };
    const auto updateTargetItems = [this, window]() {
        updateItems(targetFor(window));
    };
    entry->connections = {
        connect(overlay, &WindowOverlayV1::aboutToBeDestroyed, this, remove),
        connect(overlay->surface(), &SurfaceInterface::aboutToBeDestroyed, this, remove),
        connect(overlay, &WindowOverlayV1::positionChanged, this, [this, window]() {
        Target *target = targetFor(window);
        updateGeometry(target);
        updateState(target);
    }),
        connect(overlay, &WindowOverlayV1::layerChanged, this, restackTarget),
        connect(overlay, &WindowOverlayV1::inputChanged, this, updateTargetState),
        connect(overlay->surface(), &SurfaceInterface::mapped, this, updateTargetState),
        connect(overlay->surface(), &SurfaceInterface::unmapped, this, updateTargetState),
        // An input region change re-routes without pointer motion.
        connect(overlay->surface(), &SurfaceInterface::inputChanged, this, updateTargetState),
        connect(overlay, &WindowOverlayV1::captureModeChanged, this, updateTargetItems),
        connect(overlay, &WindowOverlayV1::effectModeChanged, this, updateTargetItems),
    };

    target->entries.push_back(std::move(entry));

    overlay->sendConfigure(window->clientGeometry().size().toSize());
    restack(target);
    updateGeometry(target);
    updateItems(target);
    updatePreferredState(target);
    updateState(target);
}

WindowOverlayV1Integration::Target *WindowOverlayV1Integration::targetFor(Window *window) const
{
    if (auto it = m_targets.find(window); it != m_targets.end()) {
        return it->second.get();
    }
    return nullptr;
}

WindowOverlayV1Integration::Target *WindowOverlayV1Integration::ensureTarget(Window *window)
{
    if (Target *target = targetFor(window)) {
        return target;
    }

    auto target = std::make_unique<Target>();
    target->window = window;

    const auto geometryChanged = [this, window]() {
        Target *target = targetFor(window);
        updateGeometry(target);
        updatePreferredState(target);
        updateState(target);
    };
    const auto stateChanged = [this, window]() {
        updateState(targetFor(window));
    };
    target->connections = {
        connect(window, &Window::closed, this, [this, window]() {
        removeTarget(window);
    }),
        connect(window, &Window::frameGeometryChanged, this, geometryChanged),
        connect(window, &Window::bufferGeometryChanged, this, geometryChanged),
        connect(window, &Window::clientGeometryChanged, this, [this, window, geometryChanged](const RectF &oldGeometry) {
        Target *target = targetFor(window);
        if (!target) {
            return;
        }
        // configure carries the client area size: a move doesn't change it.
        if (window->clientGeometry().size() != oldGeometry.size()) {
            for (const auto &entry : target->entries) {
                entry->overlay->sendConfigure(window->clientGeometry().size().toSize());
            }
        }
        geometryChanged();
    }),
        connect(window, &Window::nextTargetScaleChanged, this, [this, window]() {
        updatePreferredState(targetFor(window));
    }),
        connect(window, &Window::outputChanged, this, [this, window]() {
        updatePreferredState(targetFor(window));
    }),
        connect(window, &Window::minimizedChanged, this, [this, window]() {
        Target *target = targetFor(window);
        updateItems(target);
        updateState(target);
    }),
        connect(window, &Window::hiddenChanged, this, stateChanged),
        connect(window, &Window::desktopsChanged, this, stateChanged),
        connect(window, &Window::activitiesChanged, this, stateChanged),
        connect(window, &Window::activeChanged, this, stateChanged),
        connect(window, &Window::surfaceChanged, this, [this, window]() {
        if (Target *target = targetFor(window)) {
            updateSurface(target);
            updateState(target);
        }
    }),
    };

    Target *result = target.get();
    m_targets[window] = std::move(target);
    updateSurface(result);
    return result;
}

void WindowOverlayV1Integration::updateSurface(Target *target)
{
    if (target->surface == target->window->surface()) {
        return;
    }
    for (const auto &connection : std::as_const(target->surfaceConnections)) {
        disconnect(connection);
    }
    target->surfaceConnections.clear();
    if (target->surface) {
        SurfaceInterfacePrivate::get(target->surface)->setOverlays({});
    }

    target->surface = target->window->surface();
    if (target->surface) {
        Window *window = target->window;
        // Commits can install or remove a pointer lock.
        target->surfaceConnections.append(connect(target->surface, &SurfaceInterface::committed, this, [this, window]() {
            if (Target *target = targetFor(window)) {
                trackLock(target);
            }
        }));
    }
    trackLock(target);
    updateGeometry(target);
}

void WindowOverlayV1Integration::trackLock(Target *target)
{
    LockedPointerV1Interface *lock = target->surface ? target->surface->lockedPointer() : nullptr;
    if (lock != target->trackedLock) {
        disconnect(target->lockConnection);
        target->trackedLock = lock;
        if (lock) {
            Window *window = target->window;
            target->lockConnection = connect(lock, &LockedPointerV1Interface::lockedChanged, this, [this, window]() {
                if (Target *target = targetFor(window)) {
                    trackLock(target);
                }
            });
        }
    }
    const bool locked = lock && lock->isLocked();
    if (std::ranges::any_of(target->entries, [locked](const auto &entry) {
        return entry->overlay->isTargetLocked() != locked;
    })) {
        updateState(target);
    }
}

void WindowOverlayV1Integration::removeOverlay(Window *window, WindowOverlayV1 *overlay)
{
    auto it = m_targets.find(window);
    if (it == m_targets.end()) {
        return;
    }
    Target *target = it->second.get();
    auto entryIt = std::ranges::find_if(target->entries, [overlay](const auto &entry) {
        return entry->overlay == overlay;
    });
    if (entryIt == target->entries.end()) {
        return;
    }
    for (const auto &connection : std::as_const((*entryIt)->connections)) {
        disconnect(connection);
    }
    overlay->setTarget(nullptr, QPointF());
    target->entries.erase(entryIt);

    if (target->entries.empty()) {
        removeTarget(window);
        return;
    }
    restack(target);
    updateState(target);
}

void WindowOverlayV1Integration::removeTarget(Window *window)
{
    auto it = m_targets.find(window);
    if (it == m_targets.end()) {
        return;
    }
    std::unique_ptr<Target> target = std::move(it->second);
    m_targets.erase(it);

    for (const auto &connection : std::as_const(target->connections)) {
        disconnect(connection);
    }
    for (const auto &connection : std::as_const(target->surfaceConnections)) {
        disconnect(connection);
    }
    disconnect(target->lockConnection);
    if (target->surface) {
        SurfaceInterfacePrivate::get(target->surface)->setOverlays({});
    }
    for (const auto &entry : target->entries) {
        for (const auto &connection : std::as_const(entry->connections)) {
            disconnect(connection);
        }
        entry->overlay->setTarget(nullptr, QPointF());
        // The overlay is not part of the close animation; the item goes before the window item.
        entry->overlay->sendClosed();
    }
    target->entries.clear();

    // During shutdown the server may already be gone.
    if (SeatInterface *seat = waylandServer() ? waylandServer()->seat() : nullptr) {
        seat->updatePointerFocus();
        seat->updateKeyboardFocus();
    }
}

void WindowOverlayV1Integration::restack(Target *target)
{
    std::ranges::stable_sort(target->entries, [](const auto &a, const auto &b) {
        if (a->overlay->layer() != b->overlay->layer()) {
            return a->overlay->layer() < b->overlay->layer();
        }
        return a->overlay->creationSerial() < b->overlay->creationSerial();
    });
    for (size_t i = 0; i < target->entries.size(); ++i) {
        target->entries[i]->item->setZ(1 + int(i));
    }
}

void WindowOverlayV1Integration::updateGeometry(Target *target)
{
    if (!target) {
        return;
    }
    Window *window = target->window;
    const QPointF clientInFrame = window->clientGeometry().topLeft() - window->frameGeometry().topLeft();
    const QPointF clientInSurface = window->clientGeometry().topLeft() - window->bufferGeometry().topLeft();
    for (const auto &entry : target->entries) {
        entry->item->setPosition(clientInFrame + entry->overlay->position());
        entry->overlay->setTarget(target->surface, clientInSurface);
    }
}

void WindowOverlayV1Integration::updateItems(Target *target)
{
    if (!target) {
        return;
    }
    Window *window = target->window;
    for (const auto &entry : target->entries) {
        const bool rigid = entry->overlay->effectMode() == WindowOverlayV1::EffectMode::Rigid;
        SurfaceItemWayland *item = entry->item.get();
        item->setExcludedFromCapture(entry->overlay->captureMode() == WindowOverlayV1::CaptureMode::Hidden);
        item->setIgnoresParentEffects(rigid);
        // A rigid overlay would otherwise stay in place while the window animates away.
        item->setVisible(!(rigid && window->isMinimized()));
        // Through the window item, so views that now filter the overlay out repaint too.
        window->windowItem()->scheduleRepaint(item->boundingRect().translated(item->position()));
    }
    Q_EMIT window->damaged(window);
}

void WindowOverlayV1Integration::updatePreferredState(Target *target)
{
    if (!target) {
        return;
    }
    Window *window = target->window;
    const QList<OutputInterface *> outputs = waylandServer()->display()->outputsIntersecting(window->frameGeometry().toAlignedRect());
    for (const auto &entry : target->entries) {
        SurfaceInterface *surface = entry->overlay->surface();
        surface->setOutputs(outputs);
        surface->setPreferredBufferScale(window->nextTargetScale());
        surface->setPreferredBufferTransform(window->preferredBufferTransform());
        surface->setPreferredColorDescription(window->preferredColorDescription());
    }
}

void WindowOverlayV1Integration::updateState(Target *target)
{
    if (!target) {
        return;
    }
    Window *window = target->window;
    const bool visible = window->isShown() && window->isOnCurrentDesktop() && window->isOnCurrentActivity() && !waylandServer()->isScreenLocked();
    const bool active = window->isActive();

    QList<WindowOverlayV1 *> stack;
    for (const auto &entry : target->entries) {
        entry->overlay->setVisible(visible);
        entry->overlay->setTargetActive(active);
        stack.append(entry->overlay);
    }
    if (target->surface) {
        SurfaceInterfacePrivate::get(target->surface)->setOverlays(stack);
    }

    // Constraints first: an overlay that takes all pointer input suspends the target's lock, and
    // the overlays route by the lock state that leaves.
    if (input() && input()->pointer()) {
        input()->pointer()->updatePointerConstraints();
    }
    const LockedPointerV1Interface *lock = target->surface ? target->surface->lockedPointer() : nullptr;
    const bool locked = lock && lock->isLocked();
    for (WindowOverlayV1 *overlay : std::as_const(stack)) {
        overlay->setTargetLocked(locked);
    }

    for (WindowOverlayV1 *overlay : std::as_const(stack)) {
        for (WindowOverlayChannel channel : s_channels) {
            overlay->sendInputState(channel, target->surface ? WindowOverlayV1::stateFor(stack, overlay, channel) : WindowOverlayInputState::Inactive);
        }
    }

    SeatInterface *seat = waylandServer()->seat();
    seat->updatePointerFocus();
    // While a window is being deactivated its keyboard focus is about to move away; re-routing it
    // now would hand the keys back to it for a moment (a spurious enter with the keys held).
    if (active) {
        seat->updateKeyboardFocus();
    }
}

void WindowOverlayV1Integration::updateAllStates()
{
    for (const auto &[window, target] : m_targets) {
        updateState(target.get());
    }
}

} // namespace KWin

#include "moc_windowoverlayv1integration.cpp"
