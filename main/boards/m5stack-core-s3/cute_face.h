// The face drawn on the robot's screen: 21 emotions plus listening, speaking, petting and the task
// panel moods. Port of tools/stackchan/face/face_demo_cute.html. Pure logic: it draws through a
// Painter, so the board draws with LVGL and the host tests and preview draw without it.
#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstring>

namespace cute_face {

struct Color {
    uint8_t r, g, b;
};
constexpr Color kBlack{0x00, 0x00, 0x00};
constexpr Color kWhite{0xFF, 0xFD, 0xF9};
constexpr Color kPure{0xFF, 0xFF, 0xFF};
constexpr Color kIris{0x1A, 0x15, 0x22};
constexpr Color kPink{0xF4, 0x79, 0xA8};
constexpr Color kPinkLight{0xFF, 0xB6, 0xD2};
constexpr Color kYellow{0xFF, 0xD6, 0x6B};
constexpr Color kMint{0x8E, 0xE2, 0xB0};
constexpr Color kSky{0x8F, 0xD3, 0xFF};
constexpr Color kTongueLine{0xC9, 0x50, 0x7E};

// The screen is black and blending is slow on the robot, so see-through shapes are drawn opaque in
// the colour they would end up as: Mix(top, under, a) is top at opacity a over under.
inline Color Mix(Color top, Color under, float a) {
    a = a < 0 ? 0 : a > 1 ? 1 : a;
    auto ch = [a](uint8_t t, uint8_t u) { return (uint8_t)(u + (t - u) * a + 0.5f); };
    return {ch(top.r, under.r), ch(top.g, under.g), ch(top.b, under.b)};
}
inline Color Fade(Color c, float a) { return Mix(c, Color{0, 0, 0}, a); }

// Angles are degrees, clockwise from 3 o'clock (screen y points down), drawn from a0 to a1.
// Arcs and lines have round ends. r of an arc is the centre of the stroke. Alpha is 0..1; the face
// itself only passes 1 (see Mix).
class Painter {
public:
    virtual ~Painter() = default;
    virtual void Clear(Color c) = 0;
    virtual void Circle(float x, float y, float r, Color c, float a) = 0;
    virtual void RoundRect(float x, float y, float w, float h, float r, Color c, float a) = 0;
    virtual void Arc(float x, float y, float r, float a0, float a1, float w, Color c, float a) = 0;
    virtual void Line(float x1, float y1, float x2, float y2, float w, Color c, float a) = 0;
    virtual void Triangle(float x0, float y0, float x1, float y1, float x2, float y2, Color c, float a) = 0;
};

// The emotions the Xiaozhi server sends, in the order of its emotion list.
enum class Emotion : uint8_t {
    Neutral, Happy, Laughing, Funny, Sad, Crying, Angry, Loving, Embarrassed, Surprised, Shocked,
    Thinking, Winking, Cool, Relaxed, Delicious, Kissy, Confident, Sleepy, Silly, Confused, kCount
};

inline const char* const* EmotionNames() {
    static const char* const names[] = {
        "neutral", "happy", "laughing", "funny", "sad", "crying", "angry", "loving", "embarrassed",
        "surprised", "shocked", "thinking", "winking", "cool", "relaxed", "delicious", "kissy",
        "confident", "sleepy", "silly", "confused"};
    static_assert(sizeof(names) / sizeof(names[0]) == (size_t)Emotion::kCount, "one name per emotion");
    return names;
}

inline Emotion EmotionFromName(const char* name) {
    if (!name) return Emotion::Neutral;
    for (int i = 0; i < (int)Emotion::kCount; i++)
        if (!strcmp(name, EmotionNames()[i])) return (Emotion)i;
    return Emotion::Neutral;
}

enum class Mode : uint8_t { Idle, Listen, Speak };

enum class Eye : uint8_t { Normal, Small, Happy, Wink, Calm, Squeeze, Heart, Star, Tiny, Shades };
enum class Brow : uint8_t { None, Sad, Angry, Shy, Confused };
enum class Mouth : uint8_t { Cat, CatSmall, D, Big, Frown, Pout, Wobble, O, Tall, Think, Smirk, Smile, Tongue, Kiss, Wave, Sleepy };
enum class Extra : uint8_t { None, Waves, Dots, Zzz, Hearts, Sparkles, Sparkle1, Puff, Bang, Question, MiniHeart, Tears };

// How one face looks. A fixed gaze holds the eyes still; otherwise they wander.
struct Recipe {
    Eye left = Eye::Normal, right = Eye::Normal;
    Mouth mouth = Mouth::Cat;
    Brow brow = Brow::None;
    Extra extra = Extra::None;
    float blush = 0.38f;
    bool fixed_gaze = false;
    float gx = 0, gy = 0;
    bool has_tilt = false;
    float tilt = 0;
    float lid = 0;
    float eye_h = 44, eye_w = 36;
    float bounce = 0;
    bool slow = false;
    bool pet = false;

