#include <cstdio>
#include <cstdlib>
#include <cmath>
#include <array>
#include <string>
#include <iostream>
#include <fstream>
#include <vector>
#include <arpa/inet.h>
#include <zlib.h>
#include "task_monitor_panel.h"
#define heap_caps_malloc(n,flags) malloc(n)
#define heap_caps_free free
#include "avatar.h"
LV_FONT_DECLARE(font_puhui_20_4);
static uint16_t pixels[320*240];
void flush(lv_display_t* disp, const lv_area_t *area, uint8_t *data) {
    int width=area->x2-area->x1+1;
    for (int y=area->y1;y<=area->y2;y++) {
        memcpy(pixels+y*320+area->x1,data,width*2);
        data+=width*2;
    }
    lv_display_flush_ready(disp);
}
void save(const std::string& name) {
    std::ofstream out(name+".png",std::ios::binary);
    out.write("\211PNG\r\n\032\n",8);
    auto chunk=[&](const char* type, std::string data) {
        uint32_t n=htonl(data.size());
        std::string buf=type+data;
        uint32_t crc=htonl(crc32(0,(const Bytef*)buf.data(),buf.size()));
        out.write((char*)&n,4); out.write(buf.data(),buf.size());out.write((char*)&crc,4);
    };
    chunk("IHDR",std::string("\0\0\1\100\0\0\0\360\10\2\0\0\0",13));
    std::string raw;
    for(int y=0;y<240;y++){
        raw.push_back(0);
        for(int x=0;x<320;x++) {
            auto c=pixels[y*320+x];
            raw.push_back((c>>11)*255/31);
            raw.push_back(((c>>5)&63)*255/63);
            raw.push_back((c&31)*255/31);
        }
    }
    uLongf len=compressBound(raw.size());
    std::string packed(len,0);
    compress2((Bytef*)packed.data(),&len,(Bytef*)raw.data(),raw.size(),9);
    packed.resize(len);
    chunk("IDAT",packed);chunk("IEND","");
}
int main(){
    lv_init();
    auto display=lv_display_create(320,240);
    static uint16_t fb[320*240];
    lv_display_set_color_format(display,LV_COLOR_FORMAT_RGB565);
    lv_display_set_buffers(display,fb,nullptr,sizeof(fb),LV_DISPLAY_RENDER_MODE_FULL);
    lv_display_set_flush_cb(display,flush);
    auto screen=lv_screen_active();
    lv_obj_set_style_bg_color(screen,lv_color_black(),0);
    lv_obj_set_style_text_font(screen,&font_puhui_20_4,0);
    shizhou_avatar::LvglAvatar avatar;
    avatar.Init(screen,320,240);
    task_monitor::Panel panel;
    task_monitor::Receiver rx;
    std::string file,packet;
    while(std::cin>>file>>packet) {
        for (char c:packet)rx.Feed(c,0);
        if(!rx.Feed('\n',0))return 2;
        if(rx.Focus()=='I') {
            avatar.SetTaskFocus(0);
            int page = file=="week" ? 1 : file=="claude" ? 2 : file=="codex" ? 3 : file=="antigravity" ? 4 : 0;
            if (packet[2]=='2') panel.ShowQuota(rx.limits(), page);
            else panel.Hide();
            avatar.SetExpression(shizhou_avatar::MapEmotion(file.c_str()));
            avatar.SetOverlay(shizhou_avatar::OverlayFor(file.c_str()));
        } else {
            avatar.SetTaskFocus(rx.Focus());
            panel.Show(rx.rows());
        }
        lv_tick_inc(60);
        lv_timer_handler();
        lv_refr_now(display);
        save(file);
        std::cout<<file<<" "<<rx.Focus()<<std::endl;
    }
}
