// SPDX-License-Identifier: GPL-3.0-or-later
/** @file Frost that grows over the pages and freezes their texts, which thaw in another font. */
#pragma once

#include <RmlUi/Core/Element.h>
#include <RmlUi/Core/Geometry.h>
#include <RmlUi/Core/ObserverPtr.h>

#include <functional>
#include <string>
#include <vector>

namespace launcher {

/** The element <frost>: nothing until start(). It covers its whole box and takes no part in the input. */
class Frost : public Rml::Element {
  public:
    RMLUI_RTTI_DeclareWithParent(Frost, Rml::Element)

    explicit Frost(const Rml::String& tag) : Rml::Element(tag) {}

    /** Makes the tag known; once, before a document with it is loaded. */
    static void add_tag();

    /**
     * Grows frost from the edges. Each text of the document gets the class "frozen" when the frost reaches it, faded
     * out and in again around that moment. done is called when the last text has changed; then the frost melts.
     */
    void start(std::function<void()> done);

    /** True from start() until the frost has melted. */
    bool active() const { return m_start >= 0; }

  protected:
    void OnUpdate() override;
    void OnRender() override;

  private:
    /** A straight piece of a crystal; it grows from one end to the other between the two times. */
    struct Needle {
        Rml::Vector2f from;
        Rml::Vector2f to;
        float width = 0;
        float begin = 0;
        float end = 0;
    };
    /** A text and the moment it freezes. */
    struct Text {
        Rml::ObserverPtr<Rml::Element> element;
        float moment = 0;
        bool frozen = false;
    };

    void grow_crystals();
    void grow_needle(Rml::Vector2f from, float angle, float length, float width, float begin, int depth);
    void find_texts(Rml::Element* element);
    float reach(Rml::Vector2f point) const;
    void update_texts(float time);
    void finish_texts();

    std::vector<Needle> m_needles;
    std::vector<Text> m_texts;
    std::function<void()> m_done;
    Rml::Vector2f m_size;
    double m_start = -1;
};

} // namespace launcher
