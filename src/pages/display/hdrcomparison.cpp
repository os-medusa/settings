// SPDX-License-Identifier: BSD-3-Clause
#include "hdrcomparison.h"

#include <algorithm>
#include <cmath>
#include "base/i18n.h"
#include "ui/cell_layout.h"
#include "ui/dialog_window.h"
#include "ui/label.h"
#include "ui/keys.h"
#include "ui/painter.h"
#include "ui/slider.h"
#include "ui/text_field.h"
#include "ui/theme.h"
#include "widgets/metrics.h"
#include "widgets/picture.h"
#include "widgets/sections.h"

using namespace cutefish::ui;
using cutefish::i18n::tr;

namespace settings {
namespace {
constexpr double aspect = 2.4;
constexpr double frameGap = metrics::controlSpacing;
constexpr double radius = 8;
constexpr double editorBreakpoint = 440;
}

HdrComparisonFrame::HdrComparisonFrame(bool loadSdr)
{
    if (loadSdr)
        m_sdr = Image::fromFile(dataPath("images/hdr/golden-bay-sdr.png"));
    m_message = addChild<Label>();
    m_message->setWrap(true);
    m_message->setTextAlignment(Label::TextAlignment::Center);
    m_message->setVerticallyCentered(true);
    m_message->setColor(ColorId::DisabledText);
    m_message->setLayoutHints({.fillWidth = true});
    setMessage(loadSdr ? tr("SDR image unavailable") : tr("HDR preview unavailable here"));
}
void HdrComparisonFrame::setMessage(std::string text)
{
    m_message->setText(std::move(text));
    m_message->setVisible(!m_nativePresented && m_sdr.isNull());
}
void HdrComparisonFrame::setNativePresented(bool presented)
{
    if (m_nativePresented == presented)
        return;
    m_nativePresented = presented;
    m_message->setVisible(!presented && m_sdr.isNull());
    requestPaint();
}
void HdrComparisonFrame::layout()
{
    m_message->setGeometry(localRect().shrunk({metrics::s, metrics::s, metrics::s, metrics::s}));
}
void HdrComparisonFrame::paint(Painter& painter)
{
    const auto rect = localRect();
    painter.drawRoundedRect(rect, {radius, 0, themeCorners()}, Theme::current().background);
    if (!m_nativePresented && !m_sdr.isNull()) {
        painter.save();
        painter.clipRoundedRect(rect, radius, themeCorners());
        painter.drawImage(m_sdr, rect);
        painter.restore();
    }
}

HdrComparisonFrames::HdrComparisonFrames(bool loadSdr)
{
    setLayoutHints({.fillWidth = true});
    m_sdr = addChild<HdrComparisonFrame>(loadSdr);
    m_sdr->setName("display:hdr-sdr-image");
    m_hdr = addChild<HdrComparisonFrame>(false);
    m_hdr->setName("display:hdr-pq-image");
    m_sdrLabel = addChild<Label>(tr("SDR"));
    m_hdrLabel = addChild<Label>(tr("HDR"));
    for (auto* label : {m_sdrLabel, m_hdrLabel}) {
        label->setWeight(500);
        label->setTextAlignment(Label::TextAlignment::Center);
        label->setVerticallyCentered(true);
    }
}
double HdrComparisonFrames::frameWidth(double total) const
{
    return std::max(0.0, (total - frameGap) / 2);
}
SizeF HdrComparisonFrames::sizeHint() const
{
    constexpr double width = 480;
    return {width, heightForWidth(width)};
}
double HdrComparisonFrames::heightForWidth(double width) const
{
    return frameWidth(width) / aspect + metrics::xs
        + std::max(m_sdrLabel->sizeHint().height, m_hdrLabel->sizeHint().height);
}
void HdrComparisonFrames::layout()
{
    const double w = frameWidth(geometry().width);
    const double h = w / aspect;
    const double labelY = h + metrics::xs;
    const double labelH = std::max(m_sdrLabel->sizeHint().height, m_hdrLabel->sizeHint().height);
    m_sdr->setGeometry({0, 0, w, h});
    m_hdr->setGeometry({w + frameGap, 0, w, h});
    m_sdrLabel->setGeometry({0, labelY, w, labelH});
    m_hdrLabel->setGeometry({w + frameGap, labelY, w, labelH});
    if (onGeometryChanged)
        onGeometryChanged();
}

bool HdrActionButton::keyPress(const KeyEvent& event)
{
    auto keyEvent = event;
    if (event.key == key::Return || event.key == key::KeypadEnter)
        keyEvent.key = key::Space;
    return DialogButton::keyPress(keyEvent);
}
bool HdrActionButton::keyRelease(const KeyEvent& event)
{
    auto keyEvent = event;
    if (event.key == key::Return || event.key == key::KeypadEnter)
        keyEvent.key = key::Space;
    return DialogButton::keyRelease(keyEvent);
}

HdrWhiteEditor::HdrWhiteEditor()
{
    setLayoutHints({.fillWidth = true});
    m_editor = addChild<ColumnLayout>();
    m_editor->setSpacing(metrics::xs);
    auto* heading = m_editor->addChild<RowLayout>();
    heading->setSpacing(metrics::s);
    auto* title = heading->addChild<Label>(tr("SDR content brightness"));
    title->setWrap(true);
    title->setLayoutHints({.fillWidth = true});
    m_field = heading->addChild<TextField>();
    m_field->setName("display:hdr-white");
    m_field->setMaximumLength(3);
    m_field->setRightAligned(true);
    m_field->setTextMargins(6, 6);
    m_field->setLayoutHints({.preferredWidth = 58, .preferredHeight = 32});
    auto* unit = heading->addChild<SecondaryLabel>(tr("cd/m²"));
    unit->setLayoutHints({.horizontalAlignment = Alignment::End});
    m_slider = m_editor->addChild<Slider>();
    m_slider->setName("display:hdr-white-slider");
    m_slider->setLayoutHints({.fillWidth = true});
    m_slider->setRange(80, 400);
    m_slider->setStepSize(1);
    m_slider->setSnapMode(Slider::SnapMode::SnapAlways);
    auto* captions = m_editor->addChild<RowLayout>();
    captions->addChild<SecondaryLabel>("80");
    captions->addChild<View>()->setLayoutHints({.fillWidth = true});
    captions->addChild<SecondaryLabel>("400");
    m_preview = addChild<HdrActionButton>(tr("Preview"), true);
    m_preview->setName("display:hdr-preview-white");
}
bool HdrWhiteEditor::horizontal(double width) const
{
    return width >= editorBreakpoint && m_preview->isVisible();
}
SizeF HdrWhiteEditor::sizeHint() const
{
    constexpr double width = 520;
    return {width, heightForWidth(width)};
}
double HdrWhiteEditor::heightForWidth(double width) const
{
    const auto button = m_preview->sizeHint();
    if (!m_preview->isVisible())
        return m_editor->heightForWidth(width);
    if (horizontal(width))
        return std::max(button.height, m_editor->heightForWidth(std::max(0.0, width - button.width - metrics::l)));
    return m_editor->heightForWidth(width) + metrics::s + button.height;
}
void HdrWhiteEditor::layout()
{
    const double width = geometry().width;
    if (!m_preview->isVisible()) {
        m_editor->setGeometry({0, 0, width, m_editor->heightForWidth(width)});
        return;
    }
    const auto button = m_preview->sizeHint();
    const double buttonW = std::min(width, button.width);
    const double left = horizontal(width) ? std::max(0.0, width - buttonW - metrics::l) : width;
    const double h = m_editor->heightForWidth(left);
    m_editor->setGeometry({0, 0, left, h});
    m_preview->setGeometry({width - buttonW, horizontal(width) ? std::max(0.0, (h - button.height) / 2)
                                                               : h + metrics::s,
                            buttonW, button.height});
}
} // namespace settings