    constexpr Recipe Eyes(Eye l, Eye r) const { Recipe o = *this; o.left = l; o.right = r; return o; }
    constexpr Recipe Eyes(Eye e) const { return Eyes(e, e); }
    constexpr Recipe M(Mouth m) const { Recipe o = *this; o.mouth = m; return o; }
    constexpr Recipe B(Brow b) const { Recipe o = *this; o.brow = b; return o; }
    constexpr Recipe X(Extra x) const { Recipe o = *this; o.extra = x; return o; }
    constexpr Recipe Blush(float v) const { Recipe o = *this; o.blush = v; return o; }
    constexpr Recipe Gaze(float x, float y) const { Recipe o = *this; o.fixed_gaze = true; o.gx = x; o.gy = y; return o; }
    constexpr Recipe Tilt(float t) const { Recipe o = *this; o.has_tilt = true; o.tilt = t; return o; }
    constexpr Recipe Lid(float v) const { Recipe o = *this; o.lid = v; return o; }
    constexpr Recipe Size(float h, float w) const { Recipe o = *this; o.eye_h = h; o.eye_w = w; return o; }
    constexpr Recipe Bounce(float v) const { Recipe o = *this; o.bounce = v; return o; }
    constexpr Recipe Slow() const { Recipe o = *this; o.slow = true; return o; }
    constexpr Recipe Pet() const { Recipe o = *this; o.pet = true; return o; }
};

inline const Recipe& RecipeFor(Emotion e) {
    constexpr Recipe R{};
    static const Recipe table[] = {
        R,                                                                                   // neutral
        R.Eyes(Eye::Happy).M(Mouth::D).Blush(.62f),                                          // happy
        R.Eyes(Eye::Happy).M(Mouth::Big).Blush(.72f).Bounce(1),                              // laughing
        R.Eyes(Eye::Squeeze).M(Mouth::D).Blush(.58f).Bounce(.6f),                            // funny
        R.B(Brow::Sad).M(Mouth::Frown).Gaze(0, .45f).Blush(.2f),                             // sad
        R.B(Brow::Sad).M(Mouth::Wobble).Gaze(0, .35f).Blush(.3f).X(Extra::Tears),            // crying
        R.B(Brow::Angry).M(Mouth::Pout).Gaze(-.15f, -.1f).Tilt(.45f).Blush(.66f).Size(38, 34).X(Extra::Puff),  // angry
        R.Eyes(Eye::Heart).Blush(.72f).X(Extra::Hearts),                                     // loving
        R.B(Brow::Shy).M(Mouth::CatSmall).Gaze(.58f, .28f).Tilt(-.85f).Blush(.9f).Size(40, 35),  // embarrassed
        R.Eyes(Eye::Star).M(Mouth::O).Gaze(0, -.08f).Blush(.6f).Size(48, 39).X(Extra::Sparkles),  // surprised
        R.Eyes(Eye::Tiny).M(Mouth::Tall).Gaze(0, 0).Blush(.12f).Size(50, 38).X(Extra::Bang),  // shocked
        R.M(Mouth::Think).Gaze(.68f, -.75f).Tilt(.65f).Blush(.32f).Size(42, 35).X(Extra::Dots),  // thinking
        R.Eyes(Eye::Wink, Eye::Normal).Blush(.55f).X(Extra::MiniHeart),                      // winking
        R.Eyes(Eye::Shades).M(Mouth::Smirk).Blush(.2f),                                      // cool
        R.Eyes(Eye::Calm).M(Mouth::Smile).Blush(.42f).Slow(),                                // relaxed
        R.Eyes(Eye::Happy).M(Mouth::Tongue).Blush(.6f),                                      // delicious
        R.Eyes(Eye::Wink, Eye::Normal).M(Mouth::Kiss).Blush(.72f).X(Extra::MiniHeart),       // kissy
        R.Lid(.42f).M(Mouth::Smirk).Tilt(.35f).Blush(.35f).X(Extra::Sparkle1),               // confident
        R.Lid(.65f).M(Mouth::Sleepy).Gaze(0, .38f).Tilt(-.25f).Blush(.3f).X(Extra::Zzz).Slow(),  // sleepy
        R.Eyes(Eye::Normal, Eye::Small).M(Mouth::Tongue).Tilt(.5f).Blush(.5f),               // silly
        R.Eyes(Eye::Normal, Eye::Small).B(Brow::Confused).M(Mouth::Wave).Tilt(-.5f).Blush(.3f).X(Extra::Question),  // confused
    };
    static_assert(sizeof(table) / sizeof(table[0]) == (size_t)Emotion::kCount, "one recipe per emotion");
    return table[(int)e < (int)Emotion::kCount ? (int)e : 0];
}

inline const Recipe& ListenRecipe() {
    static const Recipe r = Recipe{}.M(Mouth::CatSmall).Gaze(0, -.12f).Tilt(-.35f).Blush(.42f).Size(48, 38).X(Extra::Waves);
    return r;
}
inline const Recipe& PetRecipe() {
    static const Recipe r = Recipe{}.Eyes(Eye::Happy).M(Mouth::D).Gaze(0, 0).Blush(.8f).X(Extra::Hearts).Pet();
    return r;
}

// Places on the 320x240 screen. The flower clip stays below the status bar (about 30 px tall).
constexpr float kFlowerX = 262, kFlowerY = 52;
constexpr uint32_t kPetMs = 3000;

class Face {
public:
    using Rand = int (*)();
    explicit Face(Rand rnd = &std::rand) : rand_(rnd) {}

    void SetEmotion(Emotion e) {
        if (e == emotion_) return;
        emotion_ = e;
        wink_until_ = 0;
        Retarget();
    }
    Emotion emotion() const { return emotion_; }
    void SetMode(Mode m) {
        if (m == mode_) return;
        mode_ = m;
        Retarget();
    }
    Mode mode() const { return mode_; }
    // While the task panel shows, its mood replaces the emotion. 0 = none.
    void SetOverride(bool on, Emotion e) { override_on_ = on; override_ = e; }
    void Pet(uint32_t now_ms) { pet_until_ = now_ms + kPetMs; }
    bool Petting(uint32_t now_ms) const { return (int32_t)(pet_until_ - now_ms) > 0; }
    // 0..1 loudness of what is playing right now; only used while speaking.
    void SetMouthLevel(float level) { level_ = std::max(0.0f, std::min(1.2f, level)); }

