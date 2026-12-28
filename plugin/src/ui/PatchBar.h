#pragma once

#include <juce_gui_basics/juce_gui_basics.h>

#include "../PluginProcessor.h"
#include "Theme.h"

#include <functional>

namespace moder {

/** Header patch bar (after aptum's): "[INIT] [ < | CATEGORY · Name v | > ]". INIT loads the init patch (after a confirmation); click the name for a menu by
    category (plus Init, Save As, Show Patch Folder), or step through the patches with the arrows. Polls the processor's patch name, so a
    session or host program change shows up too. */
class PatchBar final : public juce::Component, public juce::SettableTooltipClient, private juce::Timer {
public:
    explicit PatchBar(ModerProcessor& p) : processor_(p) {
        setTooltip("Patches: click the name for the list by category and Save As; arrows step, INIT resets");
        startTimerHz(4);
    }

    // Called after a patch is loaded from the bar (the editor refreshes its panels).
    std::function<void()> onPatchLoaded;

    void paint(juce::Graphics& g) override {
        const auto initR = initArea().toFloat(), pill = pillArea().toFloat();
        const auto fillFor = [this](Zone z) { return hover_ == z ? theme::track : theme::well; };

        // INIT button
        g.setColour(fillFor(Zone::init));
        g.fillRoundedRectangle(initR, 8.0f);
        g.setColour(theme::panelBorder);
        g.drawRoundedRectangle(initR.reduced(0.5f), 8.0f, 1.0f);
        g.setColour(hover_ == Zone::init ? theme::textStrong : theme::textMuted);
        g.setFont(theme::font(10.5f, true).withExtraKerningFactor(0.15f));
        g.drawText("INIT", initR, juce::Justification::centred);

        // Segmented pill: < | name | >
        g.setColour(theme::well);
        g.fillRoundedRectangle(pill, 8.0f);
        {
            juce::Graphics::ScopedSaveState s(g);
            juce::Path clip;
            clip.addRoundedRectangle(pill, 8.0f);
            g.reduceClipRegion(clip);
            if (hover_ != Zone::none && hover_ != Zone::init) {
                g.setColour(theme::track);
                g.fillRect(zoneArea(hover_));
            }
        }
        g.setColour(theme::panelBorder);
        g.drawRoundedRectangle(pill.reduced(0.5f), 8.0f, 1.0f);
        for (auto x : {(float) prevArea().getRight(), (float) nextArea().getX()})
            g.drawVerticalLine((int) x, pill.getY() + 8.0f, pill.getBottom() - 8.0f);

        const auto chevron = [&](juce::Rectangle<float> r, bool left, bool on) {
            const auto c = r.getCentre();
            juce::Path p;
            const float d = left ? 2.5f : -2.5f;
            p.startNewSubPath(c.x + d, c.y - 5.0f);
            p.lineTo(c.x - d, c.y);
            p.lineTo(c.x + d, c.y + 5.0f);
            g.setColour(on ? theme::textStrong : theme::textMuted);
            g.strokePath(p, juce::PathStrokeType(1.6f, juce::PathStrokeType::curved, juce::PathStrokeType::rounded));
        };
        chevron(prevArea().toFloat(), true, hover_ == Zone::prev);
        chevron(nextArea().toFloat(), false, hover_ == Zone::next);

        auto r = nameArea().toFloat().reduced(12.0f, 0.0f);
        {   // dropdown caret
            const auto c = r.removeFromRight(10.0f).getCentre();
            juce::Path p;
            p.startNewSubPath(c.x - 3.5f, c.y - 1.5f);
            p.lineTo(c.x, c.y + 2.0f);
            p.lineTo(c.x + 3.5f, c.y - 1.5f);
            g.setColour(theme::textMuted);
            g.strokePath(p, juce::PathStrokeType(1.4f, juce::PathStrokeType::curved, juce::PathStrokeType::rounded));
            r.removeFromRight(6.0f);
        }
        const auto category = processor_.patchCategory().toUpperCase();
        if (category.isNotEmpty()) {
            g.setFont(theme::font(9.5f, true).withExtraKerningFactor(0.18f));
            const float w = juce::GlyphArrangement::getStringWidth(g.getCurrentFont(), category);
            g.setColour(theme::textMuted);
            g.drawText(category, r.removeFromLeft(w + 2.0f), juce::Justification::centredLeft);
            r.removeFromLeft(8.0f);
            g.setColour(theme::panelBorder.darker(0.15f));
            g.fillEllipse(r.getX() - 4.0f - 1.5f, r.getCentreY() - 1.5f, 3.0f, 3.0f);
            r.removeFromLeft(4.0f);
        }
        g.setColour(theme::textStrong);
        g.setFont(theme::font(14.0f, true));
        g.drawText(processor_.patchName(), r, juce::Justification::centredLeft, true);
    }

