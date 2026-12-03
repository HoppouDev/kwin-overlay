/*
    SPDX-FileCopyrightText: 2023 Fushan Wen <qydwhotmail@gmail.com>

    SPDX-License-Identifier: GPL-2.0-or-later
*/

#include "colorblindnesscorrection.h"

#include "core/colorpipeline.h"
#include "effect/effecthandler.h"
#include "opengl/glshader.h"
#include "scene/item.h"

#include "colorblindnesscorrectionconfig.h"

Q_LOGGING_CATEGORY(KWIN_COLORBLINDNESS_CORRECTION, "kwin_effect_colorblindnesscorrection", QtWarningMsg)

static void ensureResources()
{
    // Must initialize resources manually because the effect is a static lib.
    Q_INIT_RESOURCE(colorblindnesscorrection);
}

namespace KWin
{

ColorBlindnessCorrectionEffect::ColorBlindnessCorrectionEffect()
    : OffscreenEffect()
{
    ColorBlindnessCorrectionSettings::instance(effects->config());
    m_mode = static_cast<Mode>(ColorBlindnessCorrectionSettings::mode());
    m_intensity = std::clamp<float>(ColorBlindnessCorrectionSettings::intensity(), 0.0f, 1.0f);

    loadData();
}

ColorBlindnessCorrectionEffect::~ColorBlindnessCorrectionEffect()
{
}

bool ColorBlindnessCorrectionEffect::supported()
{
    return effects->isOpenGLCompositing();
}

QMatrix3x3 ColorBlindnessCorrectionEffect::defectMatrix(Mode mode)
{
    QMatrix3x3 defectMatrix;
    switch (mode) {
    case Deuteranopia:
        defectMatrix(0, 0) = 1.0;
        defectMatrix(1, 0) = 0.494207;
        defectMatrix(2, 0) = 0.0;
        defectMatrix(0, 1) = 0.0;
        defectMatrix(1, 1) = 0.0;
        defectMatrix(2, 1) = 0.0;
        defectMatrix(0, 2) = 0.0;
        defectMatrix(1, 2) = 1.24827;
        defectMatrix(2, 2) = 1.0;
        break;
    case Tritanopia:
        defectMatrix(0, 0) = 1.0;
        defectMatrix(1, 0) = 0.0;
        defectMatrix(2, 0) = -0.395913;
        defectMatrix(0, 1) = 0.0;
        defectMatrix(1, 1) = 1.0;
        defectMatrix(2, 1) = 0.801109;
        defectMatrix(0, 2) = 0.0;
        defectMatrix(1, 2) = 0.0;
        defectMatrix(2, 2) = 0.0;
        break;
    case Monochrome:
        break;
    case Protanopia: // Most common, use it as fallback
    default:
        defectMatrix(0, 0) = 0.0;
        defectMatrix(1, 0) = 0.0;
        defectMatrix(2, 0) = 0.0;
        defectMatrix(0, 1) = 2.02344;
        defectMatrix(1, 1) = 1.0;
        defectMatrix(2, 1) = 0.0;
        defectMatrix(0, 2) = -2.52581;
        defectMatrix(1, 2) = 0.0;
        defectMatrix(2, 2) = 1.0;
        break;
    }

    return defectMatrix;
}

// GLSL mat3 constructors take columns.
static QMatrix3x3 fromGlslMat3(const std::array<float, 9> &values)
{
    QMatrix3x3 matrix;
    for (int column = 0; column < 3; ++column) {
        for (int row = 0; row < 3; ++row) {
            matrix(row, column) = values[column * 3 + row];
        }
    }
    return matrix;
}

QMatrix4x4 ColorBlindnessCorrectionEffect::correctionMatrix(Mode mode, float intensity)
{
    // colorblindnesscorrection.frag:
    //   diff = (rgb - errorMat * defectMatrix * srgbToLMS * rgb) * intensity
    //   rgb += (0, 0.7 * diff.r + diff.g, 0.7 * diff.r + diff.b)
    const QMatrix3x3 srgbToLMS = fromGlslMat3({17.8824, 3.45565, 0.0299566, 43.5161, 27.1554, 0.184309, 4.11935, 3.86714, 1.46709});
    const QMatrix3x3 errorMat = fromGlslMat3({0.0809444479, -0.0102485335, -0.000365296938, -0.130504409, 0.0540193266, -0.00412161469, 0.116721066, -0.113614708, 0.693511405});
    QMatrix3x3 correction;
    correction.fill(0);
    correction(1, 0) = 0.7;
    correction(1, 1) = 1;
    correction(2, 0) = 0.7;
    correction(2, 2) = 1;

    const QMatrix3x3 identity;
    const QMatrix3x3 diff = (identity - errorMat * defectMatrix(mode) * srgbToLMS) * intensity;
    const QMatrix3x3 total = identity + correction * diff;

    QMatrix4x4 matrix;
    for (int row = 0; row < 3; ++row) {
        for (int column = 0; column < 3; ++column) {
            matrix(row, column) = total(row, column);
        }
    }
    return matrix;
}

PlaneTransform ColorBlindnessCorrectionEffect::planeTransform(Mode mode, float intensity)
{
    PlaneTransform transform;
    // The shaders apply their own saturation, so other color changes can't be combined.
    transform.exclusiveColor = true;
    // The offscreen texture may still hold the window's content under the plane, which is
    // only invisible if the plane covers it completely.
    transform.requiresOpaqueContent = true;
    transform.requiresFullOpacity = true;
    if (mode == Monochrome) {
        transform.color.append([intensity](ColorPipeline &pipeline, const ColorDescription &target) {
            pipeline.addMatrix(brightnessSaturationMatrix(1, 1 - intensity, target), ColorspaceType::LinearRGB);
        });
    } else {
        transform.color.append([matrix = correctionMatrix(mode, intensity)](ColorPipeline &pipeline, const ColorDescription &) {
            pipeline.addMatrix(matrix, ColorspaceType::LinearRGB);
        });
    }
    return transform;
}

void ColorBlindnessCorrectionEffect::loadData()
{
    ensureResources();

    const QMatrix3x3 defectMatrix = ColorBlindnessCorrectionEffect::defectMatrix(m_mode);
    const QString fragPath = m_mode == Monochrome ? QStringLiteral(":/effects/colorblindnesscorrection/shaders/monochrome.frag")
                                                  : QStringLiteral(":/effects/colorblindnesscorrection/shaders/colorblindnesscorrection.frag");

    m_shader = ShaderManager::instance()->generateShaderFromFile(ShaderTrait::MapTexture, QString(), fragPath);

    if (!m_shader) {
        qCCritical(KWIN_COLORBLINDNESS_CORRECTION) << "Failed to load the shader!";
        return;
    }

    ShaderBinder binder{m_shader.get()};

    if (m_mode != Monochrome) {
        // These uniforms aren't present in the monochrome shader, so we shouldn't set them there.
        m_shader->setUniform("intensity", m_intensity);
        m_shader->setUniform("defectMatrix", defectMatrix);
    }

    for (const auto windows = effects->stackingOrder(); EffectWindow *w : windows) {
        correctColor(w);
    }
    effects->addRepaintFull();

    connect(effects, &EffectsHandler::windowDeleted, this, &ColorBlindnessCorrectionEffect::slotWindowDeleted);
    connect(effects, &EffectsHandler::windowAdded, this, &ColorBlindnessCorrectionEffect::correctColor);
}

bool ColorBlindnessCorrectionEffect::drawWindow(const RenderTarget &renderTarget,
                                                const RenderViewport &viewport,
                                                EffectWindow *w,
                                                int mask,
                                                const Region &logicalRegion,
                                                WindowPaintData &data)
{
    // The 'saturation' uniform is exported in the base function, so we have to modify its value beforehand.
    if (m_mode == Monochrome) {
        data.setSaturation(1.0f - m_intensity);
    }

    return OffscreenEffect::drawWindow(renderTarget, viewport, w, mask, logicalRegion, data);
}

void ColorBlindnessCorrectionEffect::correctColor(KWin::EffectWindow *w)
{
    if (m_windows.contains(w)) {
        return;
    }

    redirect(w);
    setShader(w, m_shader.get());
    setPlaneTransform(w, planeTransform(m_mode, m_intensity));
    m_windows.insert(w);
}

void ColorBlindnessCorrectionEffect::slotWindowDeleted(EffectWindow *w)
{
    if (auto it = m_windows.find(w); it != m_windows.end()) {
        m_windows.erase(it);
    }
}

bool ColorBlindnessCorrectionEffect::isActive() const
{
    return !m_windows.empty();
}

bool ColorBlindnessCorrectionEffect::provides(Feature f)
{
    return f == Contrast;
}

void ColorBlindnessCorrectionEffect::reconfigure(ReconfigureFlags flags)
{
    if (flags != Effect::ReconfigureAll) {
        return;
    }

    ColorBlindnessCorrectionSettings::self()->read();
    const auto newMode = static_cast<Mode>(ColorBlindnessCorrectionSettings::mode());
    const auto newIntensity = std::clamp<float>(ColorBlindnessCorrectionSettings::intensity(), 0.0f, 1.0f);
    if (m_mode == newMode && qFuzzyCompare(m_intensity, newIntensity)) {
        return;
    }

    m_mode = newMode;
    m_intensity = newIntensity;

    disconnect(effects, &EffectsHandler::windowDeleted, this, &ColorBlindnessCorrectionEffect::slotWindowDeleted);
    disconnect(effects, &EffectsHandler::windowAdded, this, &ColorBlindnessCorrectionEffect::correctColor);

    for (EffectWindow *w : m_windows) {
        unredirect(w);
    }
    m_windows.clear();

    loadData();
}

int ColorBlindnessCorrectionEffect::requestedEffectChainPosition() const
{
    return 98;
}

} // namespace

#include "moc_colorblindnesscorrection.cpp"
