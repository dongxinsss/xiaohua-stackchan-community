// Host test for cute_face.h: every face draws on screen, keeps clear of the flower clip, and the
// moods behave (petting times out, the mouth follows the sound, a closed blink is a line).
#include "cute_face.h"

#include <cassert>
#include <cstdio>
#include <string>
#include <vector>

using namespace cute_face;

struct ShapeBox { float x0, y0, x1, y1; };
struct Cmd { char kind; ShapeBox box; };

class Recorder : public Painter {
public:
    std::vector<Cmd> cmds;
    int blended = 0;  // Shapes drawn see-through; blending is slow on the robot.
    void Clear(Color) override { cmds.clear(); }
    void Circle(float x, float y, float r, Color, float a) override { Add('c', {x - r, y - r, x + r, y + r}, a); }
    void RoundRect(float x, float y, float w, float h, float, Color, float a) override { Add('r', {x, y, x + w, y + h}, a); }
    void Arc(float x, float y, float r, float a0, float a1, float w, Color, float a) override {
        if (a1 < a0) a1 += 360;  // Arcs run clockwise from a0 to a1.
        ShapeBox b{1e9f, 1e9f, -1e9f, -1e9f};
        for (float d = a0; d <= a1 + 0.01f; d += 2) {
            const float px = x + r * std::cos(d * 3.14159265f / 180), py = y + r * std::sin(d * 3.14159265f / 180);
            b = {std::min(b.x0, px - w / 2), std::min(b.y0, py - w / 2), std::max(b.x1, px + w / 2), std::max(b.y1, py + w / 2)};
        }
        Add('a', b, a);
    }
    void Line(float x1, float y1, float x2, float y2, float w, Color, float a) override {
        Add('l', {std::min(x1, x2) - w / 2, std::min(y1, y2) - w / 2, std::max(x1, x2) + w / 2, std::max(y1, y2) + w / 2}, a);
    }
    void Triangle(float x0, float y0, float x1, float y1, float x2, float y2, Color, float a) override {
        Add('t', {std::min({x0, x1, x2}), std::min({y0, y1, y2}), std::max({x0, x1, x2}), std::max({y0, y1, y2})}, a);
    }
private:
    void Add(char k, ShapeBox b, float a) {
        if (a < 0.999f) blended++;
        if (a > 0.02f) cmds.push_back({k, b});
    }
};

static uint32_t seed = 1;
static int Rand() { seed = seed * 1103515245u + 12345u; return (int)((seed >> 16) & 0x7fff); }

static void Run(Face& f, uint32_t& now, int frames) {
    for (int i = 0; i < frames; i++) { now += 50; f.Tick(now, 50); }
}

