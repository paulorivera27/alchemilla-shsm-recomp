// SPDX-License-Identifier: GPL-3.0-or-later
#include "frost.hpp"

#include <RmlUi/Core/Context.h>
#include <RmlUi/Core/Core.h>
#include <RmlUi/Core/ElementDocument.h>
#include <RmlUi/Core/ElementInstancer.h>
#include <RmlUi/Core/ElementText.h>
#include <RmlUi/Core/Factory.h>
#include <RmlUi/Core/Mesh.h>
#include <RmlUi/Core/RenderManager.h>
#include <RmlUi/Core/SystemInterface.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <random>
#include <utility>

namespace launcher {

RMLUI_RTTI_Define(Frost)

namespace {

/** The times of the show in seconds: the frost grows, stays while the last texts change, and melts. */
constexpr float kGrowing = 2.4f;
constexpr float kMelting = 3.2f;
constexpr float kEnd = 4.8f;
/** The shortest time a crystal takes. */
constexpr float kFastest = 0.2f;
/** The first and the last text freeze at these times. */
constexpr float kFirstText = 0.7f;
constexpr float kLastText = 2.5f;
/** How long a text takes to fade out, and to come back. */
constexpr float kFade = 0.35f;
/** The crystals around the window. Their sizes are parts of its shorter side, so any window has as many needles. */
constexpr float kCrystals = 120;
constexpr float kNeedleLength = 1 / 55.0f;
constexpr float kNeedleWidth = 1 / 400.0f;
/** The needles that fit well into Aurora's vertex buffer of one frame, which ends the program when it overflows. */
constexpr std::size_t kMostNeedles = 40000;
constexpr int kDepth = 3;
constexpr float kPi = 3.14159265f;
/** The frost's colour, and how much it covers. */
constexpr float kRed = 0.80f;
constexpr float kGreen = 0.92f;
constexpr float kBlue = 1.0f;
constexpr float kNeedleCover = 0.62f;
constexpr float kHazeCover = 0.42f;
constexpr int kHazeRings = 12;

/** From 0 to 1 between two times, slow at both ends. */
float ease(float time, float begin, float end) {
    const float part = std::clamp((time - begin) / (end - begin), 0.0f, 1.0f);
    return part * part * (3 - 2 * part);
}

Rml::ColourbPremultiplied ice(float cover) {
    const auto level = [&](float part) { return static_cast<Rml::byte>(std::lround(part * cover * 255)); };
    return {level(kRed), level(kGreen), level(kBlue), level(1)};
}

/** Adds four corners, in order around the shape, as two triangles. */
void add_quad(Rml::Mesh& mesh, const Rml::Vector2f (&corners)[4], const Rml::ColourbPremultiplied (&colours)[4]) {
    const int first = static_cast<int>(mesh.vertices.size());
    for (int i = 0; i < 4; i++)
        mesh.vertices.push_back({corners[i], colours[i], {}});
    for (const int corner : {0, 1, 2, 0, 2, 3})
        mesh.indices.push_back(first + corner);
}

/** A line that is bright in the middle, soft at its sides and pointed at its end. */
void add_needle(Rml::Mesh& mesh, Rml::Vector2f from, Rml::Vector2f to, float width, float cover) {
    const Rml::Vector2f along = to - from;
    const float length = std::hypot(along.x, along.y);
    if (length < 0.1f)
        return;
    const Rml::Vector2f side(-along.y / length * width, along.x / length * width);
    const Rml::ColourbPremultiplied bright = ice(cover), clear = ice(0);
    add_quad(mesh, {from, to, to + side * 0.3f, from + side}, {bright, bright, clear, clear});
    add_quad(mesh, {from, to, to - side * 0.3f, from - side}, {bright, bright, clear, clear});
}

/** A white breath along the four edges that thins out towards this depth. */
void add_haze(Rml::Mesh& mesh, Rml::Vector2f size, float depth, float cover) {
    const auto corners = [&](int ring) {
        const float in = depth * static_cast<float>(ring) / kHazeRings;
        return std::array<Rml::Vector2f, 4>{
            {{in, in}, {size.x - in, in}, {size.x - in, size.y - in}, {in, size.y - in}}};
    };
    const auto colour = [&](int ring) {
        const float left = 1 - static_cast<float>(ring) / kHazeRings;
        return ice(cover * left * left);
    };
    for (int ring = 0; ring < kHazeRings; ring++) {
        const auto outer = corners(ring), inner = corners(ring + 1);
        const Rml::ColourbPremultiplied from = colour(ring), to = colour(ring + 1);
        for (int i = 0; i < 4; i++)
            add_quad(mesh, {outer[i], outer[(i + 1) % 4], inner[(i + 1) % 4], inner[i]}, {from, from, to, to});
    }
}

/** The random numbers of the crystals. */
float random(float low, float high) {
    static std::mt19937 s_engine{std::random_device{}()};
    return std::uniform_real_distribution<float>(low, high)(s_engine);
}

} // namespace

void Frost::add_tag() {
    static Rml::ElementInstancerGeneric<Frost> s_instancer;
    Rml::Factory::RegisterElementInstancer("frost", &s_instancer);
}

void Frost::start(std::function<void()> done) {
    finish_texts();
    m_done = std::move(done);
    GetOwnerDocument()->UpdateDocument();
    m_size = GetBox().GetSize();
    m_start = Rml::GetSystemInterface()->GetElapsedTime();
    grow_crystals();
    find_texts(GetOwnerDocument());
    GetContext()->RequestNextUpdate(0);
}

void Frost::grow_crystals() {
    m_needles.clear();
    const float around = 2 * (m_size.x + m_size.y);
    if (around <= 0)
        return;
    const float reach = std::min(m_size.x, m_size.y);
    for (float place = 0; place < around; place += random(0.6f, 1.4f) * around / kCrystals) {
        Rml::Vector2f from;
        float angle = 0;
        if (place < m_size.x)
            from = {place, 0}, angle = kPi / 2;
        else if (place < m_size.x + m_size.y)
            from = {m_size.x, place - m_size.x}, angle = kPi;
        else if (place < 2 * m_size.x + m_size.y)
            from = {place - m_size.x - m_size.y, m_size.y}, angle = -kPi / 2;
        else
            from = {0, place - 2 * m_size.x - m_size.y}, angle = 0;
        grow_needle(from, angle + random(-0.7f, 0.7f), reach * random(0.12f, 0.55f),
                    random(0.7f, 1.3f) * kNeedleWidth * reach, random(0, 0.5f), kDepth);
    }
}

/** A crystal: a stem that bends a little, with branches at 60 degrees, as ice has them. */
void Frost::grow_needle(Rml::Vector2f from, float angle, float length, float width, float begin, int depth) {
    const float shorter = std::min(m_size.x, m_size.y);
    const int pieces = std::max(2, static_cast<int>(length / (kNeedleLength * shorter)));
    const float step = length / static_cast<float>(pieces);
    const float duration = std::max(depth == kDepth ? kGrowing - begin : (kGrowing - begin) * 0.5f, kFastest);
    const float speed = duration / static_cast<float>(pieces);
    for (int i = 0; i < pieces && m_needles.size() < kMostNeedles; i++) {
        const float left = 1 - static_cast<float>(i) / static_cast<float>(pieces);
        const Rml::Vector2f to = from + Rml::Vector2f(std::cos(angle), std::sin(angle)) * step;
        const float start = begin + speed * static_cast<float>(i);
        m_needles.push_back({from, to, std::max(width * left, 0.35f * kNeedleWidth * shorter), start, start + speed});
        if (depth > 1 && i > 0)
            for (const float side : {-1.0f, 1.0f})
                if (random(0, 1) < 0.62f)
                    grow_needle(to, angle + side * kPi / 3, length * left * random(0.16f, 0.36f), width * 0.6f,
                                start + speed, depth - 1);
        from = to;
        angle += random(-0.09f, 0.09f);
    }
}

/** Notes the outermost elements that hold text, with the moment the frost gets there. */
void Frost::find_texts(Rml::Element* element) {
    if (element == this || !element->IsVisible())
        return;
    for (int i = 0; i < element->GetNumChildren(true); i++) {
        const auto* text = rmlui_dynamic_cast<const Rml::ElementText*>(element->GetChild(i));
        if (text && text->GetText().find_first_not_of(" \t\r\n") != Rml::String::npos) {
            const Rml::Vector2f middle = element->GetAbsoluteOffset() + element->GetBox().GetSize() * 0.5f;
            m_texts.push_back({element->GetObserverPtr(), kFirstText + (kLastText - kFirstText) * reach(middle)});
            return;
        }
    }
    for (int i = 0; i < element->GetNumChildren(); i++)
        find_texts(element->GetChild(i));
}

/** How far a point is from the nearest edge: 0 on it, 1 in the middle. */
float Frost::reach(Rml::Vector2f point) const {
    const float edge = std::min({point.x, point.y, m_size.x - point.x, m_size.y - point.y});
    return std::clamp(2 * edge / std::max(1.0f, std::min(m_size.x, m_size.y)), 0.0f, 1.0f);
}

void Frost::update_texts(float time) {
    for (Text& text : m_texts) {
        if (!text.element)
            continue;
        if (!text.frozen && time >= text.moment) {
            text.element->SetClass("frozen", true);
            text.frozen = true;
        }
        const float seen = text.frozen ? ease(time, text.moment, text.moment + 2 * kFade)
                                       : 1 - ease(time, text.moment - kFade, text.moment);
        text.element->SetProperty(Rml::PropertyId::Opacity, Rml::Property(seen, Rml::Unit::NUMBER));
    }
}

/** Hands the texts back to the style sheet and tells that they have changed. */
void Frost::finish_texts() {
    for (const Text& text : m_texts)
        if (text.element) {
            text.element->SetClass("frozen", false);
            text.element->RemoveProperty(Rml::PropertyId::Opacity);
        }
    m_texts.clear();
    if (const std::function<void()> done = std::exchange(m_done, {}))
        done();
}

void Frost::OnUpdate() {
    if (m_start < 0)
        return;
    const auto time = static_cast<float>(Rml::GetSystemInterface()->GetElapsedTime() - m_start);
    if (time < kLastText + 2 * kFade)
        update_texts(time);
    else if (m_done)
        finish_texts();
    if (time >= kEnd) {
        m_start = -1;
        m_needles.clear();
        return;
    }
    GetContext()->RequestNextUpdate(0);
}

void Frost::OnRender() {
    if (m_start < 0)
        return;
    const auto time = static_cast<float>(Rml::GetSystemInterface()->GetElapsedTime() - m_start);
    const float left = 1 - ease(time, kMelting, kEnd);
    Rml::Mesh mesh;
    mesh.vertices.reserve(m_needles.size() * 8);
    mesh.indices.reserve(m_needles.size() * 12);
    add_haze(mesh, m_size, std::min(m_size.x, m_size.y) * 0.5f * ease(time, 0, kGrowing), kHazeCover * left);
    for (const Needle& needle : m_needles) {
        const float grown = std::clamp((time - needle.begin) / (needle.end - needle.begin), 0.0f, 1.0f);
        if (grown > 0)
            add_needle(mesh, needle.from, needle.from + (needle.to - needle.from) * grown, needle.width,
                       kNeedleCover * left);
    }
    GetRenderManager()->MakeGeometry(std::move(mesh)).Render(GetAbsoluteOffset());
}

} // namespace launcher