    const Recipe& Current(uint32_t now_ms) const {
        if (Petting(now_ms)) return PetRecipe();
        if (override_on_) return RecipeFor(override_);
        if (mode_ == Mode::Listen) return ListenRecipe();
        return RecipeFor(emotion_);
    }

    // Advance by one frame. dt_ms is the time since the previous frame.
    void Tick(uint32_t now_ms, uint32_t dt_ms) {
        now_ = now_ms;
        const Recipe& r = Current(now_ms);
        const float k = std::min(2.0f, dt_ms / 50.0f);
        // Whole-pixel steps: a face at rest then repeats frames, which the robot need not redraw.
        breath_ = std::round(std::sin(now_ms / (r.slow ? 1150.0f : 660.0f)) * (r.slow ? 2.6f : 2.0f));
        if (r.extra == Extra::Dots) think_ms_ += dt_ms;

        // Gaze.
        if (r.pet) {
            tgx_ = 0; tgy_ = 0; ttilt_ = std::sin(now_ms / 360.0f) * .75f;
        } else if (r.fixed_gaze) {
            tgx_ = r.gx; tgy_ = r.gy; ttilt_ = r.has_tilt ? r.tilt : 0;
        } else if (mode_ == Mode::Speak) {
            tgx_ = std::sin(now_ms / 1600.0f) * .18f;
            tgy_ = std::sin(now_ms / 2200.0f) * .1f;
            ttilt_ = (r.has_tilt ? r.tilt : 0) + std::sin(now_ms / 1900.0f) * .25f;
        } else {
            Wander(emotion_ == Emotion::Neutral && !override_on_);
            if (r.has_tilt) ttilt_ = r.tilt;
        }

        gx_ = Ease(gx_, tgx_, .36f * k);
        gy_ = Ease(gy_, tgy_, .36f * k);
        tilt_ = Ease(tilt_, ttilt_, .22f * k);
        lid_ = Ease(lid_, r.lid, .18f * k);
        blush_ = Ease(blush_, r.blush, .22f * k);
        eye_h_ = Ease(eye_h_, r.eye_h, .3f * k);
        eye_w_ = Ease(eye_w_, r.eye_w, .3f * k);

        // Blink with a little squash and overshoot. Closed eyes do not blink.
        const bool can_blink = !(r.left == r.right && (r.left == Eye::Happy || r.left == Eye::Squeeze ||
                                 r.left == Eye::Calm || r.left == Eye::Shades || r.left == Eye::Heart));
        if (blink_phase_ < 0 && Due(next_blink_) && can_blink && Due(wink_until_)) blink_phase_ = 0;
        if (blink_phase_ >= 0) {
            static const float seq[] = {.72f, .32f, .06f, 0, .1f, .45f, .86f, 1.06f, 1.0f};
            blink_phase_ += k;
            const int i = (int)blink_phase_;
            if (i >= (int)(sizeof(seq) / sizeof(seq[0]))) {
                blink_ = 1; blink_phase_ = -1;
                if (double_) { double_ = false; next_blink_ = now_ms + 110; }
                else ScheduleBlink();
            } else {
                blink_ = seq[i];
            }
        }

        // Mouth: follows the sound while speaking, opening fast and closing slower.
        const float target = mode_ == Mode::Speak && !r.pet ? level_ : 0;
        mouth_ = Ease(mouth_, target, (target > mouth_ ? .62f : .28f) * k);
        flower_pop_ = Ease(flower_pop_, (r.pet || r.extra == Extra::Hearts || r.extra == Extra::Sparkles || level_ > .45f) ? 1 : 0, .25f * k);
    }

    void Draw(Painter& p) const {
        const Recipe& r = Current(now_);
        p.Clear(kBlack);
        const float bob = mode_ == Mode::Speak && !r.pet ? -level_ * 2.6f
                        : r.pet ? std::sin(now_ / 240.0f) * 1.8f
                        : r.bounce > 0 ? std::fabs(std::sin(now_ / 110.0f)) * -2.5f * r.bounce : 0;
        const float base_y = 110 + breath_ + bob;

        // Blush: a soft pill, with two short strokes when it is strong.
        const bool big = r.pet || (&r == &RecipeFor(Emotion::Embarrassed));
        const float bw = big ? 38 : 32, bh = big ? 18 : 15;
        for (int side = -1; side <= 1; side += 2) {
            const float bx = 160 + side * 84 + gx_ * 4, by = 151 + breath_ * .9f + tilt_ * side * -2;
            const Color pill = Fade(kPink, blush_);
            p.RoundRect(bx - bw / 2, by - bh / 2, bw, bh, bh / 2, pill, 1);
            if (blush_ > .32f) {
                const Color stroke = Mix(kPinkLight, pill, Clamp((blush_ - .22f) * .9f, 0, .78f));
                p.Line(bx - 7, by + 3, bx - 2, by - 4, 2.2f, stroke, 1);
                p.Line(bx + 2, by + 3, bx + 7, by - 4, 2.2f, stroke, 1);
            }
        }

        float ex[2], ey[2];
        for (int i = 0; i < 2; i++) {
            const int side = i == 0 ? -1 : 1;
            ex[i] = 160 + side * 66 + gx_ * 10;
            ey[i] = base_y + gy_ * 7 + tilt_ * side * -5.5f;
            DrawEye(p, r, side, ex[i], ey[i]);
            if (r.brow != Brow::None) DrawBrow(p, r, side, ex[i], ey[i] - eye_h_ / 2);
        }
        DrawMouth(p, r, 160 + gx_ * 4, 173 + breath_ * .8f + bob * .5f);
        DrawExtra(p, r, ex, ey);
        DrawFlower(p);
    }

