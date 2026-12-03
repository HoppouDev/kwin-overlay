/*
    SPDX-FileCopyrightText: 2026 KDE contributors

    SPDX-License-Identifier: GPL-2.0-or-later
*/

#include "kwin_wayland_test.h"

#include "core/colorpipeline.h"
#include "effect/effect.h"
#include "effect/effecthandler.h"
#include "effect/effectloader.h"
#include "plugins/colorblindnesscorrection/colorblindnesscorrection.h"
#include "plugins/invert/invert.h"
#include "scene/item.h"
#include "scene/windowitem.h"
#include "wayland_server.h"
#include "window.h"
#include "workspace.h"

#include <KWayland/Client/surface.h>

#include <QGenericMatrix>

namespace KWin
{

static bool fuzzyEqual(const QVector3D &a, const QVector3D &b, float epsilon = 1e-3)
{
    return (a - b).length() <= epsilon * std::max(1.0f, b.length());
}

static ColorPipeline linearPipeline(double maxNits)
{
    return ColorPipeline(ValueRange{.min = 0, .max = maxNits}, ColorspaceType::LinearRGB);
}

static QVector3D apply(const PlaneTransform &transform, const QVector3D &color, const ColorDescription &target)
{
    ColorPipeline pipeline = linearPipeline(target.referenceLuminance());
    for (const auto &operation : transform.color) {
        operation(pipeline, target);
    }
    return pipeline.evaluate(color);
}

static const QList<QVector3D> s_colors = {
    QVector3D(0, 0, 0),
    QVector3D(203, 203, 203),
    QVector3D(150, 20, 60),
    QVector3D(10, 180, 30),
    QVector3D(80, 90, 200),
};

class PlaneTransformTest : public QObject
{
    Q_OBJECT

private Q_SLOTS:
    void initTestCase();
    void init();
    void cleanup();

