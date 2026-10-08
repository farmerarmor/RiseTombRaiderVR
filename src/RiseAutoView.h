#pragma once
#include <cstdint>
// Manual F6 changes last until the next menu/gameplay transition.
struct RiseAutoView {
    enum class State { Waiting, Gameplay, Menu };
    State state=State::Waiting;
    uint64_t gameplaySince{};
    bool Update(uint64_t now,bool gameplay,bool menu,bool& immersive) {
        if(menu) {
            gameplaySince=0;
            if(state==State::Menu)return false;
            state=State::Menu;immersive=false;return true;
        }
        if(!gameplay){gameplaySince=0;return false;}
        if(state==State::Gameplay)return false;
        if(!gameplaySince){gameplaySince=now;return false;}
        if(now-gameplaySince<350)return false;
        state=State::Gameplay;immersive=true;return true;
    }
};