    // For tests.
    float gaze_x() const { return gx_; }
    float mouth() const { return mouth_; }
    float blink() const { return blink_; }

private:
    // Moves a toward b; snaps when within a hair so a settled face stops changing.
    static float Ease(float a, float b, float k) {
        const float v = a + (b - a) * std::min(1.0f, k);
        return std::fabs(v - b) < 0.01f ? b : v;
    }
    static float Clamp(float v, float lo, float hi) { return std::max(lo, std::min(hi, v)); }
    float Rnd(float lo, float hi) const { return lo + (rand_() % 10001) / 10000.0f * (hi - lo); }
    bool Due(uint32_t at) const { return (int32_t)(now_ - at) >= 0; }
    void ScheduleBlink() { next_blink_ = now_ + (uint32_t)Rnd(2200, 4800); double_ = Rnd(0, 1) < .26f; }
    void Retarget() { tgx_ = 0; tgy_ = 0; ttilt_ = 0; next_glance_ = now_ + 600; }

    void Wander(bool allow_wink) {
        if (!Due(next_glance_)) return;
        float x, y;
        int tries = 0;
        do { x = Rnd(-1, 1); y = Rnd(-.65f, .55f); } while (std::hypot(x - tgx_, y - tgy_) < .65f && ++tries < 8);
        const float pick = Rnd(0, 1);
        if (pick < .28f) { x *= .18f; y *= .18f; }
        else if (allow_wink && pick < .4f) { wink_side_ = Rnd(0, 1) < .5f ? -1 : 1; wink_until_ = now_ + 460; x *= .2f; y = 0; }
        tgx_ = x; tgy_ = y;
        ttilt_ = Rnd(0, 1) < .22f ? (x < 0 ? -1.0f : 1.0f) : 0;
        next_glance_ = now_ + (uint32_t)Rnd(800, 1900);
    }

    Eye KindFor(const Recipe& r, int side) const {
        if (!Due(wink_until_) && wink_side_ == side && r.left == r.right && r.left == Eye::Normal) return Eye::Wink;
        return side < 0 ? r.left : r.right;
    }

    void DrawEye(Painter& p, const Recipe& r, int side, float ex, float ey) const {
        const Eye kind = KindFor(r, side);
        if (kind == Eye::Happy || kind == Eye::Wink) {  // ^ with a tiny outer lash.
            p.Arc(ex, ey + 10, 17, 205, 335, 6.5f, kWhite, 1);
            p.Line(ex + side * 15, ey + 2, ex + side * 20, ey - 2, 3.2f, kWhite, 1);
            return;
        }
        if (kind == Eye::Calm) { p.Arc(ex, ey - 8, 15, 25, 155, 5.5f, kWhite, 1); return; }
        if (kind == Eye::Squeeze) {  // > <
            const float d = -side;
            p.Line(ex - d * 9, ey - 9, ex + d * 8, ey, 5, kWhite, 1);
            p.Line(ex + d * 8, ey, ex - d * 9, ey + 9, 5, kWhite, 1);
            return;
        }
        if (kind == Eye::Heart) {
            const float s = 14 + std::sin(now_ / 180.0f) * 1.2f;
            Heart(p, ex, ey - 7, s, kPink, 1);
            p.Circle(ex - s * .55f, ey - 9, 2.6f, Mix(kPure, kPink, .9f), 1);
            return;
        }
        if (kind == Eye::Shades) return;  // Drawn for both eyes in DrawExtra.

        const float scale = kind == Eye::Small ? .7f : 1;
        const float full_h = eye_h_ * scale, w = eye_w_ * scale + (1 - std::min(1.0f, blink_)) * 6;
        const float h = std::max(5.0f, full_h * blink_ * (1 - lid_ * .78f));
        const float bottom = ey + full_h / 2;
        if (h <= 7) {  // Closed mid-blink: a plain line, not a smile.
            const float yc = lid_ > .05f ? bottom - 3 : ey;
            p.Line(ex - w / 2 + 5, yc, ex + w / 2 - 5, yc, 5, kWhite, 1);
            return;
        }
        const float y = lid_ > .05f ? bottom - h : ey - h / 2;
        if (lid_ < .45f && kind != Eye::Tiny) {
            const float lx = ex + side * (w / 2 - 2), ly = y + 9;
            p.Line(lx, ly, lx + side * 5.5f, ly - 3.5f, 3.2f, Fade(kWhite, .92f), 1);
        }
        p.RoundRect(ex - w / 2, y, w, h, std::min({w / 2, h / 2, 18.0f}), kWhite, 1);
        if (lid_ > .3f) p.Line(ex - w / 2 + 2, y + 1, ex + w / 2 - 2, y + 1, 4, kWhite, 1);
        if (h <= 15) return;

        if (kind == Eye::Tiny) {
            p.Circle(ex + gx_ * 6, ey + gy_ * 6, 4.5f, kIris, 1);
            p.Circle(ex + gx_ * 6 + 1.5f, ey + gy_ * 6 - 1.5f, 1.3f, kPure, 1);
            return;
        }
        const float iw = std::min(w - 8, 26.0f), ih = std::min(h - 7, 33.0f);
        const float ix = ex + gx_ * ((w - iw) / 2 - 1.5f);
        const float iy = (y + h / 2) + gy_ * std::max(0.0f, (h - ih) / 2 - 1.5f);
        p.RoundRect(ix - iw / 2, iy - ih / 2, iw, ih, std::min({iw / 2, ih / 2, 13.0f}), kIris, 1);
        if (ih > 18) p.RoundRect(ix - iw * .32f, iy + ih / 2 - 7, iw * .64f, 4.2f, 2.2f, Mix(kind == Eye::Star ? kYellow : kPink, kIris, .85f), 1);
        p.Circle(ix - iw * .22f, iy - ih * .22f, std::min(5.2f, ih * .18f), kPure, 1);
        p.Circle(ix + iw * .24f, iy + ih * .12f, std::min(2.3f, ih * .08f), Mix(kPure, kIris, .9f), 1);
        if (kind == Eye::Star) Sparkle(p, ix + iw * .06f, iy - ih * .02f, 7.5f, kYellow, 1);
    }