    void testPaintDataGeometry();
    void testPaintDataNotRepresentable();
    void testBrightnessSaturation_data();
    void testBrightnessSaturation();
    void testInvert();
    void testColorBlindness_data();
    void testColorBlindness();
    void testCombine();
    void testItemEffectMove();
    void testAnimationEffectPublishes_data();
    void testAnimationEffectPublishes();
    void testInvertPublishes();
};

void PlaneTransformTest::initTestCase()
{
    qputenv("XDG_DATA_DIRS", QCoreApplication::applicationDirPath().toUtf8());
    qRegisterMetaType<KWin::Window *>();
    QVERIFY(waylandServer()->init(qAppName()));

    auto config = KSharedConfig::openConfig(QString(), KConfig::SimpleConfig);
    KConfigGroup plugins(config, QStringLiteral("Plugins"));
    const auto builtinNames = EffectLoader().listOfKnownEffects();
    for (const QString &name : builtinNames) {
        plugins.writeEntry(name + QStringLiteral("Enabled"), false);
    }
    config->sync();
    kwinApp()->setConfig(config);
    qputenv("KWIN_EFFECTS_FORCE_ANIMATIONS", QByteArrayLiteral("1"));

    kwinApp()->start();
    Test::setOutputConfig({Rect(0, 0, 1280, 1024)});
}

void PlaneTransformTest::init()
{
    QVERIFY(Test::setupWaylandConnection());
}

void PlaneTransformTest::cleanup()
{
    effects->unloadAllEffects();
    Test::destroyWaylandConnection();
}

void PlaneTransformTest::testPaintDataGeometry()
{
    // The plane must land where the renderer draws the window: T(position) * data.toMatrix().
    WindowPaintData data;
    data.setXScale(0.5);
    data.setYScale(0.8);
    data.translate(10, -20);
    data.multiplyOpacity(0.6);
    const auto transform = planeTransformFromPaintData(data, RectF(0, 0, 500, 500));
    QVERIFY(transform);
    QCOMPARE(transform->opacity, 0.6);
    QCOMPARE(transform->clip, std::optional<RectF>(RectF(0, 0, 500, 500)));
    QVERIFY(transform->changesGeometry());

    const QPointF position(100, 50);
    const RectF local(30, 40, 200, 100);
    QMatrix4x4 renderer;
    renderer.translate(position.x(), position.y());
    renderer *= data.toMatrix(1.0);
    const RectF expected(renderer.map(local.topLeft()), renderer.map(local.bottomRight()));
    QCOMPARE(transform->mapToParent(local, position), expected);
}

void PlaneTransformTest::testPaintDataNotRepresentable()
{
    WindowPaintData rotated;
    rotated.setRotationAngle(10);
    QVERIFY(!planeTransformFromPaintData(rotated, std::nullopt));

    WindowPaintData crossFade;
    crossFade.setCrossFadeProgress(0.5);
    QVERIFY(!planeTransformFromPaintData(crossFade, std::nullopt));
}

void PlaneTransformTest::testBrightnessSaturation_data()
{
    QTest::addColumn<qreal>("brightness");
    QTest::addColumn<qreal>("saturation");

    QTest::newRow("brightness") << 0.5 << 1.0;
    QTest::newRow("saturation") << 1.0 << 0.3;
    QTest::newRow("both") << 0.7 << 0.0;
}

void PlaneTransformTest::testBrightnessSaturation()
{
    QFETCH(qreal, brightness);
    QFETCH(qreal, saturation);

    WindowPaintData data;
    data.setBrightness(brightness);
    data.setSaturation(saturation);
    const auto transform = planeTransformFromPaintData(data, std::nullopt);
    QVERIFY(transform);
    QCOMPARE(transform->color.size(), 1);

    // base.frag: adjustSaturation(), then rgb *= brightness, in linear light of the target.
    const ColorDescription &target = *ColorDescription::sRGB;
    const QMatrix4x4 &toXYZ = target.containerColorimetry().toXYZ();
    const QVector3D luminance(toXYZ(1, 0), toXYZ(1, 1), toXYZ(1, 2));
    for (const QVector3D &color : s_colors) {
        const float y = QVector3D::dotProduct(color, luminance);
        const QVector3D expected = (QVector3D(y, y, y) * (1 - saturation) + color * saturation) * brightness;
        QVERIFY2(fuzzyEqual(apply(*transform, color, target), expected), qPrintable(QStringLiteral("%1").arg(color.x())));
    }
}

void PlaneTransformTest::testInvert()
{
    const PlaneTransform transform = InvertEffect::planeTransform();
    QVERIFY(transform.requiresOpaqueContent);
    QVERIFY(transform.requiresFullOpacity);
    QVERIFY(transform.exclusiveColor);

    // invert.frag: nits -> gamma 2.2 relative to the reference luminance, 1 - x, and back.
    const ColorDescription &target = *ColorDescription::sRGB;
    const double reference = target.referenceLuminance();
    for (const QVector3D &sdrColor : s_colors) {
        // Inversion is only defined up to the reference luminance.
        const QVector3D color = sdrColor * (reference / 203.0);
        QVector3D expected;
        for (int i = 0; i < 3; ++i) {
            const double encoded = std::pow(color[i] / reference, 1 / 2.2);
            expected[i] = std::pow(1 - encoded, 2.2) * reference;
        }
        QVERIFY(fuzzyEqual(apply(transform, color, target), expected));
    }
}

void PlaneTransformTest::testColorBlindness_data()
{
    QTest::addColumn<int>("mode");
    QTest::addColumn<float>("intensity");

    QTest::newRow("protanopia") << int(ColorBlindnessCorrectionEffect::Protanopia) << 1.0f;
    QTest::newRow("deuteranopia") << int(ColorBlindnessCorrectionEffect::Deuteranopia) << 0.5f;
    QTest::newRow("tritanopia") << int(ColorBlindnessCorrectionEffect::Tritanopia) << 0.8f;
    QTest::newRow("monochrome") << int(ColorBlindnessCorrectionEffect::Monochrome) << 0.6f;
}

void PlaneTransformTest::testColorBlindness()
{
    QFETCH(int, mode);
    QFETCH(float, intensity);
    const auto effectMode = ColorBlindnessCorrectionEffect::Mode(mode);

    const PlaneTransform transform = ColorBlindnessCorrectionEffect::planeTransform(effectMode, intensity);
    QVERIFY(transform.exclusiveColor);
    QVERIFY(transform.requiresFullOpacity);
    QVERIFY(transform.requiresOpaqueContent);

    const ColorDescription &target = *ColorDescription::sRGB;
    const QMatrix3x3 defect = ColorBlindnessCorrectionEffect::defectMatrix(effectMode);
    // colorblindnesscorrection.frag, written out per component; GLSL mat3 takes columns.
    const auto mul = [](const std::array<float, 9> &columns, const QVector3D &v) {
        return QVector3D(columns[0] * v.x() + columns[3] * v.y() + columns[6] * v.z(),
                         columns[1] * v.x() + columns[4] * v.y() + columns[7] * v.z(),
                         columns[2] * v.x() + columns[5] * v.y() + columns[8] * v.z());
    };
    const std::array<float, 9> srgbToLMS = {17.8824, 3.45565, 0.0299566, 43.5161, 27.1554, 0.184309, 4.11935, 3.86714, 1.46709};
    const std::array<float, 9> errorMat = {0.0809444479, -0.0102485335, -0.000365296938, -0.130504409, 0.0540193266, -0.00412161469, 0.116721066, -0.113614708, 0.693511405};

    const QMatrix4x4 &toXYZ = target.containerColorimetry().toXYZ();
    const QVector3D luminance(toXYZ(1, 0), toXYZ(1, 1), toXYZ(1, 2));
    for (const QVector3D &color : s_colors) {
        QVector3D expected;
        if (effectMode == ColorBlindnessCorrectionEffect::Monochrome) {
            const float y = QVector3D::dotProduct(color, luminance);
            const float saturation = 1 - intensity;
            expected = QVector3D(y, y, y) * (1 - saturation) + color * saturation;
        } else {
            const QVector3D lms = mul(srgbToLMS, color);
            const QVector3D defected(defect(0, 0) * lms.x() + defect(0, 1) * lms.y() + defect(0, 2) * lms.z(),
                                     defect(1, 0) * lms.x() + defect(1, 1) * lms.y() + defect(1, 2) * lms.z(),
                                     defect(2, 0) * lms.x() + defect(2, 1) * lms.y() + defect(2, 2) * lms.z());
            const QVector3D error = mul(errorMat, defected);
            const QVector3D diff = (color - error) * intensity;
            expected = color + QVector3D(0, diff.x() * 0.7 + diff.y(), diff.x() * 0.7 + diff.z());
        }
        QVERIFY(fuzzyEqual(apply(transform, color, target), expected, 1e-2));
    }
}

void PlaneTransformTest::testCombine()
{
    PlaneTransform fade;
    fade.opacity = 0.5;
    PlaneTransform slide;
    slide.translation = QPointF(0, 30);
    slide.clip = RectF(0, 0, 100, 100);
    PlaneTransform scale;
    scale.scale = QPointF(0.5, 0.5);

    PlaneTransform combined;
    QVERIFY(combined.combine(fade));
    QVERIFY(combined.combine(slide));
    QCOMPARE(combined.opacity, 0.5);
    QCOMPARE(combined.translation, QPointF(0, 30));
    // At most one effect may change the geometry.
    QVERIFY(!combined.combine(scale));

    PlaneTransform exclusive = InvertEffect::planeTransform();
    PlaneTransform brightness = *planeTransformFromPaintData([] {
        WindowPaintData data;
        data.setBrightness(0.5);
        return std::move(data);
    }(), std::nullopt);
    QVERIFY(!exclusive.combine(brightness));
}

void PlaneTransformTest::testItemEffectMove()
{
    // Item tracks the effect objects, also when they are moved, like AniData does.
    Item item;
    QVERIFY(!item.hasEffects());
    {
        ItemEffect effect(&item);
        QVERIFY(item.hasEffects());
        QVERIFY(!item.combinedPlaneTransform());

        PlaneTransform transform;
        transform.opacity = 0.25;
        effect.setPlaneTransform(transform);
        QCOMPARE(item.combinedPlaneTransform()->opacity, 0.25);

        ItemEffect moved(std::move(effect));
        QCOMPARE(item.combinedPlaneTransform()->opacity, 0.25);

        ItemEffect assigned;
        assigned = std::move(moved);
        QCOMPARE(item.combinedPlaneTransform()->opacity, 0.25);
    }
    QVERIFY(!item.hasEffects());

    // A plain effect count (e.g. blur) is never representable.
    item.addEffect();
    QVERIFY(!item.combinedPlaneTransform());
    item.removeEffect();
}

void PlaneTransformTest::testAnimationEffectPublishes_data()
{
    QTest::addColumn<QString>("effectName");

    QTest::newRow("Fade") << QStringLiteral("fade");
    QTest::newRow("Scale") << QStringLiteral("scale");
}

void PlaneTransformTest::testAnimationEffectPublishes()
{
    QFETCH(QString, effectName);
    QVERIFY(effects->loadEffect(effectName));
    Effect *effect = effects->findEffect(effectName);
    QVERIFY(effect);

    std::unique_ptr<KWayland::Client::Surface> surface(Test::createSurface());
    std::unique_ptr<Test::XdgToplevel> shellSurface(Test::createXdgToplevelSurface(surface.get()));
    Window *window = Test::renderAndWaitForShown(surface.get(), QSize(100, 50), Qt::blue);
    QVERIFY(window);
    QVERIFY(effect->isActive());

    // While the open animation runs, the window's effects can be reproduced by a plane, and
    // the published values move with the animation.
    std::optional<PlaneTransform> first;
    QTRY_VERIFY((first = window->windowItem()->combinedPlaneTransform()).has_value() && (first->opacity < 1 || first->scale != QPointF(1, 1)));
    QVERIFY(window->windowItem()->mapToSceneForScanout(window->windowItem()->rect(), true));
    QTRY_VERIFY(!effect->isActive() || [&] {
        const auto now = window->windowItem()->combinedPlaneTransform();
        return now && (now->opacity != first->opacity || now->scale != first->scale);
    }());
    QTRY_VERIFY(!effect->isActive());
    QVERIFY(!window->windowItem()->hasEffects());
}

void PlaneTransformTest::testInvertPublishes()
{
    QVERIFY(effects->loadEffect(QStringLiteral("invert")));
    Effect *effect = effects->findEffect(QStringLiteral("invert"));
    QVERIFY(effect);

    std::unique_ptr<KWayland::Client::Surface> surface(Test::createSurface());
    std::unique_ptr<Test::XdgToplevel> shellSurface(Test::createXdgToplevelSurface(surface.get()));
    Window *window = Test::renderAndWaitForShown(surface.get(), QSize(100, 50), Qt::blue);
    QVERIFY(window);
    workspace()->activateWindow(window);

    QVERIFY(QMetaObject::invokeMethod(effect, "toggleWindow"));
    QVERIFY(window->windowItem()->hasEffects());
    const auto transform = window->windowItem()->combinedPlaneTransform();
    QVERIFY(transform);
    QCOMPARE(transform->color.size(), 1);
    QVERIFY(transform->requiresOpaqueContent);
    QVERIFY(!transform->changesGeometry());

    // A translucent window can't keep the inversion on a plane.
    window->setOpacity(0.5);
    QVERIFY(!window->windowItem()->mapToSceneForScanout(window->windowItem()->rect(), true));
}

} // namespace KWin

WAYLANDTEST_MAIN(KWin::PlaneTransformTest)
#include "plane_transform_test.moc"