    void mouseMove(const juce::MouseEvent& e) override { setHover(zoneAt(e.getPosition())); }
    void mouseExit(const juce::MouseEvent&) override { setHover(Zone::none); }
    void mouseDown(const juce::MouseEvent& e) override {
        switch (zoneAt(e.getPosition())) {
            case Zone::init: confirmInit(); break;
            case Zone::prev: step(-1); break;
            case Zone::next: step(1); break;
            case Zone::name: showMenu(); break;
            case Zone::none: break;
        }
    }

private:
    enum class Zone { none, init, prev, name, next };
    static constexpr int kInitW = 46, kGap = 6, kArrowW = 30;

    juce::Rectangle<int> initArea() const { return getLocalBounds().removeFromLeft(kInitW); }
    juce::Rectangle<int> pillArea() const { return getLocalBounds().withTrimmedLeft(kInitW + kGap); }
    juce::Rectangle<int> prevArea() const { return pillArea().removeFromLeft(kArrowW); }
    juce::Rectangle<int> nextArea() const { return pillArea().removeFromRight(kArrowW); }
    juce::Rectangle<int> nameArea() const { return pillArea().reduced(kArrowW, 0); }
    juce::Rectangle<int> zoneArea(Zone z) const {
        switch (z) {
            case Zone::init: return initArea();
            case Zone::prev: return prevArea();
            case Zone::next: return nextArea();
            case Zone::name: return nameArea();
            default: return {};
        }
    }
    Zone zoneAt(juce::Point<int> p) const {
        for (auto z : {Zone::init, Zone::prev, Zone::next, Zone::name})
            if (zoneArea(z).contains(p))
                return z;
        return Zone::none;
    }
    void setHover(Zone z) {
        if (z != hover_) {
            hover_ = z;
            setMouseCursor(z == Zone::none ? juce::MouseCursor::NormalCursor : juce::MouseCursor::PointingHandCursor);
            repaint();
        }
    }

    void timerCallback() override {
        const auto shown = processor_.patchCategory() + "/" + processor_.patchName();
        if (shown != shown_) {
            shown_ = shown;
            repaint();
        }
    }

    void loaded() {
        repaint();
        if (onPatchLoaded)
            onPatchLoaded();
    }

    // Asks before resetting to the init patch, since that discards any unsaved edits.
    void confirmInit() {
        juce::AlertWindow::showOkCancelBox(
            juce::MessageBoxIconType::QuestionIcon, "Init Patch",
            "Reset to the init patch? Unsaved changes to the current patch will be lost.", "Init", "Cancel", this,
            juce::ModalCallbackFunction::create([safe = juce::Component::SafePointer<PatchBar>(this)](int result) {
                if (safe == nullptr || result == 0)
                    return;
                safe->processor_.loadInitPatch();
                safe->loaded();
            }));
    }

    void load(const juce::File& f) {
        if (processor_.loadPatch(f))
            loaded();
        else
            juce::AlertWindow::showMessageBoxAsync(juce::MessageBoxIconType::WarningIcon, "Patch",
                                                   "Could not read " + f.getFullPathName());
    }

