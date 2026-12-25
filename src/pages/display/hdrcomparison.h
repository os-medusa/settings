// SPDX-License-Identifier: BSD-3-Clause
#pragma once

#include <string>
#include <functional>
#include "ui/image.h"
#include "ui/dialog_window.h"
#include "ui/view.h"

namespace cutefish::ui {
class Label;
class ColumnLayout;
class TextField;
class Slider;
class DialogButton;
}

namespace settings {

// The native page may draw an SDR source image in the left frame. There is
// deliberately no bitmap in the PQ frame: an SDR toolkit image cannot be HDR.
class HdrComparisonFrame final : public cutefish::ui::View
{
public:
    explicit HdrComparisonFrame(bool loadSdr);
    void setMessage(std::string text);
    void setNativePresented(bool presented);

protected:
    void layout() override;
    void paint(cutefish::ui::Painter& painter) override;

private:
    cutefish::ui::Image m_sdr;
    cutefish::ui::Label* m_message;
    bool m_nativePresented = false;
};

class HdrComparisonFrames final : public cutefish::ui::View
{
public:
    explicit HdrComparisonFrames(bool loadSdr);
    std::function<void()> onGeometryChanged;
    HdrComparisonFrame* sdrFrame() const { return m_sdr; }
    HdrComparisonFrame* hdrFrame() const { return m_hdr; }
    cutefish::ui::SizeF sizeHint() const override;
    double heightForWidth(double width) const override;

protected:
    void layout() override;

private:
    double frameWidth(double total) const;
    HdrComparisonFrame *m_sdr, *m_hdr;
    cutefish::ui::Label *m_sdrLabel, *m_hdrLabel;
};

// Local draft input: a native integer slider, a numeric text field, captions
// and one explicit preview button. No service sends or policy here.
// Keep the old Settings button's Return/Enter behavior in addition to the
// native dialog button's Space handling, while retaining its themed styling.
class HdrActionButton final : public cutefish::ui::DialogButton
{
public:
    using cutefish::ui::DialogButton::DialogButton;
protected:
    bool keyPress(const cutefish::ui::KeyEvent& event) override;
    bool keyRelease(const cutefish::ui::KeyEvent& event) override;
};

class HdrWhiteEditor final : public cutefish::ui::View
{
public:
    HdrWhiteEditor();
    cutefish::ui::TextField* field() const { return m_field; }
    cutefish::ui::Slider* slider() const { return m_slider; }
    cutefish::ui::DialogButton* preview() const { return m_preview; }
    cutefish::ui::SizeF sizeHint() const override;
    double heightForWidth(double width) const override;

protected:
    void layout() override;

private:
    bool horizontal(double width) const;
    cutefish::ui::ColumnLayout* m_editor;
    cutefish::ui::TextField* m_field;
    cutefish::ui::Slider* m_slider;
    cutefish::ui::DialogButton* m_preview;
};

} // namespace settings
