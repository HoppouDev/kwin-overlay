/*
    SPDX-FileCopyrightText: 2023 Fushan Wen <qydwhotmail@gmail.com>

    SPDX-License-Identifier: GPL-2.0-or-later
*/

#pragma once

#include <unordered_set>

#include "effect/offscreeneffect.h"

#include "opengl/glshadermanager.h"
#include <QGenericMatrix>
#include <QMatrix4x4>

namespace KWin
{

/**
 * The color filter supports protanopia, deuteranopia, tritanopia, and monochrome.
 */
class ColorBlindnessCorrectionEffect : public OffscreenEffect
{
    Q_OBJECT

public:
    enum Mode {
        Protanopia = 0, //<Greatly reduced reds
        Deuteranopia, //<Greatly reduced greens
        Tritanopia, //<Greatly reduced blues
        Monochrome, //<Monochrome
    };

    explicit ColorBlindnessCorrectionEffect();
    ~ColorBlindnessCorrectionEffect() override;

    bool isActive() const override;
    bool provides(Feature) override;
    void reconfigure(ReconfigureFlags flags) override;
    int requestedEffectChainPosition() const override;
    bool drawWindow(const RenderTarget &renderTarget,
                    const RenderViewport &viewport,
                    EffectWindow *w,
                    int mask,
                    const Region &logicalRegion,
                    WindowPaintData &data) override;

    static bool supported();

    /**
     * What the shader for @p mode does, in a form a scanout plane can reproduce.
     */
    static PlaneTransform planeTransform(Mode mode, float intensity);
    /**
     * The correction the shader applies for @p mode, in linear light of the target.
     */
    static QMatrix4x4 correctionMatrix(Mode mode, float intensity);
    static QMatrix3x3 defectMatrix(Mode mode);

public Q_SLOTS:
    void slotWindowDeleted(KWin::EffectWindow *w);

private Q_SLOTS:
    void correctColor(KWin::EffectWindow *w);

private:
    void loadData();

    Mode m_mode = Protanopia;
    float m_intensity = 1.0f;

    std::unordered_set<KWin::EffectWindow *> m_windows;
    std::unique_ptr<GLShader> m_shader;
};

} // namespace