    void DrawBrow(Painter& p, const Recipe& r, int side, float ex, float top) const {
        const float inner = ex - side * 12, outer = ex + side * 12;
        switch (r.brow) {
            case Brow::Sad: p.Line(inner, top - 15, outer, top - 8, 3.6f, kWhite, 1); break;
            case Brow::Angry: p.Line(inner, top - 6, outer, top - 13, 3.8f, kWhite, 1); break;
            case Brow::Shy: p.Line(inner, top - 11, outer, top - 6, 3.2f, Fade(kWhite, .85f), 1); break;
            case Brow::Confused: if (side > 0) p.Arc(ex, top - 4, 13, 220, 320, 3.4f, kWhite, 1); break;
            default: break;
        }
    }

    void DrawMouth(Painter& p, const Recipe& r, float mx, float my) const {
        if (mouth_ > .07f) {  // Talking.
            const float m = std::min(1.2f, mouth_);
            const float mw = 30 + m * 6, mh = 5 + m * 26;
            p.RoundRect(mx - mw / 2, my - mh / 2, mw, mh, 13, kWhite, 1);
            if (mh > 14) p.RoundRect(mx - mw / 2 + 3.5f, my - mh / 2 + 3, mw - 7, mh - 6, 10, kIris, 1);
            if (mh > 18) p.RoundRect(mx - std::min(9.0f, mw / 2 - 5), my + mh / 2 - 11, std::min(18.0f, mw - 10), 7.5f, 4, kPink, 1);
            return;
        }
        switch (r.mouth) {
            case Mouth::Cat:
            case Mouth::CatSmall: {
                const float rm = r.mouth == Mouth::CatSmall ? 6.5f : 8;
                p.Arc(mx - rm + 1, my - 4, rm, 20, 165, 3.6f, kWhite, 1);
                p.Arc(mx + rm - 1, my - 4, rm, 15, 160, 3.6f, kWhite, 1);
                break;
            }
            case Mouth::D:
            case Mouth::Big: {
                const float s = r.mouth == Mouth::Big ? 1.45f : 1;
                const float bw = 28 * s, bh = 18 * s + (r.bounce > 0 ? std::sin(now_ / 110.0f) * 2 : 0);
                p.RoundRect(mx - bw / 2, my - 8, bw, bh, 10 * s, kWhite, 1);
                p.RoundRect(mx - bw / 2 + 3, my - 5, bw - 6, bh - 6, 7 * s, kIris, 1);
                p.RoundRect(mx - bw / 4, my - 8 + bh - 9 * s, bw / 2, 6 * s, 3 * s, kPink, 1);
                p.RoundRect(mx - bw / 2 - 1, my - 11, bw + 2, 6, 2, kBlack, 1);
                p.Line(mx - bw / 2 + 2, my - 5, mx + bw / 2 - 2, my - 5, 3, kWhite, 1);
                break;
            }
            case Mouth::Frown: p.Arc(mx, my + 10, 10, 220, 320, 3.6f, kWhite, 1); break;
            case Mouth::Pout:
                p.Arc(mx, my + 8, 9, 215, 325, 3.8f, kWhite, 1);
                p.Circle(mx + 12, my + 2, 2.2f, Fade(kWhite, .7f), 1);
                break;
            case Mouth::Wobble: {
                const float y = my + 2;
                p.Line(mx - 12, y, mx - 6, y - 4, 3.4f, kWhite, 1);
                p.Line(mx - 6, y - 4, mx, y, 3.4f, kWhite, 1);
                p.Line(mx, y, mx + 6, y - 4, 3.4f, kWhite, 1);
                p.Line(mx + 6, y - 4, mx + 12, y, 3.4f, kWhite, 1);
                break;
            }
            case Mouth::O: p.Circle(mx, my, 8, kWhite, 1); p.Circle(mx, my, 4.6f, kIris, 1); break;
            case Mouth::Tall:
                p.RoundRect(mx - 9, my - 14, 18, 28, 9, kWhite, 1);
                p.RoundRect(mx - 5.5f, my - 10, 11, 20, 6, kIris, 1);
                break;
            case Mouth::Think: p.Arc(mx + 4, my + 4, 9, 215, 320, 3.8f, kWhite, 1); break;
            case Mouth::Smirk:
                p.Line(mx - 11, my, mx + 6, my - 1, 3.6f, kWhite, 1);
                p.Arc(mx + 6, my - 6, 5, 20, 100, 3.6f, kWhite, 1);
                break;
            case Mouth::Smile: p.Arc(mx, my - 9, 12, 35, 145, 3.8f, kWhite, 1); break;
            case Mouth::Tongue:
                p.Arc(mx, my - 9, 12, 35, 145, 3.8f, kWhite, 1);
                p.RoundRect(mx + 1, my + 1, 11, 11, 5.5f, kPink, 1);
                p.Line(mx + 6.5f, my + 3, mx + 6.5f, my + 8, 1.6f, kTongueLine, 1);
                break;
            case Mouth::Kiss:
                p.Arc(mx + 1, my - 4, 4.5f, 260, 100, 3.4f, kWhite, 1);
                p.Arc(mx + 1, my + 4, 4.5f, 260, 100, 3.4f, kWhite, 1);
                break;
            case Mouth::Wave:
                p.Line(mx - 12, my, mx - 4, my - 3, 3.4f, kWhite, 1);
                p.Line(mx - 4, my - 3, mx + 4, my + 1, 3.4f, kWhite, 1);
                p.Line(mx + 4, my + 1, mx + 12, my - 2, 3.4f, kWhite, 1);
                break;
            case Mouth::Sleepy: p.Circle(mx, my + 1, 5, kWhite, 1); p.Circle(mx, my + 1, 2.2f, Mix(kPink, kWhite, .75f), 1); break;
        }
    }

