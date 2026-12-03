/*
    SPDX-FileCopyrightText: 2026 KDE contributors

    SPDX-License-Identifier: LGPL-2.1-only OR LGPL-3.0-only OR LicenseRef-KDE-Accepted-LGPL
*/
#pragma once

#include "core/rect.h"
#include "kwin_export.h"

#include <QList>
#include <QObject>
#include <QPointF>
#include <QPointer>
#include <QSize>
#include <QUuid>
#include <QVarLengthArray>

#include <array>
#include <memory>
#include <span>

struct wl_client;

namespace KWin
{

class Display;
class SurfaceInterface;
class WindowOverlayV1Private;

enum class WindowOverlayChannel : uint32_t {
    Pointer = 0,
    Keyboard = 1,
    Touch = 2,
};

enum class WindowOverlayArea : uint32_t {
    None = 0,
    Region = 1,
    All = 2,
};

enum class WindowOverlayPropagation : uint32_t {
    Block = 0,
    Pass = 1,
};

enum class WindowOverlayInputState : uint32_t {
    Inactive = 0,
    Exclusive = 1,
    Shared = 2,
};

struct WindowOverlayInputSettings
{
    WindowOverlayArea area = WindowOverlayArea::None;
    WindowOverlayPropagation propagation = WindowOverlayPropagation::Block;

    bool operator==(const WindowOverlayInputSettings &other) const = default;
};

/**
 * One overlay of a window, as seen by the input routing rules.
 */
struct WindowOverlayLayer
{
    const void *client = nullptr;
    std::array<WindowOverlayInputSettings, 3> input;
    bool visible = true;
    bool targetActive = false;
    bool targetLocked = false;
    // Whether the overlay's input region contains a point in target surface coordinates. A plain
    // function and context instead of a std::function: routing runs on every pointer motion.
    bool (*containsInput)(const void *context, const QPointF &position) = nullptr;
    const void *inputContext = nullptr;
    // Bounds of the overlay's input region in target surface coordinates.
    RectF inputBounds;
};

/**
 * The input routing rules for a window and its overlays. The stack is ordered from the bottom
 * to the top. Every caller that routes input or reports input states goes through these.
 */
namespace WindowOverlayRules
{

/**
 * Returns the indices of the receivers ordered from the top to the bottom. The index -1 stands
 * for the window itself. @p targetHit tells whether the window itself would get the input at
 * @p position; it is ignored for the keyboard.
 */
KWIN_EXPORT QVarLengthArray<int, 8> route(std::span<const WindowOverlayLayer> stack, WindowOverlayChannel channel, const QPointF &position, bool targetHit);
KWIN_EXPORT WindowOverlayInputState stateFor(std::span<const WindowOverlayLayer> stack, int index, WindowOverlayChannel channel);

}

class KWIN_EXPORT WindowOverlayV1 : public QObject
{
    Q_OBJECT

public:
    enum class CaptureMode : uint32_t {
        Visible = 0,
        Hidden = 1,
    };

    enum class EffectMode : uint32_t {
        Follow = 0,
        Rigid = 1,
    };

    WindowOverlayV1(SurfaceInterface *surface, const QUuid &windowUuid, quint64 creationSerial, wl_client *client, uint32_t id, uint32_t version);
    ~WindowOverlayV1() override;

    static WindowOverlayV1 *get(SurfaceInterface *surface);
    /**
     * Returns the overlay that @p surface or one of its subsurface parents is, if any.
     */
    static WindowOverlayV1 *containing(SurfaceInterface *surface);

    SurfaceInterface *surface() const;
    QUuid windowUuid() const;
    quint64 creationSerial() const;

    QPoint position() const;
    int layer() const;
    WindowOverlayInputSettings input(WindowOverlayChannel channel) const;
    CaptureMode captureMode() const;
    EffectMode effectMode() const;

    /**
     * The surface the overlay is attached to, and the offset of the target's client area in
     * that surface's coordinates. Set by the integration.
     */
    void setTarget(SurfaceInterface *target, const QPointF &clientAreaOffset);
    SurfaceInterface *target() const;
    /**
     * The position of the overlay in target surface coordinates.
     */
    QPointF offset() const;

    void setVisible(bool visible);
    bool isVisible() const;
    void setTargetActive(bool active);
    bool isTargetActive() const;
    void setTargetLocked(bool locked);
    bool isTargetLocked() const;

    WindowOverlayLayer layerState() const;

    void sendConfigure(const QSize &size);
    void sendClosed();
    bool isClosed() const;
    void sendInputState(WindowOverlayChannel channel, WindowOverlayInputState state);

    /**
     * Returns the receivers for @p channel at @p position (in target surface coordinates)
     * ordered from the top to the bottom; nullptr stands for the window itself.
     */
    static QList<WindowOverlayV1 *> route(const QList<WindowOverlayV1 *> &stack, WindowOverlayChannel channel, const QPointF &position, bool targetHit);
    static WindowOverlayInputState stateFor(const QList<WindowOverlayV1 *> &stack, WindowOverlayV1 *overlay, WindowOverlayChannel channel);
    /**
     * Whether an overlay in @p stack takes all pointer input of its window and blocks it.
     * While that is the case the window's pointer lock or confinement is suspended.
     */
    static bool takesAllPointerInput(const QList<WindowOverlayV1 *> &stack);

Q_SIGNALS:
    void aboutToBeDestroyed();
    void positionChanged();
    void layerChanged();
    void inputChanged();
    void captureModeChanged();
    void effectModeChanged();

private:
    std::unique_ptr<WindowOverlayV1Private> d;
    friend class WindowOverlayV1Private;
};

class WindowOverlayManagerV1Private;

class KWIN_EXPORT WindowOverlayManagerV1 : public QObject
{
    Q_OBJECT

public:
    explicit WindowOverlayManagerV1(Display *display, QObject *parent = nullptr);
    ~WindowOverlayManagerV1() override;

Q_SIGNALS:
    void overlayCreated(WindowOverlayV1 *overlay);

private:
    std::unique_ptr<WindowOverlayManagerV1Private> d;
    friend class WindowOverlayManagerV1Private;
};

} // namespace KWin
