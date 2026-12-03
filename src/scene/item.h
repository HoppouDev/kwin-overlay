/*
    SPDX-FileCopyrightText: 2021 Vlad Zahorodnii <vlad.zahorodnii@kde.org>

    SPDX-License-Identifier: GPL-2.0-or-later
*/

#pragma once

#include "core/colorspace.h"
#include "core/rect.h"
#include "core/region.h"
#include "effect/globals.h"
#include "scene/borderradius.h"
#include "scene/itemgeometry.h"

#include <QList>
#include <QObject>
#include <QPointer>
#include <QTransform>

#include <functional>

#include <optional>

namespace KWin
{

class RenderView;
class Scene;
class SyncReleasePoint;
class DrmDevice;
class Item;
class LogicalOutput;
class OutputFrame;
class SceneView;
class ItemRenderer;
class RenderDevice;

class ColorPipeline;

/**
 * What an effect does to an item, in a form a scanout plane can reproduce.
 */
struct KWIN_EXPORT PlaneTransform
{
    /**
     * Maps a point of the item to its parent as position + translation + scale * point.
     */
    QPointF scale = QPointF(1, 1);
    QPointF translation;
    /**
     * Visible area in scene coordinates, after the transform.
     */
    std::optional<RectF> clip;
    qreal opacity = 1.0;
    /**
     * Color operations, each appended to a pipeline whose current stage is linear light in the
     * target's colorimetry, the stage where the renderer applies brightness and saturation.
     */
    QList<std::function<void(ColorPipeline &pipeline, const ColorDescription &target)>> color;
    /**
     * The color operations are only correct for opaque content.
     */
    bool requiresOpaqueContent = false;
    /**
     * The color operations are only correct if no other effect changes the color, for example
     * because the shader applies its own operations in an order a plane can't reproduce.
     */
    bool exclusiveColor = false;
    /**
     * The color operations are only correct if nothing makes the item translucent.
     */
    bool requiresFullOpacity = false;

    bool changesGeometry() const;
    /**
     * Combines @p other into this. Fails if both change the geometry.
     */
    bool combine(const PlaneTransform &other);
    /**
     * Maps @p rect from the item's coordinates into its parent's.
     */
    RectF mapToParent(const RectF &rect, const QPointF &itemPosition) const;
};

class KWIN_EXPORT ItemEffect
{
public:
    explicit ItemEffect(Item *item);
    explicit ItemEffect(const ItemEffect &copy) = delete;
    explicit ItemEffect(ItemEffect &&move);
    explicit ItemEffect();
    virtual ~ItemEffect();

    ItemEffect &operator=(const ItemEffect &copy) = delete;
    ItemEffect &operator=(ItemEffect &&move);

    /**
     * Publishes what the effect does to the item for the current frame. Without a value (the
     * default) the effect can't be reproduced by a scanout plane.
     */
    void setPlaneTransform(const std::optional<PlaneTransform> &transform);
    const std::optional<PlaneTransform> &planeTransform() const;

private:
    QPointer<Item> m_item;
    std::optional<PlaneTransform> m_planeTransform;
};

/**
 * The Item class is the base class for items in the scene.
 */
class KWIN_EXPORT Item : public QObject
{
    Q_OBJECT

public:
    explicit Item(Item *parent = nullptr);
    ~Item() override;

    Scene *scene() const;

    qreal opacity() const;
    void setOpacity(qreal opacity);

    QPointF position() const;
    void setPosition(const QPointF &point);

    QSizeF size() const;
    void setSize(const QSizeF &size);

    void setGeometry(const RectF &rect);

    int z() const;
    void setZ(int z);

    /**
     * Returns the enclosing rectangle of the item. The rect equals Rect(0, 0, width(), height()).
     */
    RectF rect() const;
    /**
     * Returns the enclosing rectangle of the item and all of its descendants.
     */
    RectF boundingRect() const;

    virtual RegionF shape() const;
    virtual RegionF opaque() const;