    // Decorations sit left of the face or below the flower clip, never on it.
    void DrawExtra(Painter& p, const Recipe& r, const float* ex, const float* ey) const {
        const float t = (float)now_;
        auto phase = [&](float period, float offset = 0) { return std::fmod(t + offset, period) / period; };
        switch (r.extra) {
            case Extra::Waves: {
                const float lv = .38f + .34f * std::sin(t / 240) + .2f * std::sin(t / 95);
                for (int i = 0; i < 3; i++) p.Arc(284, 112, 11 + i * 9, 322, 38, 3.2f, Fade(kPinkLight, Clamp(lv * 1.6f - i * .28f, .15f, 1)), 1);
                break;
            }
            case Extra::Dots:
                for (int i = 0; i < 3; i++) {
                    const bool on = (int)(think_ms_ / 300) % 4 > i;
                    p.Circle(256 + i * 14, 84 + breath_, 4.5f, on ? kPinkLight : Fade(kWhite, .22f), 1);
                }
                break;
            case Extra::Zzz: {
                const float q = phase(1700);
                Z(p, 58 + q * 10, 70 - q * 18, 10, Fade(kSky, 1 - q), 1);
                Z(p, 72 + q * 8, 55 - q * 14, 7, Fade(kSky, 1 - q), 1);
                break;
            }
            case Extra::Hearts: {
                const float q = phase(1300), q2 = phase(1300, 650);
                Heart(p, 56 - q * 6, 78 - q * 24, 6.2f, Fade(kPink, 1 - q), 1);
                Heart(p, 290 + q2 * 6, 104 - q2 * 26, 5.2f, Fade(kPinkLight, 1 - q2), 1);
                break;
            }
            case Extra::Sparkles: {
                const float q = phase(900);
                Sparkle(p, 52, 70 - q * 10, 5.5f, Fade(kYellow, std::sin(q * 3.14159f)), 1);
                Sparkle(p, 292, 92 - q * 8, 4.5f, Fade(kPinkLight, std::sin(std::fmod(q + .5f, 1.0f) * 3.14159f)), 1);
                break;
            }
            case Extra::Sparkle1: {
                const float s = std::sin(phase(1100) * 3.14159f);
                Sparkle(p, 290, 90, 5 + s * 2, Fade(kYellow, .4f + .6f * s), 1);
                break;
            }
            case Extra::Puff: {
                const float bx = 54, by = 60 + std::sin(t / 220) * 1.5f;
                p.Arc(bx - 5, by - 5, 5, 0, 90, 2.5f, kPink, 1);
                p.Arc(bx + 5, by - 5, 5, 90, 180, 2.5f, kPink, 1);
                p.Arc(bx + 5, by + 5, 5, 180, 270, 2.5f, kPink, 1);
                p.Arc(bx - 5, by + 5, 5, 270, 360, 2.5f, kPink, 1);
                break;
            }
            case Extra::Bang: {
                const float j = std::sin(t / 70) * 1.2f;
                p.RoundRect(286 + j, 70, 7, 24, 3.5f, kYellow, 1);
                p.Circle(289.5f + j, 102, 4, kYellow, 1);
                break;
            }
            case Extra::Question: {
                const float b = std::sin(t / 400) * 2;
                p.Arc(290, 84 + b, 7, 180, 90, 4, kPinkLight, 1);
                p.Line(290, 91 + b, 290, 96 + b, 4, kPinkLight, 1);
                p.Circle(290, 104 + b, 2.6f, kPinkLight, 1);
                break;
            }
            case Extra::MiniHeart: {
                const float q = phase(1500);
                Heart(p, 284 + q * 4, 100 - q * 18, 5, Fade(kPink, 1 - q * .8f), 1);
                break;
            }
            case Extra::Tears:
                for (int i = 0; i < 2; i++) {
                    const float q = phase(900), q2 = phase(900, 450);
                    const float ty = ey[i] + eye_h_ / 2 + 4;
                    p.RoundRect(ex[i] - 4, ty + q * 26, 8, 11, 4, Fade(kSky, 1 - q), 1);
                    p.RoundRect(ex[i] + 7, ty + q2 * 22, 6, 9, 3, Fade(kSky, (1 - q2) * .8f), 1);
                }
                break;
            default: break;
        }
        if (r.left == Eye::Shades) {  // White frame, dark lenses, a shine stroke.
            const float gy = ey[0];
            for (int i = 0; i < 2; i++) {
                p.RoundRect(ex[i] - 28, gy - 17, 56, 34, 12, kWhite, 1);
                p.RoundRect(ex[i] - 25, gy - 14, 50, 28, 10, kIris, 1);
                p.Line(ex[i] - 14, gy - 6, ex[i] - 4, gy - 10, 3, Mix(kPure, kIris, .55f), 1);
            }
            p.RoundRect(ex[0] + 28, gy - 11, ex[1] - ex[0] - 56, 5, 2, kWhite, 1);
        }
    }