int main() {
    // The flower clip and the 13 shapes it is drawn with; nothing else may touch it.
    const ShapeBox flower{kFlowerX - 20, kFlowerY - 20, kFlowerX + 18, kFlowerY + 20};
    const size_t kFlowerCmds = 13;
    size_t most = 0;
    std::string busiest;

    auto check_frame = [&](const Recorder& rec, const std::string& what) {
        assert(rec.cmds.size() > kFlowerCmds);
        if (rec.cmds.size() > most) { most = rec.cmds.size(); busiest = what; }
        for (size_t i = 0; i < rec.cmds.size(); i++) {
            const ShapeBox& b = rec.cmds[i].box;
            if (b.x1 < -4 || b.y1 < -4 || b.x0 > 324 || b.y0 > 244) {
                fprintf(stderr, "%s: shape %zu off screen\n", what.c_str(), i);
                assert(false);
            }
            const bool is_flower = i >= rec.cmds.size() - kFlowerCmds;
            const bool overlaps = b.x0 < flower.x1 && b.x1 > flower.x0 && b.y0 < flower.y1 && b.y1 > flower.y0;
            if (!is_flower && overlaps) {
                fprintf(stderr, "%s: shape %zu (%c) overlaps the flower: %.0f,%.0f-%.0f,%.0f\n", what.c_str(), i,
                        rec.cmds[i].kind, b.x0, b.y0, b.x1, b.y1);
                assert(false);
            }
        }
    };

    // Every emotion, idle and speaking, over a few seconds of animation.
    for (int e = 0; e < (int)Emotion::kCount; e++) {
        for (int m = 0; m < 2; m++) {
            Face f(&Rand);
            uint32_t now = 0;
            f.SetEmotion((Emotion)e);
            f.SetMode(m ? Mode::Speak : Mode::Idle);
            Recorder rec;
            for (int i = 0; i < 120; i++) {
                f.SetMouthLevel((i % 7) / 6.0f);
                Run(f, now, 1);
                f.Draw(rec);
                check_frame(rec, std::string(EmotionNames()[e]) + (m ? " speaking" : " idle"));
            }
        }
    }
    {   // Listening, petting.
        Face f(&Rand);
        uint32_t now = 0;
        Recorder rec;
        f.SetMode(Mode::Listen);
        for (int i = 0; i < 60; i++) { Run(f, now, 1); f.Draw(rec); check_frame(rec, "listen"); }
        f.Pet(now);
        for (int i = 0; i < 40; i++) { Run(f, now, 1); f.Draw(rec); check_frame(rec, "pet"); }
    }

    // Names map both ways; unknown names fall back to neutral.
    for (int e = 0; e < (int)Emotion::kCount; e++) assert(EmotionFromName(EmotionNames()[e]) == (Emotion)e);
    assert(EmotionFromName("nope") == Emotion::Neutral && EmotionFromName(nullptr) == Emotion::Neutral);

    {   // Petting lasts kPetMs, then the emotion comes back.
        Face f(&Rand);
        uint32_t now = 1000;
        f.SetEmotion(Emotion::Sad);
        f.Pet(now);
        assert(f.Current(now).pet && f.Current(now + kPetMs - 1).pet);
        assert(&f.Current(now + kPetMs) == &RecipeFor(Emotion::Sad));
        // The task panel mood wins over the emotion but not over petting.
        f.SetOverride(true, Emotion::Thinking);
        assert(f.Current(now).pet);
        assert(&f.Current(now + kPetMs) == &RecipeFor(Emotion::Thinking));
    }
    {   // The mouth opens with the sound while speaking and stays shut otherwise.
        Face f(&Rand);
        uint32_t now = 0;
        f.SetMouthLevel(1);
        Run(f, now, 10);
        assert(f.mouth() < .01f);
        f.SetMode(Mode::Speak);
        Run(f, now, 10);
        assert(f.mouth() > .9f);
        f.SetMouthLevel(0);
        Run(f, now, 20);
        assert(f.mouth() < .07f);
    }
    {   // A closed blink is drawn as two lines, never as the ^ arcs of a happy face.
        Face f(&Rand);
        uint32_t now = 0;
        Recorder rec;
        bool saw_closed = false;
        for (int i = 0; i < 400 && !saw_closed; i++) {
            Run(f, now, 1);
            if (f.blink() > .05f) continue;
            f.Draw(rec);
            int arcs = 0, lines = 0;
            for (size_t j = 0; j < rec.cmds.size() - kFlowerCmds; j++) {
                const ShapeBox& b = rec.cmds[j].box;
                if (b.y1 < 80 || b.y0 > 140) continue;  // Eye band only.
                if (rec.cmds[j].kind == 'a') arcs++;
                if (rec.cmds[j].kind == 'l') lines++;
            }
            assert(arcs == 0 && lines >= 2);
            saw_closed = true;
        }
        assert(saw_closed);
    }
    {   // Nothing is drawn see-through, in any face.
        int blended = 0;
        for (int e = 0; e < (int)Emotion::kCount; e++) {
            Face f(&Rand);
            uint32_t now = 0;
            Recorder rec;
            f.SetEmotion((Emotion)e);
            for (int i = 0; i < 60; i++) { Run(f, now, 1); f.Draw(rec); blended += rec.blended; rec.blended = 0; }
        }
        Face f(&Rand);
        uint32_t now = 0;
        Recorder rec;
        f.SetMode(Mode::Listen);
        for (int i = 0; i < 60; i++) { Run(f, now, 1); f.Draw(rec); }
        f.Pet(now);
        for (int i = 0; i < 60; i++) { Run(f, now, 1); f.Draw(rec); }
        assert(blended + rec.blended == 0);
        // Mix and Fade: opacity over a colour, and over black.
        const Color m = Mix(kPure, kBlack, .5f);
        assert(m.r == 128 && m.g == 128 && m.b == 128);
        assert(Fade(kPink, 1).r == kPink.r && Fade(kPink, 0).g == 0);
    }
    {   // A frame record matches an identical frame and replays the same shapes.
        Face f(&Rand);
        uint32_t now = 0;
        Run(f, now, 5);
        static FrameRecord a, b, c;
        f.Draw(a);
        f.Draw(b);
        assert(a.complete() && a.count() > 13 && a.SameAs(b));
        f.SetEmotion(Emotion::Laughing);  // Bounces: the next frames differ.
        Run(f, now, 3);
        f.Draw(c);
        assert(!c.SameAs(a));
        Recorder direct, replayed;
        f.Draw(direct);
        c.Replay(replayed);
        assert(direct.cmds.size() == replayed.cmds.size());
        // Idle with settled eyes: most frames are unchanged and can be skipped.
        Face g(&Rand);
        uint32_t t = 0;
        g.SetEmotion(Emotion::Cool);  // No blinking, no wandering.
        Run(g, t, 40);
        int same = 0;
        static FrameRecord prev, cur;
        g.Draw(prev);
        for (int i = 0; i < 100; i++) {
            Run(g, t, 1);
            g.Draw(cur);
            if (cur.SameAs(prev)) same++;
            prev = cur;
        }
        printf("cool face: %d of 100 frames unchanged\n", same);
        assert(same >= 40);
    }
    {
        Face g(&Rand);
        uint32_t t = 0;
        static FrameRecord prev, cur;
        Run(g, t, 40);
        g.Draw(prev);
        int same = 0;
        for (int i = 0; i < 1200; i++) { Run(g, t, 1); g.Draw(cur); if (cur.SameAs(prev)) same++; prev = cur; }
        printf("neutral idle: %d of 1200 frames unchanged\n", same);
    }
    {   // Dirty boxes cover every pixel that changed, and are small while the face is calm.
        static uint32_t pa[240][320], pb[240][320];
        // Rasterizes a frame without anti-aliasing. Values are rounded to the half pixel, as the
        // frame comparison does: a shape that moved less than that is treated as unchanged.
        auto raster = [](const FrameRecord& fr, uint32_t (*px)[320]) {
            struct Quantize : Painter {
                Painter* to;
                static float Q(float v) { return std::round(v * 2) / 2; }
                void Clear(Color c) override { to->Clear(c); }
                void Circle(float x, float y, float r, Color c, float a) override { to->Circle(Q(x), Q(y), Q(r), c, a); }
                void RoundRect(float x, float y, float w, float h, float r, Color c, float a) override { to->RoundRect(Q(x), Q(y), Q(w), Q(h), Q(r), c, a); }
                void Arc(float x, float y, float r, float a0, float a1, float w, Color c, float a) override { to->Arc(Q(x), Q(y), Q(r), a0, a1, Q(w), c, a); }
                void Line(float x1, float y1, float x2, float y2, float w, Color c, float a) override { to->Line(Q(x1), Q(y1), Q(x2), Q(y2), Q(w), c, a); }
                void Triangle(float x0, float y0, float x1, float y1, float x2, float y2, Color c, float a) override {
                    to->Triangle(Q(x0), Q(y0), Q(x1), Q(y1), Q(x2), Q(y2), c, a);
                }
            };
            struct Raster : Painter {
                uint32_t (*px)[320];
                static uint32_t Key(Color c) { return 1u << 24 | c.r << 16 | c.g << 8 | c.b; }
                void Fill(float x1, float y1, float x2, float y2, Color c, float a, bool (*in)(const float*, float, float), const float* v) {
                    if (a < 0.02f) return;
                    for (int y = std::max(0, (int)std::floor(y1)); y <= std::min(239, (int)std::ceil(y2)); y++)
                        for (int x = std::max(0, (int)std::floor(x1)); x <= std::min(319, (int)std::ceil(x2)); x++)
                            if (in(v, x + .5f, y + .5f)) px[y][x] = Key(c);
                }
                void Clear(Color) override { for (int y = 0; y < 240; y++) for (int x = 0; x < 320; x++) px[y][x] = 0; }
                void Circle(float x, float y, float r, Color c, float a) override {
                    const float v[] = {x, y, r};
                    Fill(x - r, y - r, x + r, y + r, c, a, [](const float* v, float px, float py) { return std::hypot(px - v[0], py - v[1]) <= v[2]; }, v);
                }
                void RoundRect(float x, float y, float w, float h, float, Color c, float a) override {
                    const float v[] = {x, y, w, h};
                    Fill(x, y, x + w, y + h, c, a, [](const float* v, float px, float py) { return px >= v[0] && px <= v[0] + v[2] && py >= v[1] && py <= v[1] + v[3]; }, v);
                }
                void Arc(float x, float y, float r, float, float, float w, Color c, float a) override {
                    const float v[] = {x, y, r, w}, o = r + w / 2;
                    Fill(x - o, y - o, x + o, y + o, c, a, [](const float* v, float px, float py) { return std::fabs(std::hypot(px - v[0], py - v[1]) - v[2]) <= v[3] / 2; }, v);
                }
                void Line(float x1, float y1, float x2, float y2, float w, Color c, float a) override {
                    const float v[] = {x1, y1, x2, y2, w};
                    Fill(std::min(x1, x2) - w, std::min(y1, y2) - w, std::max(x1, x2) + w, std::max(y1, y2) + w, c, a,
                         [](const float* v, float px, float py) {
                             const float dx = v[2] - v[0], dy = v[3] - v[1], l2 = dx * dx + dy * dy;
                             float t = l2 > 0 ? ((px - v[0]) * dx + (py - v[1]) * dy) / l2 : 0;
                             t = std::max(0.0f, std::min(1.0f, t));
                             return std::hypot(px - v[0] - t * dx, py - v[1] - t * dy) <= v[4] / 2;
                         }, v);
                }
                void Triangle(float x0, float y0, float x1, float y1, float x2, float y2, Color c, float a) override {
                    const float v[] = {x0, y0, x1, y1, x2, y2};
                    Fill(std::min({x0, x1, x2}), std::min({y0, y1, y2}), std::max({x0, x1, x2}), std::max({y0, y1, y2}), c, a,
                         [](const float* v, float px, float py) {
                             auto e = [&](int i, int j) { return (v[j] - v[i]) * (py - v[i + 1]) - (v[j + 1] - v[i + 1]) * (px - v[i]); };
                             const float a = e(0, 2), b = e(2, 4), c = e(4, 0);
                             return (a >= 0 && b >= 0 && c >= 0) || (a <= 0 && b <= 0 && c <= 0);
                         }, v);
                }
            } r;
            r.px = px;
            Quantize q;
            q.to = &r;
            fr.Replay(q);
        };
        auto run = [&](const char* name, Face& f, uint32_t& now, int frames, int step_ms) {
            static FrameRecord prev, cur;
            f.Draw(prev);
            long dirty = 0, full = 0, skipped = 0;
            int most_boxes = 0;
            for (int i = 0; i < frames; i++) {
                f.Tick(now += step_ms, step_ms);
                f.Draw(cur);
                cute_face::Box boxes[8];
                const int n = cur.DirtyBoxes(prev, 320, 240, boxes, 8);
                assert(n >= 0 && n <= 8);
                most_boxes = std::max(most_boxes, n);
                if (n == 0) skipped++;
                raster(prev, pa);
                raster(cur, pb);
                for (int y = 0; y < 240; y++)
                    for (int x = 0; x < 320; x++) {
                        if (pa[y][x] == pb[y][x]) continue;
                        bool covered = false;
                        for (int k = 0; k < n && !covered; k++)
                            covered = x >= boxes[k].x1 && x <= boxes[k].x2 && y >= boxes[k].y1 && y <= boxes[k].y2;
                        if (!covered) { printf("%s frame %d: pixel %d,%d changed outside the boxes\n", name, i, x, y); assert(false); }
                    }
                long area = 0;
                for (int k = 0; k < n; k++) area += boxes[k].Area();  // Overlaps are counted twice.
                dirty += std::min<long>(area, 320 * 240);
                full += 320 * 240;
                prev = cur;
            }
            printf("%-14s screen sent %4.1f%%, %ld of %d frames unchanged, at most %d boxes\n",
                   name, 100.0 * dirty / full, skipped, frames, most_boxes);
        };
        {
            Face f(&Rand); uint32_t now = 0; Run(f, now, 20);
            run("idle", f, now, 400, 78);
        }
        {
            Face f(&Rand); uint32_t now = 0; Run(f, now, 20);
            f.SetMode(Mode::Speak);
            uint32_t t = now;
            f.SetMouthLevel(.8f);
            run("speaking", f, t, 200, 78);
        }
        {
            Face f(&Rand); uint32_t now = 0; Run(f, now, 20);
            f.SetMode(Mode::Listen);
            run("listening", f, now, 200, 78);
        }
        for (int e = 0; e < (int)Emotion::kCount; e++) {
            Face f(&Rand); uint32_t now = 0; Run(f, now, 5);
            f.SetEmotion((Emotion)e);
            run(EmotionNames()[e], f, now, 60, 78);
        }
    }
    printf("cute face: 21 emotions ok, busiest frame %zu shapes (%s)\n", most, busiest.c_str());
    return 0;
}