    /**
     * Returns the visual parent of the item. Note that the visual parent differs from
     * the QObject parent.
     */
    Item *parentItem() const;
    void setParentItem(Item *parent);
    QList<Item *> childItems() const;
    QList<Item *> sortedChildItems() const;

    QTransform transform() const;
    void setTransform(const QTransform &transform);

    /**
     * Maps the given @a region from the item's coordinate system to the view's coordinate
     * system, snapping positions to the view's coordinate grid to match the renderer
     */
    Region mapToView(const Region &region, const RenderView *view) const;
    /**
     * Maps the given @a region from the item's coordinate system to the view's coordinate
     * system, snapping positions to the view's coordinate grid to match the renderer
     */
    RegionF mapToView(const RegionF &region, const RenderView *view) const;
    /**
     * Maps the given @a rect from the item's coordinate system to the view's coordinate
     * system, snapping positions to the view's coordinate grid to match the renderer
     */
    RectF mapToView(const RectF &rect, const RenderView *view) const;

    /**
     * Maps the given @a region from the item's coordinate system to the scene's coordinate
     * system.
     */
    Region mapToScene(const Region &region) const;
    /**
     * Maps the given @a region from the item's coordinate system to the scene's coordinate
     * system.
     */
    RegionF mapToScene(const RegionF &region) const;
    /**
     * Maps the given @a rect from the item's coordinate system to the scene's coordinate
     * system.
     */
    RectF mapToScene(const RectF &rect) const;
    /**
     * Maps the given @a rect from the scene's coordinate system to the item's coordinate
     * system.
     */
    RectF mapFromScene(const RectF &rect) const;

    /**
     * Moves this item right before the specified @a sibling in the parent's children list.
     */
    void stackBefore(Item *sibling);
    /**
     * Moves this item right after the specified @a sibling in the parent's children list.
     */
    void stackAfter(Item *sibling);

    bool explicitVisible() const;
    bool isVisible() const;
    void setVisible(bool visible);

    BorderRadius borderRadius() const;
    void setBorderRadius(const BorderRadius &radius);

    Rect paintedDeviceArea(RenderView *delegate, const RectF &logicalRect) const;
    Region paintedDeviceArea(RenderView *delegate, const RegionF &logicalRegion) const;

    void scheduleRepaint(const RectF &region);
    void scheduleSceneRepaint(const RectF &region);
    void scheduleRepaint(const RegionF &region);
    void scheduleSceneRepaint(const RegionF &region);
    void scheduleRepaint(RenderView *delegate, const RegionF &region);
    void scheduleFrame(std::optional<std::chrono::steady_clock::time_point> targetTime = std::nullopt);
    bool hasRepaints(RenderView *view) const;
    Region takeDeviceRepaints(RenderView *delegate);
    void resetRepaints(RenderView *delegate);

    WindowQuadList quads(ItemRenderer *renderer) const;
    virtual void preprocess(ItemRenderer *renderer);
    const std::shared_ptr<ColorDescription> &colorDescription() const;
    RenderingIntent renderingIntent() const;
    PresentationModeHint presentationHint() const;

    bool hasEffects() const;
    void addEffect();
    void removeEffect();
    /**
     * Returns what all active effects do, if every one of them can be reproduced by a scanout
     * plane and at most one changes the geometry.
     */
    std::optional<PlaneTransform> combinedPlaneTransform() const;

    struct ScanoutMapping
    {
        // The rect in scene coordinates, before the clip is applied.
        RectF sceneRect;
        // Everything the item and its ancestors do to it; opacity includes the items' own opacity.
        PlaneTransform transform;
    };
    /**
     * Maps @p rect to the scene like the renderer does, including the plane transforms of the
     * ancestors' effects. Returns nothing if an ancestor's effect can't be reproduced by a plane.
     * With @p separateRigidItems, items that ignore their parent's effects are drawn on their own,
     * without those effects and without the ancestors' opacity.
     */
    std::optional<ScanoutMapping> mapToSceneForScanout(const RectF &rect, bool separateRigidItems) const;