    void DrawFlower(Painter& p) const {
        const float fx = kFlowerX, fy = kFlowerY + breath_ * .65f - flower_pop_ * 2.5f;
        const float sw = std::round((std::sin(now_ / 850.0f) * 1.6f + flower_pop_ * std::sin(now_ / 160.0f) * 2.5f) * 2) / 2;
        p.RoundRect(fx - 19, fy + 5, 11, 6, 3, Fade(kMint, .92f), 1);
        for (int i = 0; i < 5; i++) {
            const float a = i / 5.0f * 6.2831853f + sw * .07f;
            p.Circle(fx + std::cos(a) * 9.5f, fy + std::sin(a) * 9.5f, 7.4f, kPink, 1);
            p.Circle(fx + std::cos(a) * 7.5f, fy + std::sin(a) * 7.5f, 4.2f, Mix(kPinkLight, kPink, .72f), 1);
        }
        p.Circle(fx, fy, 5.6f, kYellow, 1);
        p.Circle(fx - 1.5f, fy - 1.5f, 1.8f, Mix(kPure, kYellow, .85f), 1);
    }

    static void Heart(Painter& p, float x, float y, float s, Color c, float a) {
        p.Circle(x - s * .48f, y, s * .58f, c, a);
        p.Circle(x + s * .48f, y, s * .58f, c, a);
        p.Triangle(x - s * 1.02f, y + s * .18f, x + s * 1.02f, y + s * .18f, x, y + s * 1.22f, c, a);
    }
    static void Sparkle(Painter& p, float x, float y, float r, Color c, float a) {
        p.RoundRect(x - r, y - r * .26f, r * 2, r * .52f, r * .26f, c, a);
        p.RoundRect(x - r * .26f, y - r, r * .52f, r * 2, r * .26f, c, a);
    }
    static void Z(Painter& p, float x, float y, float s, Color c, float a) {
        const float h = s / 2;
        p.Line(x - h, y - h, x + h, y - h, 2.4f, c, a);
        p.Line(x + h, y - h, x - h, y + h, 2.4f, c, a);
        p.Line(x - h, y + h, x + h, y + h, 2.4f, c, a);
    }

    Rand rand_;
    Emotion emotion_ = Emotion::Neutral, override_ = Emotion::Neutral;
    bool override_on_ = false;
    Mode mode_ = Mode::Idle;
    uint32_t now_ = 0, pet_until_ = 0, next_blink_ = 1400, wink_until_ = 0, next_glance_ = 700;
    uint32_t think_ms_ = 0;
    int wink_side_ = 0;
    bool double_ = false;
    float blink_phase_ = -1, blink_ = 1;
    float gx_ = 0, gy_ = 0, tgx_ = 0, tgy_ = 0, tilt_ = 0, ttilt_ = 0;
    float lid_ = 0, blush_ = .36f, eye_h_ = 44, eye_w_ = 36;
    float mouth_ = 0, level_ = 0, breath_ = 0, flower_pop_ = 0;
};

// A screen rectangle, edges included.
struct Box {
    int x1, y1, x2, y2;
    int Area() const { return (x2 - x1 + 1) * (y2 - y1 + 1); }
};

// Holds one frame's shapes, so an unchanged frame need not be drawn or sent to the screen again,
// and a changed one only where it changed.
class FrameRecord : public Painter {
public:
    static constexpr int kMax = 64;
    struct Shape {
        uint8_t kind;
        Color c;
        uint8_t a;
        float v[7];
    };

    void Clear(Color c) override { count_ = 0; overflow_ = false; Add('K', c, 1, {}); }
    void Circle(float x, float y, float r, Color c, float a) override { Add('C', c, a, {x, y, r}); }
    void RoundRect(float x, float y, float w, float h, float r, Color c, float a) override { Add('R', c, a, {x, y, w, h, r}); }
    void Arc(float x, float y, float r, float a0, float a1, float w, Color c, float a) override { Add('A', c, a, {x, y, r, a0, a1, w}); }
    void Line(float x1, float y1, float x2, float y2, float w, Color c, float a) override { Add('L', c, a, {x1, y1, x2, y2, w}); }
    void Triangle(float x0, float y0, float x1, float y1, float x2, float y2, Color c, float a) override {
        Add('T', c, a, {x0, y0, x1, y1, x2, y2});
    }

    int count() const { return count_; }
    // Same shapes, colours and positions to the half pixel. A frame that did not fit never matches.
    bool SameAs(const FrameRecord& o) const {
        if (overflow_ || o.overflow_ || count_ != o.count_) return false;
        for (int i = 0; i < count_; i++)
            if (!Same(shapes_[i], o.shapes_[i])) return false;
        return true;
    }
    bool complete() const { return !overflow_; }