    int currentIndex(const std::vector<ModerProcessor::PatchEntry>& all) const {
        for (size_t i = 0; i < all.size(); ++i)
            if (all[i].name == processor_.patchName() && all[i].category == processor_.patchCategory())
                return static_cast<int>(i);
        return -1;
    }

    void step(int delta) {
        const auto all = ModerProcessor::scanPatches();
        if (all.empty())
            return;
        const int at = currentIndex(all);
        const int n = static_cast<int>(all.size());
        const int next = at < 0 ? (delta > 0 ? 0 : n - 1) : ((at + delta) % n + n) % n;
        load(all[static_cast<size_t>(next)].file);
    }

    void showMenu() {
        const auto all = ModerProcessor::scanPatches();
        const int at = currentIndex(all);
        juce::PopupMenu menu;
        menu.addItem(1, "Init");
        menu.addSeparator();
        juce::String category;
        juce::PopupMenu sub;
        auto flush = [&] {
            if (sub.getNumItems() > 0)
                menu.addSubMenu(category.isEmpty() ? juce::String("(no category)") : category, sub, true, nullptr,
                                at >= 0 && all[static_cast<size_t>(at)].category == category);
            sub = {};
        };
        for (size_t i = 0; i < all.size(); ++i) {
            if (i == 0 || all[i].category != category) {
                flush();
                category = all[i].category;
            }
            sub.addItem(100 + static_cast<int>(i), all[i].name, true, static_cast<int>(i) == at);
        }
        flush();
        if (all.empty())
            menu.addItem(-1, "(no patches in " + ModerProcessor::patchRoot().getFullPathName() + ")", false);
        menu.addSeparator();
        menu.addItem(2, "Save As...");
        menu.addItem(3, "Show Patch Folder");
        menu.showMenuAsync(juce::PopupMenu::Options().withTargetComponent(this),
                           [this, all, safe = juce::Component::SafePointer<PatchBar>(this)](int id) {
                               if (safe == nullptr || id == 0)
                                   return;
                               if (id == 1) {
                                   confirmInit();
                               } else if (id == 2) {
                                   saveAs();
                               } else if (id == 3) {
                                   auto root = ModerProcessor::patchRoot();
                                   root.createDirectory();
                                   root.revealToUser();
                               } else if (id >= 100 && id - 100 < static_cast<int>(all.size())) {
                                   load(all[static_cast<size_t>(id - 100)].file);
                               }
                           });
    }

    void saveAs() {
        auto* w = new juce::AlertWindow("Save Patch", "Saved to " + ModerProcessor::patchRoot().getFullPathName(),
                                        juce::MessageBoxIconType::NoIcon);
        const auto name = processor_.patchName();
        w->addTextEditor("name", name == "Init" ? juce::String("New Patch") : name, "Name");
        w->addTextEditor("category", "User", "Category");
        w->addButton("Save", 1, juce::KeyPress(juce::KeyPress::returnKey));
        w->addButton("Cancel", 0, juce::KeyPress(juce::KeyPress::escapeKey));
        w->enterModalState(true, juce::ModalCallbackFunction::create([this, w, safe = juce::Component::SafePointer<PatchBar>(this)](int result) {
            if (safe == nullptr || result != 1)
                return;
            const auto clean = [](juce::String s) { return juce::File::createLegalFileName(s.trim()); };
            const auto n = clean(w->getTextEditorContents("name"));
            const auto c = clean(w->getTextEditorContents("category"));
            if (n.isEmpty())
                return;
            const auto file = ModerProcessor::patchRoot().getChildFile(c.isEmpty() ? "User" : c)
                                  .getChildFile(n + ModerProcessor::kPatchExtension);
            if (!processor_.savePatch(file, n, c.isEmpty() ? "User" : c))
                juce::AlertWindow::showMessageBoxAsync(juce::MessageBoxIconType::WarningIcon, "Save Patch",
                                                       "Could not write " + file.getFullPathName());
            repaint();
        }), true);
    }

    ModerProcessor& processor_;
    juce::String shown_;
    Zone hover_ = Zone::none;
};

} // namespace moder