    /**
     * Whether this item is left out of screencasts and screenshots.
     */
    bool isExcludedFromCapture() const;
    void setExcludedFromCapture(bool excluded);

    /**
     * Whether per-window effects of the window this item belongs to are not applied to it.
     */
    bool ignoresParentEffects() const;
    void setIgnoresParentEffects(bool ignores);

    /**
     * Whether this item presents with its parent window's frames. While that window drives the
     * refresh rate (adaptive sync or tearing), a repaint of this item doesn't start a frame of its
     * own; it is shown with the window's next frame.
     */
    bool followsParentFrames() const;
    void setFollowsParentFrames(bool follows);

    void collectItems(QList<QPointer<Item>> &list, LogicalOutput *filter, SceneView *viewFilter);
    void prepareFrame(SceneView *view, LogicalOutput *output, std::chrono::nanoseconds timestamp);
    void framePainted(SceneView *view, LogicalOutput *output, OutputFrame *frame, std::chrono::milliseconds timestamp);

    bool isAncestorOf(const Item *item) const;
    /**
     * @returns if this Item or any of its children have contents to be rendered
     */
    bool hasVisibleContents() const;

Q_SIGNALS:
    void childAdded(KWin::Item *item);
    void childRemoved(KWin::Item *item);
    void visibleChanged();
    /**
     * This signal is emitted when the position of this item has changed.
     */
    void positionChanged();
    /**
     * This signal is emitted when the size of this item has changed.
     */
    void sizeChanged();

    /**
     * This signal is emitted when the rectangle that encloses this item and all of its children
     * has changed.
     */
    void boundingRectChanged();

protected:
    virtual WindowQuadList buildQuads(ItemRenderer *renderer) const;
    virtual void handlePrepareFrame(SceneView *view, std::chrono::nanoseconds timestamp);
    virtual void handleFramePainted(SceneView *view, LogicalOutput *output, OutputFrame *frame, std::chrono::milliseconds timestamp);
    virtual void releaseResources(RenderDevice *device);
    void discardQuads();
    void setColorDescription(const std::shared_ptr<ColorDescription> &description);
    void setRenderingIntent(RenderingIntent intent);
    void setPresentationHint(PresentationModeHint hint);
    void setScene(Scene *scene);

private:
    void addChild(Item *item);
    void removeChild(Item *item);
    void updateBoundingRect();
    void updateItemToSceneTransform();
    void scheduleRepaintInternal(const RegionF &region);
    void scheduleRepaintInternal(RenderView *delegate, const RegionF &region);
    void scheduleSceneRepaintInternal(const RegionF &region);
    void markSortedChildItemsDirty();

    bool computeEffectiveVisibility() const;
    void updateEffectiveVisibility();
    void removeRepaints(RenderView *delegate);

    void scheduleMoveRepaint(Item *originallyMovedItem);

    Scene *m_scene = nullptr;
    QPointer<Item> m_parentItem;
    QList<Item *> m_childItems;
    QTransform m_transform;
    QTransform m_itemToSceneTransform;
    QTransform m_sceneToItemTransform;
    RectF m_boundingRect;
    QPointF m_position;
    QSizeF m_size = QSize(0, 0);
    BorderRadius m_borderRadius;
    qreal m_opacity = 1;
    int m_z = 0;
    bool m_explicitVisible = true;
    bool m_effectiveVisible = true;
    QMap<RenderView *, Region> m_deviceRepaints;
    mutable std::optional<WindowQuadList> m_quads;
    mutable std::optional<QList<Item *>> m_sortedChildItems;
    std::shared_ptr<ColorDescription> m_colorDescription = ColorDescription::sRGB;
    RenderingIntent m_renderingIntent = RenderingIntent::Perceptual;
    PresentationModeHint m_presentationHint = PresentationModeHint::VSync;
    int m_effectCount = 0;
    QList<ItemEffect *> m_itemEffects;
    bool m_excludedFromCapture = false;
    bool m_ignoresParentEffects = false;
    bool m_followsParentFrames = false;

    friend class Scene;
    friend class ItemEffect;
};

} // namespace KWin