    // The few rectangles that cover every pixel that differs between frame `before` and this one,
    // within a w x h screen. Returns how many it put in out (0: nothing changed), or -1 when the
    // whole screen should be redrawn.
    int DirtyBoxes(const FrameRecord& before, int w, int h, Box* out, int max) const {
        if (overflow_ || before.overflow_ || max < 1) return -1;
        int n = 0;
        auto add = [&](const Shape& s) {
            if (s.kind == 'K') return;
            Box b = Bounds(s);
            b.x1 = std::max(0, b.x1); b.y1 = std::max(0, b.y1);
            b.x2 = std::min(w - 1, b.x2); b.y2 = std::min(h - 1, b.y2);
            if (b.x1 > b.x2 || b.y1 > b.y2) return;
            Insert(out, n, max, b);
        };
        const int most = std::max(count_, before.count_);
        for (int i = 0; i < most; i++) {
            const bool mine = i < count_, theirs = i < before.count_;
            if (mine && theirs && Same(shapes_[i], before.shapes_[i])) continue;
            if (mine) add(shapes_[i]);
            if (theirs) add(before.shapes_[i]);
        }
        return n;
    }
    void Replay(Painter& p) const {
        for (int i = 0; i < count_; i++) {
            const Shape& s = shapes_[i];
            const float a = s.a / 255.0f;
            const float* v = s.v;
            switch (s.kind) {
                case 'K': p.Clear(s.c); break;
                case 'C': p.Circle(v[0], v[1], v[2], s.c, a); break;
                case 'R': p.RoundRect(v[0], v[1], v[2], v[3], v[4], s.c, a); break;
                case 'A': p.Arc(v[0], v[1], v[2], v[3], v[4], v[5], s.c, a); break;
                case 'L': p.Line(v[0], v[1], v[2], v[3], v[4], s.c, a); break;
                case 'T': p.Triangle(v[0], v[1], v[2], v[3], v[4], v[5], s.c, a); break;
            }
        }
    }

private:
    struct Vals { float v[7]; };
    static constexpr int kMargin = 2;  // Anti-aliased edges and rounding to whole pixels.
    static constexpr int kGap = 6;     // Boxes closer than this are sent as one.

    static bool Same(const Shape& a, const Shape& b) {
        if (a.kind != b.kind || a.a != b.a || a.c.r != b.c.r || a.c.g != b.c.g || a.c.b != b.c.b) return false;
        for (int j = 0; j < 7; j++)
            if (std::lround(a.v[j] * 2) != std::lround(b.v[j] * 2)) return false;
        return true;
    }
    static Box Bounds(const Shape& s) {
        const float* v = s.v;
        float x1 = 0, y1 = 0, x2 = 0, y2 = 0;
        switch (s.kind) {
            case 'C': x1 = v[0] - v[2]; x2 = v[0] + v[2]; y1 = v[1] - v[2]; y2 = v[1] + v[2]; break;
            case 'R': x1 = v[0]; y1 = v[1]; x2 = v[0] + v[2]; y2 = v[1] + v[3]; break;
            case 'A': {  // The whole circle: simple, and only a little more than the arc.
                const float r = v[2] + v[5] / 2;
                x1 = v[0] - r; x2 = v[0] + r; y1 = v[1] - r; y2 = v[1] + r;
                break;
            }
            case 'L': {
                const float hw = v[4] / 2;
                x1 = std::min(v[0], v[2]) - hw; x2 = std::max(v[0], v[2]) + hw;
                y1 = std::min(v[1], v[3]) - hw; y2 = std::max(v[1], v[3]) + hw;
                break;
            }
            case 'T':
                x1 = std::min({v[0], v[2], v[4]}); x2 = std::max({v[0], v[2], v[4]});
                y1 = std::min({v[1], v[3], v[5]}); y2 = std::max({v[1], v[3], v[5]});
                break;
        }
        return {(int)std::floor(x1) - kMargin, (int)std::floor(y1) - kMargin,
                (int)std::ceil(x2) + kMargin, (int)std::ceil(y2) + kMargin};
    }
    static Box Join(const Box& a, const Box& b) {
        return {std::min(a.x1, b.x1), std::min(a.y1, b.y1), std::max(a.x2, b.x2), std::max(a.y2, b.y2)};
    }
    static bool Near(const Box& a, const Box& b) {
        return a.x1 <= b.x2 + kGap && b.x1 <= a.x2 + kGap && a.y1 <= b.y2 + kGap && b.y1 <= a.y2 + kGap;
    }
    // Adds b, joining it with boxes it touches; past max boxes, joins the pair that grows least.
    static void Insert(Box* out, int& n, int max, Box b) {
        for (bool joined = true; joined;) {
            joined = false;
            for (int i = 0; i < n; i++) {
                if (!Near(out[i], b)) continue;
                b = Join(out[i], b);
                out[i] = out[--n];
                joined = true;
                break;
            }
        }
        if (n < max) { out[n++] = b; return; }
        int bi = 0, bj = n, best = 1 << 30;  // bj == n stands for b itself.
        for (int i = 0; i < n; i++)
            for (int j = i + 1; j <= n; j++) {
                const Box& other = j == n ? b : out[j];
                const int grow = Join(out[i], other).Area() - out[i].Area() - other.Area();
                if (grow < best) { best = grow; bi = i; bj = j; }
            }
        const Box joinedBox = Join(out[bi], bj == n ? b : out[bj]);
        if (bj == n) { out[bi] = joinedBox; }
        else { out[bi] = joinedBox; out[bj] = b; }
        // The joined box may now touch others; settle by inserting it again.
        const Box again = out[bi];
        out[bi] = out[--n];
        Insert(out, n, max, again);
    }
    void Add(uint8_t kind, Color c, float a, Vals vals) {
        if (count_ >= kMax) { overflow_ = true; return; }
        Shape& s = shapes_[count_++];
        s.kind = kind;
        s.c = c;
        s.a = (uint8_t)std::lround(std::max(0.0f, std::min(1.0f, a)) * 255);
        std::memcpy(s.v, vals.v, sizeof s.v);
    }
    Shape shapes_[kMax];
    int count_ = 0;
    bool overflow_ = false;
};

}  // namespace cute_face
