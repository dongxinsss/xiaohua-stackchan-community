// Draws the firmware's face code (cute_face.h) for every emotion and mood into one HTML page, so it
// can be compared with face_demo_cute.html without flashing.
//   clang++ -std=c++17 -I main/boards/m5stack-core-s3 tools/stackchan/face/render_firmware_face.cc -o /tmp/rf
//   /tmp/rf > tools/stackchan/face/firmware_faces.html
#include "cute_face.h"

#include <cstdio>
#include <string>
#include <vector>

using namespace cute_face;

class JsPainter : public Painter {
public:
    std::string js;
    void Clear(Color c) override { Add("K(" + Col(c) + ")"); }
    void Circle(float x, float y, float r, Color c, float a) override { Add(Fmt("C(%.1f,%.1f,%.1f,", x, y, r) + Col(c) + A(a)); }
    void RoundRect(float x, float y, float w, float h, float r, Color c, float a) override {
        Add(Fmt("R(%.1f,%.1f,%.1f,%.1f,%.1f,", x, y, w, h, r) + Col(c) + A(a));
    }
    void Arc(float x, float y, float r, float a0, float a1, float w, Color c, float a) override {
        Add(Fmt("A(%.1f,%.1f,%.1f,%.0f,%.0f,%.1f,", x, y, r, a0, a1, w) + Col(c) + A(a));
    }
    void Line(float x1, float y1, float x2, float y2, float w, Color c, float a) override {
        Add(Fmt("L(%.1f,%.1f,%.1f,%.1f,%.1f,", x1, y1, x2, y2, w) + Col(c) + A(a));
    }
    void Triangle(float x0, float y0, float x1, float y1, float x2, float y2, Color c, float a) override {
        Add(Fmt("T(%.1f,%.1f,%.1f,%.1f,%.1f,%.1f,", x0, y0, x1, y1, x2, y2) + Col(c) + A(a));
    }
private:
    static std::string Fmt(const char* f, float a, float b, float c, float d = 0, float e = 0, float g = 0) {
        char buf[160];
        snprintf(buf, sizeof buf, f, a, b, c, d, e, g);
        return buf;
    }
    static std::string Col(Color c) { char b[16]; snprintf(b, sizeof b, "'#%02X%02X%02X'", c.r, c.g, c.b); return b; }
    static std::string A(float a) { char b[24]; snprintf(b, sizeof b, ",%.2f)", a); return b; }
    void Add(const std::string& s) { js += s + ";"; }
};

static uint32_t seed = 7;
static int Rand() { seed = seed * 1103515245u + 12345u; return (int)((seed >> 16) & 0x7fff); }

int main() {
    struct Shot { std::string label; std::string js; };
    std::vector<Shot> shots;
    auto shoot = [&](const std::string& label, Face& f, uint32_t& now, int frames) {
        for (int i = 0; i < frames; i++) { now += 50; f.Tick(now, 50); }
        JsPainter p;
        f.Draw(p);
        shots.push_back({label, p.js});
    };
    for (int e = 0; e < (int)Emotion::kCount; e++) {
        Face f(&Rand);
        uint32_t now = 0;
        f.SetEmotion((Emotion)e);
        shoot(EmotionNames()[e], f, now, 40);
    }
    { Face f(&Rand); uint32_t now = 0; f.SetMode(Mode::Listen); shoot("listen", f, now, 40); }
    { Face f(&Rand); uint32_t now = 0; f.SetMode(Mode::Speak); f.SetMouthLevel(.9f); shoot("speaking", f, now, 40); }
    { Face f(&Rand); uint32_t now = 0; shoot("", f, now, 1); f.Pet(now); shoot("pet", f, now, 30); shots.erase(shots.end() - 2); }
    {   // A closed blink.
        Face f(&Rand); uint32_t now = 0;
        for (int i = 0; i < 400; i++) { now += 50; f.Tick(now, 50); if (f.blink() < .05f) break; }
        shoot("blink (closed)", f, now, 0);
    }

    printf("<!DOCTYPE html><html lang=\"zh-CN\"><head><meta charset=\"utf-8\"><title>固件里的小花表情</title>"
           "<style>body{margin:0;padding:16px;background:#2a2630;color:#eee;font:13px system-ui}"
           ".g{display:grid;grid-template-columns:repeat(auto-fill,minmax(250px,1fr));gap:10px}"
           "figure{margin:0}canvas{width:100%%;display:block;border-radius:8px}figcaption{padding:4px 2px}</style></head><body>"
           "<h1 style=\"font-size:18px\">固件里的小花表情（cute_face.h 画出来的）</h1><div class=\"g\" id=\"g\"></div><script>\n"
           "function mk(label,draw){const f=document.createElement('figure'),c=document.createElement('canvas');c.width=640;c.height=480;"
           "const x=c.getContext('2d');x.setTransform(2,0,0,2,0,0);"
           "const K=k=>{x.globalAlpha=1;x.fillStyle=k;x.fillRect(0,0,320,240)};"
           "const C=(a,b,r,k,o)=>{x.globalAlpha=o;x.fillStyle=k;x.beginPath();x.arc(a,b,r,0,7);x.fill()};"
           "const R=(a,b,w,h,r,k,o)=>{if(w<=0||h<=0)return;x.globalAlpha=o;x.fillStyle=k;x.beginPath();x.roundRect(a,b,w,h,Math.min(r,w/2,h/2));x.fill()};"
           "const A=(a,b,r,s,e,w,k,o)=>{if(e<s)e+=360;x.globalAlpha=o;x.strokeStyle=k;x.lineWidth=w;x.lineCap='round';x.beginPath();x.arc(a,b,r,s*Math.PI/180,e*Math.PI/180);x.stroke()};"
           "const L=(a,b,c2,d,w,k,o)=>{x.globalAlpha=o;x.strokeStyle=k;x.lineWidth=w;x.lineCap='round';x.beginPath();x.moveTo(a,b);x.lineTo(c2,d);x.stroke()};"
           "const T=(a,b,c2,d,e,g,k,o)=>{x.globalAlpha=o;x.fillStyle=k;x.beginPath();x.moveTo(a,b);x.lineTo(c2,d);x.lineTo(e,g);x.fill()};"
           "draw(K,C,R,A,L,T);f.append(c);const cap=document.createElement('figcaption');cap.textContent=label;f.append(cap);"
           "document.getElementById('g').append(f)}\n");
    for (auto& s : shots) printf("mk('%s',(K,C,R,A,L,T)=>{%s});\n", s.label.c_str(), s.js.c_str());
    printf("</script></body></html>\n");
    return 0;
}
