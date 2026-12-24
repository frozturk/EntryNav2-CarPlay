#ifndef CARPLAY_PLATFORM_BUTTON_MAP_HPP
#define CARPLAY_PLATFORM_BUTTON_MAP_HPP
#include "carplay/platform/evo_ccs.hpp"
#include <string>
#include <sstream>

namespace carplay { namespace platform {
class ButtonMap {
public:
    // Other: no shortcut, the key keeps its built-in behaviour.
    enum Action { Other, Home, Idrive, Navigation, NowPlaying, Phone, PlayPause };
    ButtonMap() : keep_on_media_(false) {
        values_[0]=Idrive;
        values_[1]=Idrive;
        for (unsigned i=2; i<6; ++i) values_[i]=Other;
    }
    bool shortcut(CcsKey key) const {
        const Action a=action(key);
        return a!=Other && a!=Idrive;
    }
    Action action(CcsKey key) const {
        switch (key) {
        case kCcsKeyMenu: return values_[0];
        case kCcsKeyOption: return values_[1];
        case kCcsKeyMap: return values_[2];
        case kCcsKeyNav: return values_[3];
        case kCcsKeyMedia: return values_[4];
        case kCcsKeyCom: return values_[5];
        default: return Other;
        }
    }
    /// KEEP_CARPLAY_ON_MEDIA: take the screen back from BMW's short MEDIA popup.
    bool keepOnMedia() const { return keep_on_media_; }
    bool parse(const std::string& text) {
        const char* keys[] = {"MENU","OPTION","MAP","NAV","MEDIA","COM"};
        const char* names[] = {"home","idrive","navigation","now_playing","phone","play_pause"};
        ButtonMap parsed;
        bool seen[6] = {};
        bool seen_keep = false;
        std::istringstream input(text);
        std::string line;
        while (std::getline(input,line)) {
            line = trim(line.substr(0,line.find('#')));
            if (line.empty()) continue;
            const size_t eq=line.find('=');
            if (eq==std::string::npos) return false;
            const std::string key=trim(line.substr(0,eq)), value=trim(line.substr(eq+1));
            if (key=="KEEP_CARPLAY_ON_MEDIA") {
                if (seen_keep || (value!="on" && value!="off")) return false;
                parsed.keep_on_media_ = value=="on";
                seen_keep = true;
                continue;
            }
            unsigned k=0, v=0;
            while (k<6 && key!=keys[k]) ++k;
            while (v<6 && value!=names[v]) ++v;
            if (k==6 || v==6 || seen[k]) return false;
            parsed.values_[k]=static_cast<Action>(v+1);
            seen[k]=true;
        }
        if (parsed.values_[0]!=Idrive && parsed.values_[1]!=Idrive) return false;
        *this=parsed;
        return true;
    }
private:
    static std::string trim(const std::string& s) {
        const size_t a=s.find_first_not_of(" \t\r");
        return a==std::string::npos ? std::string() : s.substr(a,s.find_last_not_of(" \t\r")-a+1);
    }
    Action values_[6];
    bool keep_on_media_;
};
} }
#endif
